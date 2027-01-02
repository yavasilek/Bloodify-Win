// The sound of one other process and those below it, for Spotify's Soloist: heard as it goes to the output (WASAPI's process
// loopback) and handed over as stereo f32 at 44.1 kHz.
//
// Windows can't keep a process from being heard and hear it nevertheless: what is taken comes after the volume that the
// mixer has for it. So that volume is set to -80 dB, which nobody hears, and what comes is made as much louder again. All of
// it is f32, so nothing is lost. If anything fails, the volume is put back: then the process is heard by itself again.
//
// One thread does all of it. Nothing runs, and nothing is allocated, before `sm_tap_new`.
#include "../mac/sound_mac.h"
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <avrt.h>
#include <tlhelp32.h>
#include <malloc.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define RATE 44100
#define RING (1u << 16) // frames, a power of two: more than a second
#define MS 1000000ull   // in ns
#ifndef HUSH
#define HUSH 0.0001f    // -80 dB
#endif

#define LET_GO(x) do { if (x) { (x)->lpVtbl->Release(x); (x) = NULL; } } while (0)

struct sm_tap {
    DWORD pid;
    bool mute;
    HANDLE wake, came, cancel;
    HANDLE thread;
    IMMDeviceEnumerator *all;
    IAudioClient *client;
    IAudioCaptureClient *capture;
    bool hushed; // every sound of the process is at -80 dB
    bool stray;  // something came that is louder: a new place in the mixer, or somebody moved the volume
    // Its places in the mixer that were made quiet. A process that is gone can't be looked up any more, but Windows keeps its
    // volume for the next time: through these it is still put back.
    ISimpleAudioVolume *quiet[16];
    int quiets;
    float *ring;
    _Atomic uint64_t opened;
    _Atomic int32_t error;
    _Atomic bool closing;
    // The thread's: `sounded` is the time of the last sample that wasn't 0.
    _Alignas(128) _Atomic uint64_t written, sounded;
    // The reader's.
    _Alignas(128) _Atomic uint64_t read;
};

static uint64_t now_ns(void) {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (uint64_t)(t.QuadPart / f.QuadPart) * 1000000000ull + (uint64_t)(t.QuadPart % f.QuadPart) * 1000000000ull / (uint64_t)f.QuadPart;
}

static void add(struct sm_tap *t, const float *in, uint64_t n) {
    uint64_t written = atomic_load_explicit(&t->written, memory_order_relaxed);
    float most = 0;
    // Before the ring is asked for room: whether there is sound must be known when nobody reads, too.
    for (uint64_t i = 0; i < 2 * n; i++) most = fmaxf(most, fabsf(in[i]));
    if (most > 0) atomic_store_explicit(&t->sounded, now_ns(), memory_order_relaxed);
    // Louder than full by far: this is the sound as it is.
    if (t->hushed ? most / HUSH >= 4 : most > 0) t->stray = true;
    float gain = t->hushed && !t->stray ? 1 / HUSH : 1;
    uint64_t room = RING - (written - atomic_load_explicit(&t->read, memory_order_acquire));
    if (n > room) n = room; // nobody reads: what comes too late is lost
    for (uint64_t i = 0; i < n; i++) {
        float *to = t->ring + 2 * ((written + i) % RING);
        to[0] = in[2 * i] * gain;
        to[1] = in[2 * i + 1] * gain;
    }
    atomic_store_explicit(&t->written, written + n, memory_order_release);
}

// ---- the volume that Windows' mixer has for the process

static const GUID id_all = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID id_enum = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID id_manager = {0x77AA99A0, 0x1BD6, 0x484F, {0x8B, 0xC7, 0x2C, 0x65, 0x4C, 0x9A, 0x9B, 0x6F}};
static const GUID id_control = {0xBFB7FF88, 0x7239, 0x4FC9, {0x8F, 0xA2, 0x07, 0xC9, 0x50, 0xBE, 0x9C, 0x6D}};
static const GUID id_volume = {0x87CE5498, 0x68D6, 0x44E5, {0x92, 0x15, 0x6D, 0xA4, 0x7E, 0xF8, 0x83, 0xD8}};
static const GUID id_client = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID id_capture = {0xC8ADBD64, 0xE71E, 0x48A0, {0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17}};
static const GUID id_done = {0x41D949AB, 0x9862, 0x444A, {0x80, 0xF6, 0xC2, 0x61, 0x33, 0x4D, 0xA5, 0xEB}};
static const GUID id_agile = {0x94EA2B94, 0xE9CC, 0x49E0, {0xC0, 0xFF, 0xEE, 0x64, 0xCA, 0x8F, 0x5B, 0x90}};

// The process and those it has started. To list all programs takes some ms, so it is done once for a look at the mixer.
typedef struct { DWORD pid[16]; int n; } Family;
static Family family_of(DWORD pid) {
    Family f = {{pid}, 1};
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W e = {.dwSize = sizeof e};
    if (s == INVALID_HANDLE_VALUE) return f;
    for (BOOL on = Process32FirstW(s, &e); on && f.n < 16; on = Process32NextW(s, &e)) if (e.th32ParentProcessID == pid) f.pid[f.n++] = e.th32ProcessID;
    CloseHandle(s);
    return f;
}
static bool is_in(const Family *f, DWORD pid) {
    for (int i = 0; i < f->n; i++) if (f->pid[i] == pid) return true;
    return false;
}

static void forget_quiet(struct sm_tap *t) {
    for (int i = 0; i < t->quiets; i++) LET_GO(t->quiet[i]);
    t->quiets = 0;
}

// Sets the volume of all that the process has on any output, and keeps hold of it. Answers whether there is something, and all
// of it is so now.
static bool set_volume(struct sm_tap *t, float volume) {
    IMMDeviceCollection *devices = NULL;
    UINT many = 0, found = 0, good = 0;
    if (!t->all || FAILED(t->all->lpVtbl->EnumAudioEndpoints(t->all, eRender, DEVICE_STATE_ACTIVE, &devices))) return false;
    Family ours = family_of(t->pid);
    devices->lpVtbl->GetCount(devices, &many);
    for (UINT i = 0; i < many; i++) {
        IMMDevice *d = NULL;
        IAudioSessionManager2 *m = NULL;
        IAudioSessionEnumerator *ss = NULL;
        int n = 0;
        if (SUCCEEDED(devices->lpVtbl->Item(devices, i, &d)) && SUCCEEDED(d->lpVtbl->Activate(d, &id_manager, CLSCTX_ALL, NULL, (void **)&m)) &&
            SUCCEEDED(m->lpVtbl->GetSessionEnumerator(m, &ss))) ss->lpVtbl->GetCount(ss, &n);
        for (int k = 0; k < n; k++) {
            IAudioSessionControl *c = NULL;
            IAudioSessionControl2 *c2 = NULL;
            ISimpleAudioVolume *v = NULL;
            DWORD pid = 0;
            if (SUCCEEDED(ss->lpVtbl->GetSession(ss, k, &c)) && SUCCEEDED(c->lpVtbl->QueryInterface(c, &id_control, (void **)&c2)) && SUCCEEDED(c2->lpVtbl->GetProcessId(c2, &pid)) &&
                pid && is_in(&ours, pid) && SUCCEEDED(c->lpVtbl->QueryInterface(c, &id_volume, (void **)&v))) {
                float is = -1;
                if (!found++) forget_quiet(t);
                if (t->quiets < (int)(sizeof t->quiet / sizeof *t->quiet)) { v->lpVtbl->AddRef(v); t->quiet[t->quiets++] = v; }
                if (SUCCEEDED(v->lpVtbl->GetMasterVolume(v, &is)) && fabsf(is - volume) <= volume * 0.01f) good++;
                else if (SUCCEEDED(v->lpVtbl->SetMasterVolume(v, volume, NULL))) good++;
            }
            LET_GO(v); LET_GO(c2); LET_GO(c);
        }
        LET_GO(ss); LET_GO(m); LET_GO(d);
    }
    LET_GO(devices);
    return found && good == found;
}

// ---- hearing it. From the Windows SDK 10.0.20348 on this stands in audioclientactivationparams.h.

typedef struct { int kind; struct { DWORD pid; int mode; } loopback; } Wanted; // kind 1: process loopback; mode 0: with those below it
typedef struct { IActivateAudioInterfaceCompletionHandler face; LONG refs; HANDLE done, cancel; } Waiter;

static HRESULT STDMETHODCALLTYPE waiter_ask(IActivateAudioInterfaceCompletionHandler *h, REFIID id, void **out) {
    bool ours = IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &id_done) || IsEqualGUID(id, &id_agile);
    *out = ours ? h : NULL;
    if (ours) h->lpVtbl->AddRef(h);
    return ours ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE waiter_addref(IActivateAudioInterfaceCompletionHandler *h) {
    return (ULONG)InterlockedIncrement(&((Waiter *)h)->refs);
}
static ULONG STDMETHODCALLTYPE waiter_release(IActivateAudioInterfaceCompletionHandler *h) {
    Waiter *w = (Waiter *)h;
    LONG left = InterlockedDecrement(&w->refs);
    if (left == 0) {
        if (w->done) CloseHandle(w->done);
        free(w);
    }
    return (ULONG)left;
}
static HRESULT STDMETHODCALLTYPE waiter_done(IActivateAudioInterfaceCompletionHandler *h, IActivateAudioInterfaceAsyncOperation *o) { (void)o; SetEvent(((Waiter *)h)->done); return S_OK; }
static IActivateAudioInterfaceCompletionHandlerVtbl waiter_table = {waiter_ask, waiter_addref, waiter_release, waiter_done};

static bool supports_process_loopback(void) {
    static _Atomic int32_t cached = -1;
    int32_t v = atomic_load_explicit(&cached, memory_order_relaxed);
    if (v >= 0) return v != 0;
    LONG(WINAPI *ask)(OSVERSIONINFOW *) = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    OSVERSIONINFOW info = { .dwOSVersionInfoSize = sizeof info };
    bool ok = !ask || (ask(&info) == 0 && info.dwBuildNumber >= 19041);
    atomic_store_explicit(&cached, ok ? 1 : 0, memory_order_relaxed);
    return ok;
}

static HRESULT open_capture(struct sm_tap *t) {
    if (!supports_process_loopback()) return E_NOTIMPL;
    Wanted w = {1, {t->pid, 0}};
    PROPVARIANT p = {.vt = VT_BLOB, .blob = {sizeof w, (BYTE *)&w}};
    Waiter *waiter = calloc(1, sizeof *waiter);
    if (!waiter) return E_OUTOFMEMORY;
    waiter->face.lpVtbl = &waiter_table;
    waiter->refs = 1;
    // Manual reset: a callback may complete before the activating thread begins its wait.
    waiter->done = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!waiter->done) { free(waiter); return HRESULT_FROM_WIN32(GetLastError()); }
    waiter->cancel = t->cancel;
    IActivateAudioInterfaceAsyncOperation *o = NULL;
    IUnknown *made = NULL;
    HRESULT e = ActivateAudioInterfaceAsync(L"VAD\\Process_Loopback", &id_client, &p, &waiter->face, &o), how = E_FAIL;
    if (SUCCEEDED(e)) {
        // The initial reference protects the event throughout the wait, including a fast callback.
        if (!o) e = E_FAIL;
        HANDLE waits[2] = {waiter->done, waiter->cancel};
        DWORD wr = WaitForMultipleObjects(2, waits, FALSE, 5000);
        if (SUCCEEDED(e) && wr != WAIT_OBJECT_0) {
            if (o) { o->lpVtbl->Release(o); o = NULL; }
            e = HRESULT_FROM_WIN32(wr == WAIT_OBJECT_0 + 1 ? ERROR_CANCELLED : ERROR_TIMEOUT);
        }
    }
    waiter->face.lpVtbl->Release(&waiter->face);
    if (SUCCEEDED(e) && o) e = o->lpVtbl->GetActivateResult(o, &how, &made);
    if (SUCCEEDED(e)) e = how;
    LET_GO(o);
    if (SUCCEEDED(e)) e = made->lpVtbl->QueryInterface(made, &id_client, (void **)&t->client);
    LET_GO(made);
    WAVEFORMATEX f = {.wFormatTag = WAVE_FORMAT_IEEE_FLOAT, .nChannels = 2, .nSamplesPerSec = RATE, .nAvgBytesPerSec = RATE * 8, .nBlockAlign = 8, .wBitsPerSample = 32};
    if (SUCCEEDED(e)) e = t->client->lpVtbl->Initialize(t->client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM, 0, 0, &f, NULL);
    if (SUCCEEDED(e)) e = t->client->lpVtbl->SetEventHandle(t->client, t->came);
    if (SUCCEEDED(e)) e = t->client->lpVtbl->GetService(t->client, &id_capture, (void **)&t->capture);
    if (SUCCEEDED(e)) e = t->client->lpVtbl->Start(t->client);
    if (SUCCEEDED(e)) t->opened = now_ns();
    return e;
}

static void close_capture(struct sm_tap *t) {
    if (t->client) t->client->lpVtbl->Stop(t->client);
    LET_GO(t->capture);
    LET_GO(t->client);
    t->opened = 0;
    if (t->mute) {
        for (int i = 0; i < t->quiets; i++) t->quiet[i]->lpVtbl->SetMasterVolume(t->quiet[i], 1, NULL);
        set_volume(t, 1);
        forget_quiet(t);
    }
    t->hushed = false;
}

static HRESULT take_in(struct sm_tap *t) {
    static const float silence[2 * 480];
    UINT32 n = 0;
    HRESULT e;
    while (SUCCEEDED(e = t->capture->lpVtbl->GetNextPacketSize(t->capture, &n)) && n) {
        BYTE *p;
        DWORD flags = 0;
        if (FAILED(e = t->capture->lpVtbl->GetBuffer(t->capture, &p, &n, &flags, NULL, NULL))) break;
        if (flags & AUDCLNT_BUFFERFLAGS_SILENT) for (UINT32 i = 0; i < n; i += 480) add(t, silence, n - i < 480 ? n - i : 480);
        else add(t, (const float *)p, n);
        t->capture->lpVtbl->ReleaseBuffer(t->capture, n);
    }
    return e;
}

static DWORD WINAPI run(void *arg) {
    struct sm_tap *t = arg;
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    CoCreateInstance(&id_all, NULL, CLSCTX_ALL, &id_enum, (void **)&t->all);
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, t->pid);
    DWORD task = 0;
    HANDLE pro = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    uint64_t looked = 0;
    while (!t->closing) {
        uint64_t now = now_ns();
        if (!process || WaitForSingleObject(process, 0) == WAIT_OBJECT_0) { // no more
            if (t->client) close_capture(t);
            WaitForSingleObject(t->wake, INFINITE);
            continue;
        }
        HRESULT e = t->closing ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : t->client ? take_in(t) : open_capture(t);
        t->error = FAILED(e) ? e : 0;
        if (FAILED(e)) {
            close_capture(t);
            // Unsupported capture rests until closed; other failures can try again after a second.
            bool unavailable = (e == E_NOTIMPL || e == E_NOINTERFACE) && !supports_process_loopback();
            WaitForSingleObject(t->wake, unavailable ? INFINITE : 1000);
            continue;
        }
        // It gets its place in the mixer only when it plays, and another one on another output. That is heard here too, so
        // nobody has to look for it all the time; Windows remembers the volume, so it is mostly right from the start. The
        // rare look is for one that was made smaller.
        if (t->mute && now - looked >= (t->stray ? 5 : 2000) * MS) {
            looked = now;
            t->stray = false;
            t->hushed = set_volume(t, HUSH);
        }
        HANDLE news[2] = {t->wake, t->came};
        WaitForMultipleObjects(2, news, FALSE, 100);
    }
    close_capture(t);
    LET_GO(t->all);
    if (pro) AvRevertMmThreadCharacteristics(pro);
    if (process) CloseHandle(process);
    if (SUCCEEDED(com)) CoUninitialize();
    return 0;
}

struct sm_tap *sm_tap_new(int32_t pid, bool mute) {
    struct sm_tap *t = _aligned_malloc(sizeof *t, 128);
    if (!t) return NULL;
    memset(t, 0, sizeof *t);
    t->pid = (DWORD)pid;
    t->mute = mute;
    t->ring = malloc(RING * 8);
    // A pid of 0 is nobody: only `sm_tap_put` brings sound.
    if (t->ring && pid <= 0) return t;
    t->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    t->came = CreateEventW(NULL, FALSE, FALSE, NULL);
    t->cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    t->thread = t->ring && t->wake && t->came && t->cancel ? CreateThread(NULL, 0, run, t, 0, NULL) : NULL;
    if (t->thread) return t;
    if (t->wake) CloseHandle(t->wake);
    if (t->came) CloseHandle(t->came);
    if (t->cancel) CloseHandle(t->cancel);
    free(t->ring);
    _aligned_free(t);
    return NULL;
}

void sm_tap_free(struct sm_tap *t) {
    if (!t) return;
    if (!t->wake) { free(t->ring); _aligned_free(t); return; }
    // Join the reader's only producer before its ring or events become inaccessible.
    t->closing = true;
    SetEvent(t->wake);
    SetEvent(t->cancel);
    WaitForSingleObject(t->thread, INFINITE);
    CloseHandle(t->thread);
    CloseHandle(t->wake);
    CloseHandle(t->came);
    CloseHandle(t->cancel);
    free(t->ring);
    _aligned_free(t);
}

uint64_t sm_tap_read(struct sm_tap *t, float *out, size_t samples) {
    uint64_t read = atomic_load_explicit(&t->read, memory_order_relaxed), n = atomic_load_explicit(&t->written, memory_order_acquire) - read;
    if (n > samples / 2) n = samples / 2;
    uint64_t slot = read % RING, piece = RING - slot < n ? RING - slot : n;
    memcpy(out, t->ring + 2 * slot, piece * 8);
    memcpy(out + 2 * piece, t->ring, (n - piece) * 8);
    atomic_store_explicit(&t->read, read + n, memory_order_release);
    return n;
}

void sm_tap_state(struct sm_tap *t, struct sm_tap_state *out) {
    uint64_t now = now_ns(), sounded = t->sounded, opened = t->opened, read = t->read;
    out->waiting = t->written - read;
    out->quiet_ms = !sounded ? UINT64_MAX : now > sounded ? (now - sounded) / MS : 0;
    out->open_ms = opened && now > opened ? (now - opened) / MS : 0;
    out->error = t->error;
    out->open = opened != 0;
}

// The thread's work without a process, for tests.
void sm_tap_put(struct sm_tap *t, const float *in, size_t samples) { add(t, in, samples / 2); }
