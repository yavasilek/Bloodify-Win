// What librespot asks of Windows: HTTPS and WebSockets through WinHTTP, one secret through DPAPI, a folder of songs.
// The same calls as `mac/mac.m`: plain bytes, and a request is a handle that its owner must drop.
#include <windows.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WINHTTP_OPTION_DECOMPRESSION
#define WINHTTP_OPTION_DECOMPRESSION 118
#endif
#ifndef WINHTTP_DECOMPRESSION_FLAG_ALL
#define WINHTTP_DECOMPRESSION_FLAG_ALL 3
#endif

// ---- small helpers

static wchar_t *wide(const uint8_t *p, size_t n) {
    int k = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)p, (int)n, NULL, 0) : 0;
    wchar_t *w = calloc((size_t)k + 1, sizeof *w);
    if (w && k) MultiByteToWideChar(CP_UTF8, 0, (const char *)p, (int)n, w, k);
    return w;
}
static size_t give(const wchar_t *s, uint8_t *out, size_t cap) {
    char b[2048];
    int k = WideCharToMultiByte(CP_UTF8, 0, s, -1, b, sizeof b, NULL, NULL);
    if (k <= 1 || (size_t)(k - 1) >= cap) return 0;
    memcpy(out, b, (size_t)k - 1);
    return (size_t)k - 1;
}
static bool begin(LPTHREAD_START_ROUTINE f, void *arg) {
    HANDLE t = CreateThread(NULL, 0, f, arg, 0, NULL);
    if (t) CloseHandle(t);
    return t != NULL;
}

// ---- HTTPS. Each request has a thread of its own, which lets go of it by itself after the owner has.

static _Atomic int64_t under_way;

typedef struct {
    SRWLOCK lock;
    CONDITION_VARIABLE news;
    int owners;
    wchar_t *method, *url, *headers;
    uint8_t *body;
    DWORD body_len, timeout;
    uint8_t *data; // what came and was not taken yet, from `taken` on
    size_t len, room, taken;
    wchar_t *raw;  // the headers of the answer
    int32_t status;
    wchar_t why[256];
    bool done, dropped;
} Request;

static HINTERNET shared(void) {
    static HINTERNET s;
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    BOOL first;
    if (InitOnceBeginInitialize(&once, 0, &first, NULL) && first) {
        s = WinHttpOpen(NULL, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        DWORD zip = WINHTTP_DECOMPRESSION_FLAG_ALL, two = WINHTTP_PROTOCOL_FLAG_HTTP2;
        if (s) {
            WinHttpSetOption(s, WINHTTP_OPTION_DECOMPRESSION, &zip, sizeof zip);
            WinHttpSetOption(s, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &two, sizeof two);
        }
        InitOnceComplete(&once, 0, NULL);
    }
    return s;
}

static void let_go(Request *q) {
    AcquireSRWLockExclusive(&q->lock);
    int left = --q->owners;
    ReleaseSRWLockExclusive(&q->lock);
    if (left) return;
    free(q->method); free(q->url); free(q->headers); free(q->body); free(q->data); free(q->raw);
    free(q);
}

// The code and the system's own sentence; never the address, which may hold a pass.
static void explain(DWORD code, wchar_t *out, size_t room) {
    wchar_t say[200] = L"";
    FormatMessageW(FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, GetModuleHandleW(L"winhttp.dll"), code, 0, say, 200, NULL);
    for (size_t n = wcslen(say); n && (say[n - 1] == L'\n' || say[n - 1] == L'\r' || say[n - 1] == L' '); n--) say[n - 1] = 0;
    _snwprintf_s(out, room, _TRUNCATE, L"%ls (WinHTTP %lu)", say[0] ? say : L"it failed", code);
}

// Opens the request for an address: "https:", "http:", and "wss:" and "ws:" for a WebSocket.
static HINTERNET open_request(const wchar_t *method, const wchar_t *url, HINTERNET *host) {
    *host = NULL;
    const wchar_t *rest = wcsstr(url, L"://");
    if (!rest) return NULL;
    bool safe = !_wcsnicmp(url, L"https:", 6) || !_wcsnicmp(url, L"wss:", 4);
    size_t n = wcslen(rest) + 9;
    wchar_t *plain = calloc(n, sizeof *plain), name[256], *path = NULL;
    if (!plain) return NULL;
    wcscpy_s(plain, n, safe ? L"https" : L"http");
    wcscat_s(plain, n, rest);
    URL_COMPONENTS u = {.dwStructSize = sizeof u, .lpszHostName = name, .dwHostNameLength = 256, .dwUrlPathLength = (DWORD)-1, .dwExtraInfoLength = (DWORD)-1};
    HINTERNET r = NULL;
    // What may not stand in an address is escaped by nobody: the caller has done it.
    if (WinHttpCrackUrl(plain, 0, 0, &u) && u.dwHostNameLength) {
        path = u.lpszUrlPath && u.lpszUrlPath[0] ? u.lpszUrlPath : L"/";
        *host = WinHttpConnect(shared(), name, u.nPort, 0);
        if (*host) r = WinHttpOpenRequest(*host, method, path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, (safe ? WINHTTP_FLAG_SECURE : 0) | WINHTTP_FLAG_ESCAPE_DISABLE | WINHTTP_FLAG_ESCAPE_DISABLE_QUERY);
    }
    free(plain);
    if (r) {
        // A redirect is an answer like any other: the sign-in in the headers must not travel to another host.
        DWORD off = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
        if (!WinHttpSetOption(r, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off)) { WinHttpCloseHandle(r); r = NULL; }
    }
    return r;
}

static bool add_piece(Request *q, HINTERNET r, DWORD *code) {
    uint8_t b[32768];
    DWORD n = 0;
    // Asks first, as a read alone would wait until all of `b` is full.
    if (!WinHttpQueryDataAvailable(r, &n)) { *code = GetLastError(); return false; }
    if (!n) return false;
    if (!WinHttpReadData(r, b, n < sizeof b ? n : sizeof b, &n)) { *code = GetLastError(); return false; }
    if (!n) return false;
    AcquireSRWLockExclusive(&q->lock);
    bool ok = !q->dropped;
    if (ok && q->len + n > q->room) {
        size_t room = (q->len + n) * 2;
        uint8_t *more = realloc(q->data, room);
        if (more) { q->data = more; q->room = room; } else { ok = false; *code = ERROR_NOT_ENOUGH_MEMORY; }
    }
    if (ok) { memcpy(q->data + q->len, b, n); q->len += n; }
    WakeAllConditionVariable(&q->news);
    ReleaseSRWLockExclusive(&q->lock);
    return ok;
}

static DWORD WINAPI run_request(void *arg) {
    Request *q = arg;
    HINTERNET host = NULL, r = open_request(q->method, q->url, &host);
    DWORD code = 0;
    if (!r) code = GetLastError() ? GetLastError() : ERROR_WINHTTP_INVALID_URL;
    else {
        WinHttpSetTimeouts(r, (int)q->timeout, (int)q->timeout, (int)q->timeout, (int)q->timeout);
        if (q->headers[0] && !WinHttpAddRequestHeaders(r, q->headers, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) code = GetLastError();
        else if (!WinHttpSendRequest(r, NULL, 0, q->body, q->body_len, q->body_len, 0) || !WinHttpReceiveResponse(r, NULL)) code = GetLastError();
        else {
            DWORD status = 0, size = sizeof status, len = 0;
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &size, NULL);
            WinHttpQueryHeaders(r, WINHTTP_QUERY_RAW_HEADERS_CRLF, NULL, NULL, &len, NULL);
            wchar_t *raw = calloc(1, len + sizeof *raw);
            if (raw) WinHttpQueryHeaders(r, WINHTTP_QUERY_RAW_HEADERS_CRLF, NULL, raw, &len, NULL);
            AcquireSRWLockExclusive(&q->lock);
            q->raw = raw;
            q->status = (int32_t)status;
            WakeAllConditionVariable(&q->news);
            ReleaseSRWLockExclusive(&q->lock);
            while (add_piece(q, r, &code)) {}
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (host) WinHttpCloseHandle(host);
    AcquireSRWLockExclusive(&q->lock);
    if (code) explain(code, q->why, 256);
    q->done = true;
    if (!q->dropped) under_way--;
    WakeAllConditionVariable(&q->news);
    ReleaseSRWLockExclusive(&q->lock);
    let_go(q);
    return 0;
}

// Headers are lines of "Name: value". 0 when the address can not be read.
uint64_t bm_http_start(const uint8_t *method, size_t mn, const uint8_t *url, size_t un, const uint8_t *headers, size_t hn,
                       const uint8_t *body, size_t bn, uint32_t timeout_ms, int32_t gentle) {
    (void)gentle; // WinHTTP has no order of importance
    Request *q = calloc(1, sizeof *q);
    if (!q) return 0;
    q->owners = 2;
    q->method = wide(method, mn);
    q->url = wide(url, un);
    // Each line needs a carriage return.
    size_t lines = 0;
    for (size_t i = 0; i < hn; i++) lines += headers[i] == '\n';
    uint8_t *h = malloc(hn + lines + 1);
    size_t k = 0;
    if (h) for (size_t i = 0; i < hn; i++) { if (headers[i] == '\n') h[k++] = '\r'; h[k++] = headers[i]; }
    q->headers = h ? wide(h, k) : NULL;
    free(h);
    q->body = malloc(bn + 1);
    q->body_len = (DWORD)bn;
    q->timeout = timeout_ms;
    bool ok = q->method && q->url && q->headers && q->body && (!_wcsnicmp(q->url, L"https://", 8) || !_wcsnicmp(q->url, L"http://", 7)) && bn < MAXDWORD;
    if (ok && bn) memcpy(q->body, body, bn);
    if (ok) {
        under_way++;
        if (begin(run_request, q)) return (uint64_t)(uintptr_t)q;
        under_way--;
    }
    q->owners = 1;
    let_go(q);
    return 0;
}

static Request *of(uint64_t h) { return (Request *)(uintptr_t)h; }
int64_t bm_http_under_way(void) { return under_way; }

// 0 running, 1 done, 2 failed. Bytes may still wait to be taken after the end.
int32_t bm_http_state(uint64_t h) {
    Request *q = of(h);
    AcquireSRWLockShared(&q->lock);
    int32_t s = !q->done ? 0 : q->why[0] ? 2 : 1;
    ReleaseSRWLockShared(&q->lock);
    return s;
}
int32_t bm_http_status(uint64_t h) {
    Request *q = of(h);
    AcquireSRWLockShared(&q->lock);
    int32_t s = q->status;
    ReleaseSRWLockShared(&q->lock);
    return s;
}
size_t bm_http_header(uint64_t h, const uint8_t *name, size_t nn, uint8_t *out, size_t cap) {
    Request *q = of(h);
    wchar_t *want = wide(name, nn);
    size_t n = want ? wcslen(want) : 0, got = 0;
    AcquireSRWLockShared(&q->lock);
    for (wchar_t *at = q->raw; n && at && *at && !got;) {
        wchar_t *end = wcsstr(at, L"\r\n");
        if (!end) break;
        if (!_wcsnicmp(at, want, n) && at[n] == L':') {
            wchar_t *v = at + n + 1;
            while (*v == L' ') v++;
            *end = 0;
            got = give(v, out, cap);
            *end = L'\r';
        }
        at = end + 2;
    }
    ReleaseSRWLockShared(&q->lock);
    free(want);
    return got;
}
size_t bm_http_why(uint64_t h, uint8_t *out, size_t cap) {
    Request *q = of(h);
    AcquireSRWLockShared(&q->lock);
    size_t n = give(q->why, out, cap);
    ReleaseSRWLockShared(&q->lock);
    return n;
}
// Hands over what has come, at most `cap` bytes.
size_t bm_http_take(uint64_t h, uint8_t *out, size_t cap) {
    Request *q = of(h);
    AcquireSRWLockExclusive(&q->lock);
    size_t n = q->len - q->taken;
    if (n > cap) n = cap;
    if (n) memcpy(out, q->data + q->taken, n);
    q->taken += n;
    if (q->taken == q->len) q->len = q->taken = 0;
    ReleaseSRWLockExclusive(&q->lock);
    return n;
}
// Waits until there is something to take or the end came, at most `ms`.
void bm_http_wait(uint64_t h, uint32_t ms) {
    Request *q = of(h);
    ULONGLONG until = GetTickCount64() + ms;
    AcquireSRWLockExclusive(&q->lock);
    while (!q->done && q->len == q->taken) {
        ULONGLONG now = GetTickCount64();
        if (now >= until || !SleepConditionVariableSRW(&q->news, &q->lock, (DWORD)(until - now), 0)) break;
    }
    ReleaseSRWLockExclusive(&q->lock);
}
void bm_http_drop(uint64_t h) {
    Request *q = of(h);
    AcquireSRWLockExclusive(&q->lock);
    q->dropped = true;
    if (!q->done) under_way--;
    ReleaseSRWLockExclusive(&q->lock);
    let_go(q);
}

// ---- a WebSocket: whole text messages in, whole text messages out

typedef struct Message { struct Message *next; size_t len; uint8_t data[]; } Message;
typedef struct {
    SRWLOCK lock, sending;
    CONDITION_VARIABLE news;
    int owners;
    wchar_t *url;
    HINTERNET socket;
    Message *first, **last;
    ULONGLONG heard; // the last sign of life
    bool done, dropped;
} Line;

static void let_line_go(Line *q) {
    AcquireSRWLockExclusive(&q->lock);
    int left = --q->owners;
    ReleaseSRWLockExclusive(&q->lock);
    if (left) return;
    if (q->socket) WinHttpCloseHandle(q->socket);
    for (Message *m = q->first; m;) { Message *next = m->next; free(m); m = next; }
    free(q->url);
    free(q);
}

#define MOST_MESSAGE (16u << 20)

static DWORD WINAPI run_line(void *arg) {
    Line *q = arg;
    HINTERNET host = NULL, socket = NULL, r = open_request(L"GET", q->url, &host);
    if (r) {
        WinHttpSetTimeouts(r, 15000, 15000, 15000, 15000);
        DWORD status = 0, size = sizeof status;
        if (WinHttpSetOption(r, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0) && WinHttpSendRequest(r, NULL, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL) &&
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &size, NULL) && status == 101)
            socket = WinHttpWebSocketCompleteUpgrade(r, 0);
        WinHttpCloseHandle(r);
    }
    AcquireSRWLockExclusive(&q->lock);
    q->socket = socket;
    q->heard = GetTickCount64();
    WakeAllConditionVariable(&q->news);
    bool go = socket && !q->dropped;
    ReleaseSRWLockExclusive(&q->lock);
    if (go) {
        DWORD never = 0; // the messages come when they come; `bm_ws_ping` sees whether the line lives
        WinHttpSetOption(socket, WINHTTP_OPTION_RECEIVE_TIMEOUT, &never, sizeof never);
    }
    size_t len = 0, room = 65536;
    uint8_t *b = go ? malloc(room) : NULL;
    while (b) {
        if (len == room) {
            uint8_t *more = room < MOST_MESSAGE ? realloc(b, room * 2) : NULL;
            if (!more) break;
            b = more;
            room *= 2;
        }
        DWORD n = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
        if (WinHttpWebSocketReceive(socket, b + len, (DWORD)(room - len), &n, &type) || type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) break;
        len += n;
        if (type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE || type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) continue;
        // The answer to `bm_ws_ping` is a sign of life and nothing else.
        char small[33] = "";
        if (len < sizeof small) memcpy(small, b, len);
        bool pong = strstr(small, "\"pong\"") != NULL;
        Message *m = pong ? NULL : malloc(sizeof *m + len);
        if (!pong && !m) break;
        if (m) { m->next = NULL; m->len = len; memcpy(m->data, b, len); }
        len = 0;
        AcquireSRWLockExclusive(&q->lock);
        q->heard = GetTickCount64();
        if (m) { *q->last = m; q->last = &m->next; }
        bool end = q->dropped;
        WakeAllConditionVariable(&q->news);
        ReleaseSRWLockExclusive(&q->lock);
        if (end) break;
    }
    free(b);
    AcquireSRWLockExclusive(&q->lock);
    q->done = true;
    WakeAllConditionVariable(&q->news);
    ReleaseSRWLockExclusive(&q->lock);
    if (host) WinHttpCloseHandle(host);
    let_line_go(q);
    return 0;
}

static Line *line_of(uint64_t h) { return (Line *)(uintptr_t)h; }

uint64_t bm_ws_start(const uint8_t *url, size_t un) {
    Line *q = calloc(1, sizeof *q);
    if (!q) return 0;
    q->owners = 2;
    q->last = &q->first;
    q->heard = GetTickCount64();
    q->url = wide(url, un);
    if (q->url && (!_wcsnicmp(q->url, L"wss://", 6) || !_wcsnicmp(q->url, L"ws://", 5)) && begin(run_line, q)) return (uint64_t)(uintptr_t)q;
    q->owners = 1;
    let_line_go(q);
    return 0;
}
// The size of the next message, -1 when none waits, -2 when none can come any more.
int64_t bm_ws_size(uint64_t h) {
    Line *q = line_of(h);
    AcquireSRWLockShared(&q->lock);
    int64_t n = q->first ? (int64_t)q->first->len : q->done ? -2 : -1;
    ReleaseSRWLockShared(&q->lock);
    return n;
}
size_t bm_ws_take(uint64_t h, uint8_t *out, size_t cap) {
    Line *q = line_of(h);
    AcquireSRWLockExclusive(&q->lock);
    Message *m = q->first;
    if (m && !(q->first = m->next)) q->last = &q->first;
    ReleaseSRWLockExclusive(&q->lock);
    size_t n = m ? (m->len < cap ? m->len : cap) : 0;
    if (n) memcpy(out, m->data, n);
    free(m);
    return n;
}
void bm_ws_send(uint64_t h, const uint8_t *p, size_t n) {
    Line *q = line_of(h);
    AcquireSRWLockExclusive(&q->lock);
    // It may still be on its way there.
    ULONGLONG until = GetTickCount64() + 5000;
    while (!q->socket && !q->done && GetTickCount64() < until) SleepConditionVariableSRW(&q->news, &q->lock, 100, 0);
    HINTERNET s = q->done ? NULL : q->socket;
    ReleaseSRWLockExclusive(&q->lock);
    if (!s) return;
    AcquireSRWLockExclusive(&q->sending);
    DWORD e = WinHttpWebSocketSend(s, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, (void *)p, (DWORD)n);
    ReleaseSRWLockExclusive(&q->sending);
    if (e) { AcquireSRWLockExclusive(&q->lock); q->done = true; ReleaseSRWLockExclusive(&q->lock); }
}
// Asks for a sign of life, and tells how many milliseconds ago the last one was. WinHTTP has no pings of its own to
// send; Spotify's line knows this message for the same.
int64_t bm_ws_ping(uint64_t h, int32_t send) {
    static const char ask[] = "{\"type\":\"ping\"}";
    if (send) bm_ws_send(h, (const uint8_t *)ask, sizeof ask - 1);
    Line *q = line_of(h);
    AcquireSRWLockShared(&q->lock);
    int64_t ms = (int64_t)(GetTickCount64() - q->heard);
    ReleaseSRWLockShared(&q->lock);
    return ms;
}
void bm_ws_drop(uint64_t h) {
    Line *q = line_of(h);
    AcquireSRWLockExclusive(&q->lock);
    q->dropped = true;
    HINTERNET s = q->done ? NULL : q->socket;
    ReleaseSRWLockExclusive(&q->lock);
    // The other side answers by closing too, and that ends the thread.
    if (s) { AcquireSRWLockExclusive(&q->sending); WinHttpWebSocketShutdown(s, WINHTTP_WEB_SOCKET_ENDPOINT_TERMINATED_CLOSE_STATUS, NULL, 0); ReleaseSRWLockExclusive(&q->sending); }
    let_line_go(q);
}

// ---- one secret: a file that only this person's Windows account can decipher (DPAPI)
//
// The Credential Manager holds 2560 bytes at most, and the sign-in may be longer.

#define NOT_FOUND (-25300) // what `mac.blood` knows as "no such entry"

static bool key_path(const uint8_t *s, size_t sn, const uint8_t *a, size_t an, wchar_t *out, size_t room) {
    wchar_t home[MAX_PATH], *w = wide(s, sn), *v = wide(a, an);
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", home, MAX_PATH);
    bool ok = w && v && n && n < MAX_PATH;
    if (ok) {
        _snwprintf_s(out, room, _TRUNCATE, L"%ls\\Bloodify-Win", home);
        CreateDirectoryW(out, NULL);
        ok = _snwprintf_s(out, room, _TRUNCATE, L"%ls\\Bloodify-Win\\%ls-%ls.key", home, w, v) > 0;
    }
    free(w);
    free(v);
    return ok;
}
int32_t bm_key_set(const uint8_t *s, size_t sn, const uint8_t *a, size_t an, const uint8_t *d, size_t dn, int32_t quiet) {
    (void)quiet;
    wchar_t path[600], half[610];
    if (!key_path(s, sn, a, an, path, 600)) return ERROR_PATH_NOT_FOUND;
    _snwprintf_s(half, 610, _TRUNCATE, L"%ls.new", path);
    DATA_BLOB in = {(DWORD)dn, (BYTE *)d}, out = {0};
    if (!CryptProtectData(&in, L"Bloodify", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) return (int32_t)GetLastError();
    HANDLE f = CreateFileW(half, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD n = 0;
    int32_t e = 0;
    if (f == INVALID_HANDLE_VALUE) e = (int32_t)GetLastError();
    else {
        if (!WriteFile(f, out.pbData, out.cbData, &n, NULL) || n != out.cbData || !FlushFileBuffers(f)) e = GetLastError() ? (int32_t)GetLastError() : ERROR_WRITE_FAULT;
        CloseHandle(f);
        if (!e && !MoveFileExW(half, path, MOVEFILE_REPLACE_EXISTING)) e = (int32_t)GetLastError();
        if (e) DeleteFileW(half);
    }
    LocalFree(out.pbData);
    return e;
}
int32_t bm_key_get(const uint8_t *s, size_t sn, const uint8_t *a, size_t an, uint8_t *out, size_t cap, uint64_t *n, int32_t quiet) {
    (void)quiet;
    wchar_t path[600];
    if (!key_path(s, sn, a, an, path, 600)) return ERROR_PATH_NOT_FOUND;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND ? NOT_FOUND : (int32_t)GetLastError();
    BYTE b[32768];
    DWORD got = 0;
    BOOL ok = ReadFile(f, b, sizeof b, &got, NULL);
    CloseHandle(f);
    DATA_BLOB in = {got, b}, plain = {0};
    if (!ok || !CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &plain)) return (int32_t)GetLastError();
    int32_t e = plain.cbData > cap ? ERROR_INSUFFICIENT_BUFFER : 0;
    if (!e) { memcpy(out, plain.pbData, plain.cbData); *n = plain.cbData; }
    SecureZeroMemory(plain.pbData, plain.cbData);
    LocalFree(plain.pbData);
    return e;
}
int32_t bm_key_delete(const uint8_t *s, size_t sn, const uint8_t *a, size_t an, int32_t quiet) {
    (void)quiet;
    wchar_t path[600];
    if (!key_path(s, sn, a, an, path, 600)) return ERROR_PATH_NOT_FOUND;
    if (DeleteFileW(path)) return 0;
    return GetLastError() == ERROR_FILE_NOT_FOUND ? NOT_FOUND : (int32_t)GetLastError();
}

// "10.0.26100"; GetVersionEx would answer for the Windows the program was made for.
size_t bm_os_version(uint8_t *out, size_t cap) {
    LONG(WINAPI *ask)(OSVERSIONINFOW *) = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    OSVERSIONINFOW v = {.dwOSVersionInfoSize = sizeof v};
    if (!ask || ask(&v)) return 0;
    int n = snprintf((char *)out, cap, "%lu.%lu.%lu", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

// ---- files that may go at any time

typedef struct {
    HANDLE h;
    wchar_t *folder, name[46];
    uint64_t most, own; // `own`: what it takes up itself
    _Atomic int owners;
    _Atomic int64_t waiting; // bytes on their way to the disk
    _Atomic bool refused;    // full, or not to be written
} File;

// One thread does all writing, making room and removing, in the order it was asked for.
typedef struct Job {
    struct Job *next;
    void (*run)(struct Job *);
    File *file;
    wchar_t *folder, name[46];
    uint64_t at, mark_at;
    size_t n, mn;
    HANDLE done;
    uint8_t data[];
} Job;
static SRWLOCK g_jobs_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_jobs_news = CONDITION_VARIABLE_INIT;
static Job *g_jobs, **g_jobs_last = &g_jobs;

static void close_file(File *f) {
    if (--f->owners) return;
    if (f->h != INVALID_HANDLE_VALUE) CloseHandle(f->h);
    free(f->folder);
    free(f);
}
static DWORD WINAPI work(void *arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        AcquireSRWLockExclusive(&g_jobs_lock);
        while (!g_jobs) SleepConditionVariableSRW(&g_jobs_news, &g_jobs_lock, INFINITE, 0);
        Job *j = g_jobs;
        if (!(g_jobs = j->next)) g_jobs_last = &g_jobs;
        ReleaseSRWLockExclusive(&g_jobs_lock);
        HANDLE done = j->done;
        j->run(j);
        if (j->file) close_file(j->file);
        free(j->folder);
        free(j);
        if (done) SetEvent(done);
    }
}
static bool later(Job *j) {
    static bool runs;
    AcquireSRWLockExclusive(&g_jobs_lock);
    if (!runs) runs = begin(work, NULL);
    if (runs) { j->next = NULL; *g_jobs_last = j; g_jobs_last = &j->next; }
    bool ok = runs;
    WakeConditionVariable(&g_jobs_news);
    ReleaseSRWLockExclusive(&g_jobs_lock);
    return ok;
}

// Only these are ours: 40 digits and an ending.
static bool is_ours(const wchar_t *n) {
    return wcslen(n) == 45 && wcsspn(n, L"0123456789abcdef") == 40 && (!wcscmp(n + 40, L".song") || !wcscmp(n + 40, L".fact") || !wcscmp(n + 40, L".temp"));
}
static bool our_name(const uint8_t *p, size_t n, wchar_t out[46]) {
    if (n != 45) return false;
    for (size_t i = 0; i < 45; i++) out[i] = p[i];
    out[45] = 0;
    return is_ours(out);
}
static wchar_t *in_folder(const wchar_t *folder, const wchar_t *name) {
    size_t n = wcslen(folder) + wcslen(name) + 2;
    wchar_t *p = calloc(n, sizeof *p);
    if (p) _snwprintf_s(p, n, _TRUNCATE, L"%ls\\%ls", folder, name);
    return p;
}
static bool make_folder(const wchar_t *folder) {
    DWORD a = GetFileAttributesW(folder);
    if (a != INVALID_FILE_ATTRIBUTES) return (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    wchar_t *p = _wcsdup(folder);
    if (!p) return false;
    for (wchar_t *c = p + 1; *c; c++) if ((*c == L'/' || *c == L'\\') && c[-1] != L':') { wchar_t was = *c; *c = 0; CreateDirectoryW(p, NULL); *c = was; }
    free(p);
    return CreateDirectoryW(folder, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

typedef struct { wchar_t name[46]; uint64_t size, used; } Kept;
static int older(const void *a, const void *b) {
    const Kept *x = a, *y = b;
    return x->used < y->used ? -1 : x->used > y->used;
}
// What the folder takes up. With `most`, the files used longest ago are removed until it is below that, but not `spare`,
// which will take up `own` bytes.
static uint64_t look(const wchar_t *folder, uint64_t most, const wchar_t *spare, uint64_t own) {
    wchar_t *every = in_folder(folder, L"*");
    WIN32_FIND_DATAW e;
    HANDLE d = every ? FindFirstFileW(every, &e) : INVALID_HANDLE_VALUE;
    free(every);
    if (d == INVALID_HANDLE_VALUE) return 0;
    Kept *all = NULL;
    size_t n = 0, room = 0;
    uint64_t sum = 0;
    do {
        if (!is_ours(e.cFileName) || (e.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) continue;
        if (n == room) {
            Kept *more = realloc(all, (room = room * 2 + 64) * sizeof(Kept));
            if (!more) break;
            all = more;
        }
        wcscpy_s(all[n].name, 46, e.cFileName);
        all[n].size = spare && !wcscmp(spare, e.cFileName) ? own : (uint64_t)e.nFileSizeHigh << 32 | e.nFileSizeLow;
        all[n].used = (uint64_t)e.ftLastWriteTime.dwHighDateTime << 32 | e.ftLastWriteTime.dwLowDateTime;
        sum += all[n++].size;
    } while (FindNextFileW(d, &e));
    FindClose(d);
    if (sum > most) {
        qsort(all, n, sizeof(Kept), older);
        for (size_t i = 0; i < n && sum > most; i++) {
            if (spare && !wcscmp(spare, all[i].name)) continue;
            wchar_t *p = in_folder(folder, all[i].name);
            if (p && DeleteFileW(p)) sum -= all[i].size;
            free(p);
        }
    }
    free(all);
    return sum;
}

static void used_now(HANDLE h) {
    FILETIME t;
    GetSystemTimeAsFileTime(&t);
    SetFileTime(h, NULL, NULL, &t);
}
static uint64_t length_of(HANDLE h) { LARGE_INTEGER n; return GetFileSizeEx(h, &n) ? (uint64_t)n.QuadPart : 0; }

#define ALL_MAY (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)

// Opens or makes a file; 0 when that can not be. `afresh` puts a new one in its place.
uint64_t bm_disk_open(const uint8_t *folder, size_t fn, const uint8_t *name, size_t nn, uint64_t most, int32_t afresh) {
    File *f = calloc(1, sizeof *f);
    if (!f) return 0;
    f->owners = 1;
    f->h = INVALID_HANDLE_VALUE;
    f->folder = wide(folder, fn);
    f->most = most;
    if (f->folder && f->folder[0] && our_name(name, nn, f->name) && make_folder(f->folder)) {
        wchar_t *p = in_folder(f->folder, f->name);
        if (p && afresh) DeleteFileW(p);
        if (p) f->h = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, ALL_MAY, NULL, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        free(p);
    }
    if (f->h == INVALID_HANDLE_VALUE) { close_file(f); return 0; }
    used_now(f->h);
    f->own = length_of(f->h);
    return (uint64_t)(uintptr_t)f;
}
static File *file_of(uint64_t h) { return (File *)(uintptr_t)h; }
uint64_t bm_disk_length(uint64_t h) { return length_of(file_of(h)->h); }

// 1 when all of `out` was filled.
static bool get_all(HANDLE h, uint64_t at, uint8_t *out, size_t n) {
    while (n) {
        OVERLAPPED o = {.Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32)};
        DWORD k = 0;
        if (!ReadFile(h, out, n > (1u << 30) ? 1u << 30 : (DWORD)n, &k, &o) || !k) return false;
        out += k; at += k; n -= k;
    }
    return true;
}
static bool put_all(HANDLE h, uint64_t at, const uint8_t *d, size_t n) {
    while (n) {
        OVERLAPPED o = {.Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32)};
        DWORD k = 0;
        if (!WriteFile(h, d, n > (1u << 30) ? 1u << 30 : (DWORD)n, &k, &o) || !k) return false;
        d += k; at += k; n -= k;
    }
    return true;
}
int32_t bm_disk_get(uint64_t h, uint64_t at, uint8_t *out, size_t n) { return get_all(file_of(h)->h, at, out, n); }

static void do_put(Job *j) {
    // Another program may fill the folder too, so it is counted anew every four megabytes.
    static uint64_t used, since;
    static wchar_t *where;
    File *f = j->file;
    uint64_t margin = min(f->most / 8, 8u << 20);
    uint64_t own = max(f->own, j->at + j->n), more = own - f->own;
    if (!f->refused && (!where || wcscmp(where, f->folder) || since >= (4 << 20) || used + more > f->most - margin)) {
        uint64_t all = look(f->folder, f->most - margin, f->name, own);
        used = all > more ? all - more : 0;
        since = 0;
        free(where);
        where = _wcsdup(f->folder);
        ULARGE_INTEGER left;
        FILE_STANDARD_INFO here;
        bool low = !GetFileInformationByHandleEx(f->h, FileStandardInfo, &here, sizeof here) || here.DeletePending || !here.NumberOfLinks || // removed meanwhile
                   !GetDiskFreeSpaceExW(f->folder, &left, NULL, NULL) || left.QuadPart < 500000000;
        if (low || used + more > f->most - margin) f->refused = true;
    }
    if (!f->refused) {
        if (put_all(f->h, j->at, j->data, j->n) && put_all(f->h, j->mark_at, j->data + j->n, j->mn)) {
            used += more;
            f->own = own;
            since += j->n;
        } else f->refused = true;
    }
    f->waiting -= (int64_t)j->n;
}
// Writes `data`, and after it `mark`, which says that the data is there. 0 when it takes no more just now.
int32_t bm_disk_put(uint64_t h, uint64_t at, const uint8_t *data, size_t n, uint64_t mark_at, const uint8_t *mark, size_t mn) {
    File *f = file_of(h);
    if (f->refused || f->waiting > (1 << 20)) return 0;
    Job *j = calloc(1, sizeof *j + n + mn);
    if (!j) return 0;
    j->run = do_put;
    j->file = f;
    j->at = at; j->n = n; j->mark_at = mark_at; j->mn = mn;
    if (n) memcpy(j->data, data, n);
    if (mn) memcpy(j->data + n, mark, mn);
    f->owners++;
    f->waiting += (int64_t)n;
    if (later(j)) return 1;
    f->waiting -= (int64_t)n;
    f->owners--;
    free(j);
    return 0;
}
// 0 nothing is on its way, 1 something is, 2 it takes no more.
int32_t bm_disk_state(uint64_t h) { return file_of(h)->waiting ? 1 : file_of(h)->refused ? 2 : 0; }
// What is on its way still gets there.
void bm_disk_close(uint64_t h) { close_file(file_of(h)); }

// A small file as a whole: 0 bytes when it is not there or larger than `cap`.
size_t bm_disk_note(const uint8_t *folder, size_t fn, const uint8_t *name, size_t nn, uint8_t *out, size_t cap) {
    wchar_t n[46], *f = wide(folder, fn), *p = f && f[0] && our_name(name, nn, n) ? in_folder(f, n) : NULL;
    size_t got = 0;
    HANDLE h = p ? CreateFileW(p, GENERIC_READ | FILE_WRITE_ATTRIBUTES, ALL_MAY, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL) : INVALID_HANDLE_VALUE;
    if (h != INVALID_HANDLE_VALUE) {
        uint64_t len = length_of(h);
        if (len && len <= cap && get_all(h, 0, out, (size_t)len)) got = (size_t)len;
        used_now(h);
        CloseHandle(h);
    }
    free(p);
    free(f);
    return got;
}
// Writes it later, and puts it in the old one's place only when it is whole.
static void do_note(Job *j) {
    wchar_t temp[46];
    _snwprintf_s(temp, 46, _TRUNCATE, L"%040lx.temp", GetCurrentProcessId());
    wchar_t *half = in_folder(j->folder, temp), *to = in_folder(j->folder, j->name);
    if (half && to && make_folder(j->folder)) {
        HANDLE h = CreateFileW(half, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            bool whole = put_all(h, 0, j->data, j->n);
            CloseHandle(h);
            if (!whole || !MoveFileExW(half, to, MOVEFILE_REPLACE_EXISTING)) DeleteFileW(half);
        }
    }
    free(half);
    free(to);
}
void bm_disk_note_put(const uint8_t *folder, size_t fn, const uint8_t *name, size_t nn, const uint8_t *data, size_t n) {
    Job *j = calloc(1, sizeof *j + n);
    if (!j) return;
    j->run = do_note;
    j->n = n;
    if (n) memcpy(j->data, data, n);
    j->folder = wide(folder, fn);
    if (j->folder && j->folder[0] && our_name(name, nn, j->name) && later(j)) return;
    free(j->folder);
    free(j);
}
uint64_t bm_disk_size(const uint8_t *folder, size_t fn) {
    wchar_t *f = wide(folder, fn);
    uint64_t n = f ? look(f, UINT64_MAX, NULL, 0) : 0;
    free(f);
    return n;
}
static void do_clear(Job *j) { look(j->folder, 0, NULL, 0); }
// Removes every song; open files stay readable until they are closed.
void bm_disk_clear(const uint8_t *folder, size_t fn) {
    Job *j = calloc(1, sizeof *j);
    if (!j) return;
    HANDLE done = CreateEventW(NULL, TRUE, FALSE, NULL);
    j->run = do_clear;
    j->folder = wide(folder, fn);
    j->done = done;
    if (j->folder && done && later(j)) WaitForSingleObject(done, INFINITE);
    else { free(j->folder); free(j); }
    if (done) CloseHandle(done);
}
