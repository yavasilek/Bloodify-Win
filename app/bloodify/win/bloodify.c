// What the window toolkit leaves out, on Windows: the media keys and what plays in Windows' own panel, the window's place,
// choosing folders, one program at a time. The same calls as `mac/bloodify.m`. All of it is called on the window's thread
// but bl_wake, bl_visible, bl_browse, bl_step and the pictures.
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.media.h>
#include <windows.storage.streams.h>
#include <SystemMediaTransportControlsInterop.h>
#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

// The same as in `build.sh`; `release.sh` makes sure of it.
#define VERSION "0.2.3"
#define WIN_SUFFIX "-win.1"

uint64_t blood_ui_post_event(uint64_t host, uint64_t kind, uint64_t mods, int64_t a, int64_t b);
float blood_ui_ui_scale(uint64_t host);
uint64_t blood_ui_toggle_fullscreen(uint64_t host);
void *ui_win_hwnd_for_host(uint64_t host);
uint64_t vd_sheet_new(uint64_t w, uint64_t h);
void vd_sheet_free(uint64_t t);
void vd_window(void *w);
void vd_fit(void);

#define LET_GO(x) do { if (x) { (x)->lpVtbl->Release(x); (x) = NULL; } } while (0)

static _Atomic uint64_t g_host = 0;
static _Atomic bool g_visible = true, g_pending = false, g_pulled = false;
static HWND g_window;

// One wake at a time is enough: the window looks at everything when it comes round.
void bl_wake(void) {
    uint64_t h = atomic_load(&g_host);
    if (h && !atomic_exchange(&g_pending, true)) blood_ui_post_event(h, 0x5001, 0, 0, 0);
}
void bl_awake(void) { atomic_store(&g_pending, false); }
void bl_host(uint64_t host) { atomic_store(&g_host, host); }
int32_t bl_visible(void) { return atomic_load(&g_visible); }

static wchar_t *wide(const uint8_t *p, size_t n) {
    int k = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)p, (int)n, NULL, 0) : 0;
    wchar_t *w = calloc((size_t)k + 1, sizeof *w);
    if (w && k) MultiByteToWideChar(CP_UTF8, 0, (const char *)p, (int)n, w, k);
    return w;
}
static uint64_t give(const wchar_t *s, uint8_t *out, size_t room) {
    int k = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    if (k <= 1 || (size_t)k > room) return 0; // the 0 at the end needs a place too
    WideCharToMultiByte(CP_UTF8, 0, s, -1, (char *)out, k, NULL, NULL);
    return (uint64_t)k - 1;
}

// ---- what the media keys and the folder panel say, for the window to fetch; they say it on threads of their own

typedef struct { int32_t what; double value; } Said;
static SRWLOCK g_lock = SRWLOCK_INIT;
static Said g_said[64];
static uint32_t g_head, g_tail;
static wchar_t *g_paths[64]; // of the folders chosen, in step with the 40s in `g_said`
static uint32_t g_path_head, g_path_tail;

static void say(int32_t what, double value) {
    AcquireSRWLockExclusive(&g_lock);
    if (g_tail - g_head < 64) g_said[g_tail++ % 64] = (Said){ what, value };
    ReleaseSRWLockExclusive(&g_lock);
    bl_wake();
}
int32_t bl_next(double *value) {
    AcquireSRWLockExclusive(&g_lock);
    Said s = { 0 };
    if (g_head != g_tail) s = g_said[g_head++ % 64];
    ReleaseSRWLockExclusive(&g_lock);
    if (s.what) *value = s.value;
    return s.what;
}
uint64_t bl_path(uint8_t *out, size_t room) {
    AcquireSRWLockExclusive(&g_lock);
    wchar_t *p = g_path_head != g_path_tail ? g_paths[g_path_head++ % 64] : NULL;
    ReleaseSRWLockExclusive(&g_lock);
    uint64_t n = p ? give(p, out, room) : 0;
    CoTaskMemFree(p);
    return n;
}

// The panel runs its own loop until it is closed, so it has a thread of its own: the music's clock goes on meanwhile.
static _Atomic bool g_choosing;
static DWORD WINAPI choose(void *arg) {
    const bool russian = (uintptr_t)arg != 0;
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IFileOpenDialog *d = NULL;
    IShellItemArray *all = NULL;
    DWORD n = 0;
    if (SUCCEEDED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&d))) {
        d->lpVtbl->SetOptions(d, FOS_PICKFOLDERS | FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM);
        d->lpVtbl->SetTitle(d, russian ? L"Выберите папки с музыкой" : L"Choose folders with songs");
        d->lpVtbl->SetOkButtonLabel(d, russian ? L"Добавить" : L"Add");
        if (SUCCEEDED(d->lpVtbl->Show(d, g_window)) && SUCCEEDED(d->lpVtbl->GetResults(d, &all))) all->lpVtbl->GetCount(all, &n);
    }
    for (DWORD i = 0; i < n; i++) {
        IShellItem *x = NULL;
        wchar_t *p = NULL;
        if (SUCCEEDED(all->lpVtbl->GetItemAt(all, i, &x))) x->lpVtbl->GetDisplayName(x, SIGDN_FILESYSPATH, &p);
        LET_GO(x);
        if (!p) continue;
        AcquireSRWLockExclusive(&g_lock);
        bool room = g_path_tail - g_path_head < 64 && g_tail - g_head < 64;
        if (room) g_paths[g_path_tail++ % 64] = p;
        ReleaseSRWLockExclusive(&g_lock);
        if (room) say(40, 0); else CoTaskMemFree(p);
    }
    LET_GO(all);
    LET_GO(d);
    if (SUCCEEDED(com)) CoUninitialize();
    atomic_store(&g_choosing, false);
    return 0;
}
void bl_folder(int32_t russian) {
    if (atomic_exchange(&g_choosing, true)) return;
    HANDLE t = CreateThread(NULL, 0, choose, (void *)(uintptr_t)(russian != 0), 0, NULL);
    if (t) CloseHandle(t); else atomic_store(&g_choosing, false);
}

// ---- Windows' own panel of what plays, and the media keys, which reach us through it

typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControls Controls;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsDisplayUpdater Panel;
typedef __x_ABI_CWindows_CMedia_CIMusicDisplayProperties Music;
typedef __x_ABI_CWindows_CMedia_CIMusicDisplayProperties2 Music2;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsButtonPressedEventArgs Pressed;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControls2 Controls2;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsTimelineProperties Timeline;
typedef __x_ABI_CWindows_CMedia_CIPlaybackPositionChangeRequestedEventArgs Sought;
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CPlaybackPositionChangeRequestedEventArgs Seeker;
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CPlaybackPositionChangeRequestedEventArgsVtbl SeekerTable;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStream Stream;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamReference Picture;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamReferenceStatics Pictures;
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgs Handler;
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgsVtbl HandlerTable;

static const GUID id_controls = { 0x99fa3ff4, 0x1742, 0x42a6, { 0x90, 0x2e, 0x08, 0x7d, 0x41, 0xf9, 0x65, 0xec } };
static const GUID id_interop = { 0xddb0472d, 0xc911, 0x4a1f, { 0x86, 0xd9, 0xdc, 0x3d, 0x71, 0xa9, 0x5f, 0x5a } };
static const GUID id_handler = { 0x0557e996, 0x7b23, 0x5bae, { 0xaa, 0x81, 0xea, 0x0d, 0x67, 0x11, 0x43, 0xa4 } };
static const GUID id_controls2 = { 0xea98d2f6, 0x7f3c, 0x4af2, { 0xa5, 0x86, 0x72, 0x88, 0x98, 0x08, 0xef, 0xb1 } };
static const GUID id_timeline = { 0x5125316a, 0xc3a2, 0x475b, { 0x85, 0x07, 0x93, 0x53, 0x4d, 0xc8, 0x8f, 0x15 } };
static const GUID id_seeker = { 0x44e34f15, 0xbdc0, 0x50a7, { 0xac, 0xe4, 0x39, 0xe9, 0x1f, 0xb7, 0x53, 0xf1 } };
static const GUID id_music2 = { 0x00368462, 0x97d3, 0x44b9, { 0xb0, 0x0f, 0x00, 0x8a, 0xfc, 0xef, 0xaf, 0x18 } };
static const GUID id_stream = { 0x905a0fe1, 0xbc53, 0x11df, { 0x8c, 0x49, 0x00, 0x1e, 0x4f, 0xc6, 0x86, 0xda } };
static const GUID id_pictures = { 0x857309dc, 0x3fbf, 0x4e7d, { 0x98, 0x6f, 0xef, 0x3b, 0x1a, 0x07, 0xa9, 0x64 } };
static const GUID id_agile = { 0x94ea2b94, 0xe9cc, 0x49e0, { 0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90 } };
STDAPI CreateRandomAccessStreamOverStream(IStream *stream, int options, REFIID riid, void **ppv);

// The toolkit asks for this one, and the libraries of older Windows SDKs don't have it.
__declspec(selectany) extern const GUID IID_IDXGIFactory6 = { 0xc1b6694f, 0xff09, 0x44a9, { 0xb0, 0x3c, 0x77, 0x90, 0x0a, 0x0a, 0x1d, 0x17 } };

static Controls *g_controls;
static Controls2 *g_place; // the song's place; NULL where Windows has none
static IStream *g_art;

static HRESULT STDMETHODCALLTYPE handler_ask(Handler *h, REFIID id, void **out) {
    bool ours = IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &id_handler) || IsEqualGUID(id, &id_agile);
    *out = ours ? h : NULL;
    return ours ? S_OK : E_NOINTERFACE;
}
// It lives as long as the program.
static ULONG STDMETHODCALLTYPE handler_count(Handler *h) { (void)h; return 1; }
static HRESULT STDMETHODCALLTYPE handler_go(Handler *h, Controls *c, Pressed *p) {
    (void)h; (void)c;
    enum __x_ABI_CWindows_CMedia_CSystemMediaTransportControlsButton b;
    if (FAILED(p->lpVtbl->get_Button(p, &b))) return S_OK;
    switch (b) {
    case SystemMediaTransportControlsButton_Play: say(4, 0); break;
    case SystemMediaTransportControlsButton_Pause: case SystemMediaTransportControlsButton_Stop: say(5, 0); break;
    case SystemMediaTransportControlsButton_Next: say(2, 0); break;
    case SystemMediaTransportControlsButton_Previous: say(3, 0); break;
    default: break;
    }
    return S_OK;
}
static HandlerTable g_table = { handler_ask, handler_count, handler_count, handler_go };
static Handler g_handler = { &g_table };

static HRESULT STDMETHODCALLTYPE seeker_ask(Seeker *h, REFIID id, void **out) {
    bool ours = IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &id_seeker) || IsEqualGUID(id, &id_agile);
    *out = ours ? h : NULL;
    return ours ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE seeker_count(Seeker *h) { (void)h; return 1; }
static HRESULT STDMETHODCALLTYPE seeker_go(Seeker *h, Controls *c, Sought *p) {
    (void)h; (void)c;
    __x_ABI_CWindows_CFoundation_CTimeSpan t;
    if (SUCCEEDED(p->lpVtbl->get_RequestedPlaybackPosition(p, &t)) && t.Duration >= 0) say(6, (double)t.Duration / 1e7);
    return S_OK;
}
static SeekerTable g_seeks = { seeker_ask, seeker_count, seeker_count, seeker_go };
static Seeker g_seeker = { &g_seeks };

static HRESULT factory(const wchar_t *name, const GUID *id, void **out) {
    HSTRING_HEADER room;
    HSTRING s;
    HRESULT e = WindowsCreateStringReference(name, (UINT32)wcslen(name), &room, &s);
    return FAILED(e) ? e : RoGetActivationFactory(s, id, out);
}
static void take_media_keys(void) {
    RoInitialize(RO_INIT_SINGLETHREADED); // the toolkit may have done it already
    ISystemMediaTransportControlsInterop *i = NULL;
    if (SUCCEEDED(factory(L"Windows.Media.SystemMediaTransportControls", &id_interop, (void **)&i))) i->lpVtbl->GetForWindow(i, g_window, &id_controls, (void **)&g_controls);
    LET_GO(i);
    if (!g_controls) return;
    EventRegistrationToken t;
    g_controls->lpVtbl->put_IsPlayEnabled(g_controls, TRUE);
    g_controls->lpVtbl->put_IsPauseEnabled(g_controls, TRUE);
    g_controls->lpVtbl->put_IsNextEnabled(g_controls, TRUE);
    g_controls->lpVtbl->put_IsPreviousEnabled(g_controls, TRUE);
    g_controls->lpVtbl->put_IsEnabled(g_controls, FALSE);
    g_controls->lpVtbl->add_ButtonPressed(g_controls, &g_handler, &t);
    if (SUCCEEDED(g_controls->lpVtbl->QueryInterface(g_controls, &id_controls2, (void **)&g_place))) g_place->lpVtbl->add_PlaybackPositionChangeRequested(g_place, &g_seeker, &t);
}

typedef HRESULT(STDMETHODCALLTYPE *Put)(void *, HSTRING);
static void put(void *m, Put f, const uint8_t *p, size_t n) {
    wchar_t *w = wide(p, n);
    HSTRING s = NULL;
    if (w && SUCCEEDED(WindowsCreateString(w, (UINT32)wcslen(w), &s))) f(m, s);
    WindowsDeleteString(s);
    free(w);
}
static void put_art(Panel *p) {
    Pictures *all = NULL;
    Stream *s = NULL;
    Picture *made = NULL;
    if (g_art && SUCCEEDED(factory(L"Windows.Storage.Streams.RandomAccessStreamReference", &id_pictures, (void **)&all)) &&
        SUCCEEDED(CreateRandomAccessStreamOverStream(g_art, 0, &id_stream, (void **)&s))) all->lpVtbl->CreateFromStream(all, s, &made);
    p->lpVtbl->put_Thumbnail(p, made);
    LET_GO(made);
    LET_GO(s);
    LET_GO(all);
}
// Windows counts on from here by itself while the song plays.
static void put_place(double length, double at) {
    HSTRING_HEADER room;
    HSTRING s;
    IInspectable *made = NULL;
    Timeline *t = NULL;
    const wchar_t *name = L"Windows.Media.SystemMediaTransportControlsTimelineProperties";
    if (!g_place || FAILED(WindowsCreateStringReference(name, (UINT32)wcslen(name), &room, &s)) || FAILED(RoActivateInstance(s, &made))) return;
    if (SUCCEEDED(made->lpVtbl->QueryInterface(made, &id_timeline, (void **)&t))) {
        __x_ABI_CWindows_CFoundation_CTimeSpan none = { 0 }, all = { (INT64)(length * 1e7) }, now = { (INT64)(fmin(at, length) * 1e7) };
        t->lpVtbl->put_StartTime(t, none);
        t->lpVtbl->put_MinSeekTime(t, none);
        t->lpVtbl->put_EndTime(t, all);
        t->lpVtbl->put_MaxSeekTime(t, all);
        t->lpVtbl->put_Position(t, now);
        g_place->lpVtbl->UpdateTimelineProperties(g_place, t);
    }
    LET_GO(t);
    LET_GO(made);
}
void bl_now(const uint8_t *name, size_t nn, const uint8_t *by, size_t bn, const uint8_t *album, size_t an, double length, double at, int32_t state) {
    if (!g_controls) return;
    put_place(length, at);
    g_controls->lpVtbl->put_IsEnabled(g_controls, state != 0);
    g_controls->lpVtbl->put_PlaybackStatus(g_controls, state == 0 ? MediaPlaybackStatus_Closed : state == 1 ? MediaPlaybackStatus_Playing : MediaPlaybackStatus_Paused);
    Panel *p = NULL;
    Music *m = NULL;
    if (FAILED(g_controls->lpVtbl->get_DisplayUpdater(g_controls, &p))) return;
    if (state == 0) p->lpVtbl->ClearAll(p);
    else if (SUCCEEDED(p->lpVtbl->put_Type(p, MediaPlaybackType_Music)) && SUCCEEDED(p->lpVtbl->get_MusicProperties(p, &m))) {
        put(m, (Put)(void *)m->lpVtbl->put_Title, name, nn);
        put(m, (Put)(void *)m->lpVtbl->put_Artist, by, bn);
        Music2 *more = NULL;
        if (SUCCEEDED(m->lpVtbl->QueryInterface(m, &id_music2, (void **)&more))) put(more, (Put)(void *)more->lpVtbl->put_AlbumTitle, album, an);
        LET_GO(more);
        put_art(p);
    }
    p->lpVtbl->Update(p);
    LET_GO(m);
    LET_GO(p);
}
// The cover as a BMP in memory, the picture that needs no maker.
void bl_art(const uint8_t *rgba, size_t n, uint32_t side) {
    LET_GO(g_art);
    if (!side || n != (size_t)side * side * 4) return;
    BITMAPFILEHEADER f = { .bfType = 0x4D42, .bfSize = (DWORD)(54 + n), .bfOffBits = 54 };
    BITMAPINFOHEADER i = { .biSize = 40, .biWidth = (LONG)side, .biHeight = -(LONG)side, .biPlanes = 1, .biBitCount = 32 };
    uint8_t *b = malloc(54 + n);
    if (!b) return;
    memcpy(b, &f, 14);
    memcpy(b + 14, &i, 40);
    for (size_t k = 0; k < n; k += 4) { b[54 + k] = rgba[k + 2]; b[55 + k] = rgba[k + 1]; b[56 + k] = rgba[k]; b[57 + k] = 255; }
    g_art = SHCreateMemStream(b, (UINT)(54 + n));
    free(b);
}

// ---- the window

static bool place_file(wchar_t *out, size_t room) {
    wchar_t home[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", home, MAX_PATH);
    return n && n < MAX_PATH && _snwprintf_s(out, room, _TRUNCATE, L"%ls\\Bloodify-Win\\window", home) > 0;
}
static void keep_place(void) {
    WINDOWPLACEMENT p = { .length = sizeof p };
    wchar_t path[MAX_PATH + 32];
    // In full screen it has no frame, and that place isn't the one to come back to.
    if (!g_window || !(GetWindowLongW(g_window, GWL_STYLE) & WS_CAPTION) || !GetWindowPlacement(g_window, &p) || !place_file(path, MAX_PATH + 32)) return;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD n;
    if (f != INVALID_HANDLE_VALUE) { WriteFile(f, &p, sizeof p, &n, NULL); CloseHandle(f); }
}
static void take_place(void) {
    WINDOWPLACEMENT p = { 0 };
    wchar_t path[MAX_PATH + 32];
    if (!place_file(path, MAX_PATH + 32)) return;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    DWORD n = 0;
    if (f == INVALID_HANDLE_VALUE) return;
    ReadFile(f, &p, sizeof p, &n, NULL);
    CloseHandle(f);
    if (n != sizeof p || p.length != sizeof p) return;
    // A screen that is gone: Windows brings the window back onto one that is there.
    p.showCmd = p.showCmd == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
    p.flags = 0;
    // Twice: on the way to a screen of another scale the toolkit makes the window as much larger or smaller, and the next
    // start would do it again.
    SetWindowPlacement(g_window, &p);
    SetWindowPlacement(g_window, &p);
}

// How many copies the clipboard had seen when the person went to get a key; 0 while nobody does.
static DWORD g_copies;

#define WAKE_TIMER 0xB100D
static LRESULT CALLBACK beside(HWND w, UINT m, WPARAM a, LPARAM b, UINT_PTR id, DWORD_PTR data) {
    (void)id; (void)data;
    if (m == WM_RBUTTONDOWN || m == WM_RBUTTONUP) {
        // The toolkit leaves the right button alone. Here it goes the way of the left one: 4 is down, 5 is up, the place in
        // sixteenths of a point, the button from bit 16 on.
        uint64_t h = atomic_load(&g_host);
        double k = 16.0 / (GetDpiForWindow(w) / 96.0 * fmax(blood_ui_ui_scale(h), 0.1));
        uint64_t mods = (a & MK_CONTROL ? 1 : 0) | (a & MK_SHIFT ? 2 : 0) | (GetKeyState(VK_MENU) < 0 ? 4 : 0);
        blood_ui_post_event(h, m == WM_RBUTTONDOWN ? 4 : 5, mods | 1u << 16, lround(GET_X_LPARAM(b) * k), lround(GET_Y_LPARAM(b) * k));
        return 0;
    }
    if (m == WM_XBUTTONDOWN) { say(GET_XBUTTON_WPARAM(a) == XBUTTON1 ? 42 : 43, 0); return TRUE; } // back and forward
    if (m == WM_ACTIVATE && LOWORD(a) != WA_INACTIVE && g_copies) say(41, 0);
    if (m == WM_DESTROY) { keep_place(); g_window = NULL; }
    if (m == WM_SIZE && atomic_exchange(&g_visible, a != SIZE_MINIMIZED) != (a != SIZE_MINIMIZED)) bl_wake();
    if (m == WM_SIZE && a != SIZE_MINIMIZED) vd_fit();
    if (m == WM_ENTERSIZEMOVE || m == WM_EXITSIZEMOVE) { atomic_store(&g_pulled, m == WM_ENTERSIZEMOVE); bl_wake(); }
    if (m == WM_TIMER && a == WAKE_TIMER) { KillTimer(w, WAKE_TIMER); bl_wake(); return 0; }
    return DefSubclassProc(w, m, a, b);
}

int32_t bl_setup(uint64_t host) {
    atomic_store(&g_host, host);
    g_window = ui_win_hwnd_for_host(host);
    if (!g_window) return 0;
    SetWindowSubclass(g_window, beside, 1, 0);
    wchar_t at[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, at, MAX_PATH);
    wchar_t *end = n && n < MAX_PATH ? wcsrchr(at, L'\\') : NULL;
    if (end && !wcscpy_s(end + 1, (size_t)(at + MAX_PATH - end - 1), L"icon.ico")) for (int big = 0; big < 2; big++) {
        int side = GetSystemMetricsForDpi(big ? SM_CXICON : SM_CXSMICON, GetDpiForWindow(g_window));
        HANDLE i = LoadImageW(NULL, at, IMAGE_ICON, side, side, LR_LOADFROMFILE);
        if (i) SendMessageW(g_window, WM_SETICON, big ? ICON_BIG : ICON_SMALL, (LPARAM)i);
    }
    take_place();
    vd_window(g_window);
    take_media_keys();
    return 1;
}

int32_t bl_alone(void) {
    CreateMutexW(NULL, FALSE, L"Local\\io.github.yavasilek.bloodify.win");
    if (GetLastError() != ERROR_ALREADY_EXISTS) return 1;
    HWND w = FindWindowW(L"BloodUiWindowClass", L"Bloodify Win");
    if (!w) return 0;
    if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
    SetForegroundWindow(w);
    return 0;
}

// Only macOS keeps the thread meanwhile in a way that the toolkit doesn't follow by itself.
void bl_before(void) {}
int32_t bl_follow(void) { return 0; }
// While the window is moved or pulled the visuals keep their pixels, and are stretched.
int32_t bl_live(void) { return atomic_load(&g_pulled); }
void bl_size(double *w, double *h) {
    RECT r = { 0 };
    // Put away, it has no size: the last one stays.
    if (!g_window || IsIconic(g_window) || !GetClientRect(g_window, &r)) return;
    double k = GetDpiForWindow(g_window) / 96.0;
    *w = r.right / k;
    *h = r.bottom / k;
}
void bl_lights(int32_t on) { (void)on; }
void bl_drag(int32_t twice) {
    if (twice) { ShowWindow(g_window, IsZoomed(g_window) ? SW_RESTORE : SW_MAXIMIZE); return; }
    if (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) >= 0) return;
    ReleaseCapture();
    PostMessageW(g_window, WM_NCLBUTTONDOWN, HTCAPTION, (LPARAM)GetMessagePos());
}
void bl_fullscreen(void) { blood_ui_toggle_fullscreen(atomic_load(&g_host)); }
// Until the pointer moves, when the toolkit sets it again.
void bl_hide_pointer(void) { SetCursor(NULL); }
// The window draws the song's place itself; only the wish to be asked again in `wake` ms is heard.
void bl_line(int32_t what, double at, double total, double wake, double zoom, const uint8_t *font, size_t n) {
    (void)what; (void)at; (void)total; (void)zoom; (void)font; (void)n;
    if (!g_window) return;
    if (wake > 0) SetTimer(g_window, WAKE_TIMER, (UINT)wake, NULL); else KillTimer(g_window, WAKE_TIMER);
}
double bl_pointer_up(void) { return -1; }
// Windows keeps a program that makes sound awake by itself, and there is no second Bloodify inside another program.
void bl_busy(int32_t on) { (void)on; }
void bl_playing(void) {}

static void copy(const wchar_t *w) {
    size_t n = (wcslen(w) + 1) * sizeof *w;
    if (!OpenClipboard(g_window)) return;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n);
    if (g) {
        memcpy(GlobalLock(g), w, n);
        GlobalUnlock(g);
        EmptyClipboard();
        if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
    }
    CloseClipboard();
}
void bl_copy(const uint8_t *s, size_t n) {
    wchar_t *w = wide(s, n);
    if (w) copy(w);
    free(w);
}
int32_t bl_still(void) {
    BOOL moves = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &moves, 0);
    return !moves;
}

// ---- a key from the clipboard: nothing is read unless something was copied after they went to get one, and then once

void bl_key_watch(void) { g_copies = GetClipboardSequenceNumber(); }
// A key of Spotify's, with room around it: `spak_` and 12 to 400 signs of its kind. Where it begins, and how long it is.
static size_t key_in(const wchar_t **s) {
    const wchar_t *p = *s + wcsspn(*s, L" \t\r\n");
    size_t n = wcscspn(p, L" \t\r\n"), signs = 0;
    *s = p;
    if (wcsncmp(p, L"spak_", 5) || n < 17 || n > 405 || p[n + wcsspn(p + n, L" \t\r\n")]) return 0;
    for (const wchar_t *c = p + 5; c < p + n; c++) signs += (*c < 128 && iswalnum(*c)) || wcschr(L"_.~+/=-", *c);
    return signs == n - 5 ? n : 0;
}
uint64_t bl_key_copied(uint8_t *out, size_t room) {
    DWORD now = GetClipboardSequenceNumber();
    if (!g_copies || now == g_copies || !OpenClipboard(g_window)) return 0;
    g_copies = now;
    HGLOBAL g = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *p = g ? GlobalLock(g) : NULL;
    size_t n = p ? key_in(&p) : 0;
    if (n > room) n = 0;
    for (size_t i = 0; i < n; i++) out[i] = (uint8_t)p[i];
    if (g) GlobalUnlock(g);
    CloseClipboard();
    return n;
}

int32_t bl_pid(void) { return (int32_t)GetCurrentProcessId(); }

// The last steps on the way to a song, and when: any thread may tell one.
static struct { ULONGLONG at; char what[160]; } g_steps[40];
static uint32_t g_step;
void bl_step(const uint8_t *s, size_t n) {
    char b[512];
    if (n >= sizeof b) n = sizeof b - 1;
    memcpy(b, s, n);
    b[n] = 0;
    char *what = strstr(b, " ms: ");
    what = what ? what + 5 : b;
    while (*what == '+' || *what == ' ') what++;
    AcquireSRWLockExclusive(&g_lock);
    g_steps[g_step % 40].at = GetTickCount64();
    strncpy_s(g_steps[g_step++ % 40].what, 160, what, _TRUNCATE);
    ReleaseSRWLockExclusive(&g_lock);
}
// Only what helps: no names, no account, no songs.
void bl_details(const uint8_t *why, size_t n) {
    static char t[12000];
    LONG(WINAPI *ask)(OSVERSIONINFOW *) = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    OSVERSIONINFOW v = { .dwOSVersionInfoSize = sizeof v };
    if (ask) ask(&v);
    int k = snprintf(t, sizeof t, "Bloodify %s, Windows %lu.%lu.%lu\r\n%.*s\r\nSteps, in seconds before now:\r\n", VERSION WIN_SUFFIX, v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber, (int)(n < 2000 ? n : 2000), (const char *)why);
    AcquireSRWLockShared(&g_lock);
    for (uint32_t i = g_step > 40 ? g_step - 40 : 0; i < g_step; i++) k += snprintf(t + k, sizeof t - (size_t)k, "%8.1f  %s\r\n", (double)(GetTickCount64() - g_steps[i % 40].at) / 1000, g_steps[i % 40].what);
    ReleaseSRWLockShared(&g_lock);
    bl_copy((const uint8_t *)t, strlen(t));
}
void bl_reveal(const uint8_t *s, size_t n) {
    wchar_t *w = wide(s, n);
    if (!w) return;
    for (wchar_t *c = w; *c; c++) if (*c == L'/') *c = L'\\';
    DWORD a = GetFileAttributesW(w);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) ShellExecuteW(g_window, L"open", w, NULL, NULL, SW_SHOWNORMAL);
    else if (a != INVALID_FILE_ATTRIBUTES) {
        size_t room = wcslen(w) + 12;
        wchar_t *say_ = calloc(room, sizeof *say_);
        if (say_) { _snwprintf_s(say_, room, _TRUNCATE, L"/select,\"%ls\"", w); ShellExecuteW(g_window, L"open", L"explorer.exe", say_, NULL, SW_SHOWNORMAL); }
        free(say_);
    }
    free(w);
}
void bl_browse(const uint8_t *s, size_t n) {
    wchar_t *w = wide(s, n);
    // Called on threads which have no COM of their own, and the shell may want it.
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (w && !_wcsnicmp(w, L"https://", 8)) ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
    if (SUCCEEDED(com)) CoUninitialize();
    free(w);
}

// ---- pictures the visuals are drawn on; the window shows them

void bl_texture_free(uint64_t t) { vd_sheet_free(t); }
// `out` has room for a second view of each, which only the Mac has: those stay 0.
int32_t bl_textures(uint64_t w, uint64_t h, uint64_t *out, size_t n) {
    for (size_t i = 0; i < n / 2; i++) if (!(out[i] = vd_sheet_new(w, h))) {
        while (i--) vd_sheet_free(out[i]);
        return 0;
    }
    return 1;
}

// ---- itself

// The program's folder when it has the fonts beside it, else "".
uint64_t bl_resources(uint8_t *out, size_t room) {
    wchar_t at[MAX_PATH + 8];
    DWORD n = GetModuleFileNameW(NULL, at, MAX_PATH);
    wchar_t *end = n && n < MAX_PATH ? wcsrchr(at, L'\\') : NULL;
    if (!end || wcscpy_s(end, (size_t)(at + MAX_PATH + 8 - end), L"\\fonts") || GetFileAttributesW(at) == INVALID_FILE_ATTRIBUTES) return 0;
    *end = 0;
    return give(at, out, room);
}
// Megabytes in use as the Task Manager counts them, and the seconds of processor time so far.
double bl_memory(void) {
    PROCESS_MEMORY_COUNTERS_EX c = { .cb = sizeof c };
    return GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&c, sizeof c) ? c.PrivateUsage / 1048576.0 : 0;
}
double bl_cpu(void) {
    FILETIME a, b, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u)) return 0;
    return (double)(((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((uint64_t)u.dwHighDateTime << 32 | u.dwLowDateTime)) / 1e7;
}
// Memory that was freed but kept for later goes back to Windows.
void bl_give_back(void) { HeapCompact(GetProcessHeap(), 0); }
// Everything is saved: the threads that wait for the network need not be waited for.
void bl_leave(void) { keep_place(); TerminateProcess(GetCurrentProcess(), 0); }
