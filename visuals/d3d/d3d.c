// Direct3D 11 for `d3d.blood`: two pictures take turns, and a third is what the screen shows. In a window it lies on a layer of
// its own right under the window's (DirectComposition), so nobody copies it. Without a window it is read back as bytes.
#include <windows.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi1_3.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LET_GO(x) do { if (x) { IUnknown_Release((IUnknown *)(x)); (x) = NULL; } } while (0)
#define HEARD (8832 * 4)
#define PARAMS 4096
#define STRIPS 16

static const char SHOW[] =
    "Texture2D<float4> picture : register(t0); SamplerState smooth_ : register(s0); cbuffer C : register(b0) { uint count; };\n"
    "float4 show_vs(uint i : SV_VertexID) : SV_Position { return float4(float2((float)((i << 1u) & 2u), (float)(i & 2u)) * 2.0f - 1.0f, 0.0f, 1.0f); }\n"
    "float noise_(uint2 p, uint n) {\n"
    "  uint h = p.x * 1597334677u ^ p.y * 3812015801u ^ n * 2798796415u;\n"
    "  h = (h ^ (h >> 16u)) * 1664525u + 1013904223u; h ^= h >> 15u; h *= 2246822519u; h ^= h >> 13u;\n"
    "  return (float)(h >> 8u) / 16777216.0f;\n"
    "}\n"
    "float4 show_ps(float4 pos : SV_Position) : SV_Target {\n"
    "  float2 size; picture.GetDimensions(size.x, size.y);\n"
    "  float3 c = clamp(picture.SampleLevel(smooth_, pos.xy / size, 0).rgb, 0.0f, 1.0f);\n"
    "  uint2 p = (uint2)pos.xy;\n"
    "  float3 n = float3(noise_(p, count * 3u), noise_(p, count * 3u + 1u), noise_(p, count * 3u + 2u));\n"
    "  return float4(c + (n - 0.5f) / 255.0f, 1.0f);\n"
    "}\n"
    "float4 again_vs(uint i : SV_VertexID, out float2 at : AT) : SV_Position { at = float2((float)((i << 1u) & 2u), (float)(i & 2u)); return float4(at.x * 2.0f - 1.0f, 1.0f - at.y * 2.0f, 0.0f, 1.0f); }\n"
    "float4 again_ps(float4 pos : SV_Position, float2 at : AT) : SV_Target { return picture.SampleLevel(smooth_, at, 0); }\n";

typedef struct {
    UINT w, h;
    ID3D11Device *device;
    ID3D11DeviceContext *c;
    ID3D11DeviceContext4 *c4;
    ID3D11Fence *fence;
    HANDLE done;
    UINT64 turn;
    ID3D11VertexShader *vs, *show_vs;
    ID3D11PixelShader *look, *show;
    ID3D11SamplerState *smooth;
    ID3D11RasterizerState *cut;
    ID3D11Buffer *frame, *params, *heard, *count;
    ID3D11Texture2D *picture[2], *out, *back;
    ID3D11ShaderResourceView *see[2], *hear;
    ID3D11RenderTargetView *onto[2], *onto_out;
    ID3D11Query *whole, *from, *to;
    IDXGISwapChain1 *chain; // what lies under the window; else NULL
    HANDLE next;            // the screen has taken the last one
    bool waits;             // and nobody has looked yet whether it has
    bool shown;             // it has a picture, and the layer has it
    int last;               // which of the two pictures is the newest
} Stage;

// ---- the chip, kept from one stage to the next: to ask Windows for it takes a fifth of a second
// `last`: the picture of the stage before under the window; the next one, of another size, goes on from it.
static _Thread_local struct { ID3D11Device *device; ID3D11DeviceContext *c; LUID of; ID3D11ShaderResourceView *last; bool resizes; } g_chip;
static HWND _Atomic g_window;

// On battery the one that the window's screen hangs on, so that the strong one of a laptop sleeps; the pictures get fewer
// pixels if that one is slower. NULL otherwise: Windows' choice, which a person can change in its settings.
static IDXGIAdapter1 *chip_to_spare(void) {
    HWND w = g_window;
    SYSTEM_POWER_STATUS p;
    IDXGIFactory1 *f = NULL;
    IDXGIAdapter1 *a = NULL, *found = NULL;
    if (!w || !GetSystemPowerStatus(&p) || p.ACLineStatus != 0 || FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) return NULL;
    HMONITOR screen = MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST);
    for (UINT i = 0; !found && IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; i++) {
        IDXGIOutput *o = NULL;
        DXGI_OUTPUT_DESC d;
        for (UINT k = 0; !found && IDXGIAdapter1_EnumOutputs(a, k, &o) == S_OK; k++) {
            if (SUCCEEDED(IDXGIOutput_GetDesc(o, &d)) && d.Monitor == screen) found = a;
            LET_GO(o);
        }
        if (!found) LET_GO(a);
    }
    LET_GO(f);
    return found;
}
static void drop_chip(void) { LET_GO(g_chip.last); LET_GO(g_chip.c); LET_GO(g_chip.device); }
static HRESULT take_chip(Stage *s) {
    D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0;
    IDXGIAdapter1 *a = chip_to_spare();
    DXGI_ADAPTER_DESC1 d = {0};
    if (a) IDXGIAdapter1_GetDesc1(a, &d);
    if (g_chip.device && (memcmp(&d.AdapterLuid, &g_chip.of, sizeof g_chip.of) || ID3D11Device_GetDeviceRemovedReason(g_chip.device) != S_OK)) drop_chip();
    HRESULT e = S_OK;
    if (!g_chip.device) {
        e = a ? D3D11CreateDevice((IDXGIAdapter *)a, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, &want, 1, D3D11_SDK_VERSION, &g_chip.device, NULL, &g_chip.c) : E_FAIL;
        if (FAILED(e)) e = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &want, 1, D3D11_SDK_VERSION, &g_chip.device, NULL, &g_chip.c);
        // The same screen may hang on a computer whose GPU is taken: then the processor draws.
        if (FAILED(e)) e = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, &want, 1, D3D11_SDK_VERSION, &g_chip.device, NULL, &g_chip.c);
        g_chip.of = d.AdapterLuid;
    }
    LET_GO(a);
    if (FAILED(e)) return e;
    s->device = g_chip.device; ID3D11Device_AddRef(s->device);
    s->c = g_chip.c; ID3D11DeviceContext_AddRef(s->c);
    return S_OK;
}

// ---- the layer under the window. dcomp.h is for C++ only; these are its tables, as far as they are needed.
typedef struct Maker Maker;
typedef struct Target Target;
typedef struct Layer Layer;
struct Maker { const struct { void *unknown[3]; HRESULT(STDMETHODCALLTYPE *Commit)(Maker *); void *no[2]; HRESULT(STDMETHODCALLTYPE *CreateTargetForHwnd)(Maker *, HWND, BOOL, Target **); HRESULT(STDMETHODCALLTYPE *CreateVisual)(Maker *, Layer **); } *lpVtbl; };
struct Target { const struct { void *unknown[3]; HRESULT(STDMETHODCALLTYPE *SetRoot)(Target *, Layer *); } *lpVtbl; };
struct Layer { const struct { void *unknown[3], *no[5]; HRESULT(STDMETHODCALLTYPE *SetTransform)(Layer *, const float[6]); void *no2[2]; HRESULT(STDMETHODCALLTYPE *SetBitmapInterpolationMode)(Layer *, int); void *no3[3]; HRESULT(STDMETHODCALLTYPE *SetContent)(Layer *, IUnknown *); } *lpVtbl; };
static const GUID id_maker = {0xC37EA93A, 0xE7AA, 0x450D, {0xB1, 0x6F, 0x97, 0x46, 0xCB, 0x04, 0x07, 0xF3}};
STDAPI DCompositionCreateDevice(IUnknown *dxgi, REFIID iid, void **out);

static SRWLOCK g_layer_lock = SRWLOCK_INIT;
static struct { Maker *maker; Target *target; Layer *layer; UINT w, h; } g_under; // `w`, `h`: of the picture on it, 0 for none

// The window the pictures go under; from its own thread, before the first of them.
void vd_window(void *w) {
    // Only a window that is a layer itself can have one under it.
    if (w && (GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP)) g_window = w;
}
static void fit(void) {
    RECT r;
    if (!g_under.w || !GetClientRect(g_window, &r) || !r.right || !r.bottom) return;
    const float m[6] = {(float)r.right / (float)g_under.w, 0, 0, (float)r.bottom / (float)g_under.h, 0, 0};
    g_under.layer->lpVtbl->SetTransform(g_under.layer, m);
}
// The window has another size: the picture fills it at once, and is drawn anew in that size later.
void vd_fit(void) {
    AcquireSRWLockExclusive(&g_layer_lock);
    if (g_under.w) { fit(); g_under.maker->lpVtbl->Commit(g_under.maker); }
    ReleaseSRWLockExclusive(&g_layer_lock);
}
static bool lay(IDXGISwapChain1 *chain, UINT w, UINT h) {
    AcquireSRWLockExclusive(&g_layer_lock);
    bool ok = g_under.layer != NULL;
    if (!ok && g_window) {
        ok = SUCCEEDED(DCompositionCreateDevice(NULL, &id_maker, (void **)&g_under.maker)) && SUCCEEDED(g_under.maker->lpVtbl->CreateTargetForHwnd(g_under.maker, g_window, FALSE, &g_under.target)) &&
             SUCCEEDED(g_under.maker->lpVtbl->CreateVisual(g_under.maker, &g_under.layer)) && SUCCEEDED(g_under.target->lpVtbl->SetRoot(g_under.target, g_under.layer));
        if (ok) g_under.layer->lpVtbl->SetBitmapInterpolationMode(g_under.layer, 1); // between its pixels, when it is drawn smaller
        else { LET_GO(g_under.layer); LET_GO(g_under.target); LET_GO(g_under.maker); g_window = NULL; }
    }
    if (ok) {
        g_under.w = w; g_under.h = h;
        ok = SUCCEEDED(g_under.layer->lpVtbl->SetContent(g_under.layer, (IUnknown *)chain));
        fit();
        ok = SUCCEEDED(g_under.maker->lpVtbl->Commit(g_under.maker)) && ok;
    }
    ReleaseSRWLockExclusive(&g_layer_lock);
    return ok;
}
// Nobody looks any more: the last picture and the chip are let go.
void vd_rest(void) {
    if (g_under.w) lay(NULL, 0, 0);
    drop_chip();
}
static HRESULT open_chain(Stage *s) {
    IDXGIDevice *d = NULL;
    IDXGIAdapter *a = NULL;
    IDXGIFactory2 *f = NULL;
    HRESULT e = ID3D11Device_QueryInterface(s->device, &IID_IDXGIDevice, (void **)&d);
    if (SUCCEEDED(e)) e = IDXGIDevice_GetAdapter(d, &a);
    if (SUCCEEDED(e)) e = IDXGIAdapter_GetParent(a, &IID_IDXGIFactory2, (void **)&f);
    DXGI_SWAP_CHAIN_DESC1 c = {.Width = s->w, .Height = s->h, .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2, .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .AlphaMode = DXGI_ALPHA_MODE_IGNORE, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
    IDXGISwapChain2 *more = NULL;
    if (SUCCEEDED(e)) e = IDXGIFactory2_CreateSwapChainForComposition(f, (IUnknown *)s->device, &c, NULL, &s->chain);
    if (SUCCEEDED(e)) e = IDXGISwapChain1_QueryInterface(s->chain, &IID_IDXGISwapChain2, (void **)&more);
    if (SUCCEEDED(e)) e = IDXGISwapChain2_SetMaximumFrameLatency(more, 1);
    if (SUCCEEDED(e)) s->waits = (s->next = IDXGISwapChain2_GetFrameLatencyWaitableObject(more)) != NULL;
    LET_GO(more);
    if (SUCCEEDED(e)) e = IDXGISwapChain1_GetBuffer(s->chain, 0, &IID_ID3D11Texture2D, (void **)&s->out);
    LET_GO(f); LET_GO(a); LET_GO(d);
    return e;
}

// ---- pictures as bytes, which go from the visuals' thread to the window's
typedef struct { SRWLOCK lock; uint32_t w, h; uint8_t data[]; } Sheet;
uint64_t vd_sheet_new(uint64_t w, uint64_t h) {
    Sheet *s = w && h && w <= 16384 && h <= 16384 ? calloc(1, sizeof *s + w * h * 4) : NULL;
    if (s) { s->w = (uint32_t)w; s->h = (uint32_t)h; }
    return (uint64_t)(uintptr_t)s;
}
void vd_sheet_free(uint64_t t) { free((void *)(uintptr_t)t); }
// Copies it when it is as large as `out`, and answers 1.
int32_t vd_sheet_read(uint64_t t, uint8_t *out, size_t n) {
    Sheet *s = (Sheet *)(uintptr_t)t;
    if (!s || n != (size_t)s->w * s->h * 4) return 0;
    AcquireSRWLockShared(&s->lock);
    memcpy(out, s->data, n);
    ReleaseSRWLockShared(&s->lock);
    return 1;
}

static uint64_t tell(uint8_t *why, size_t cap, const char *what, HRESULT e) {
    int n = snprintf((char *)why, cap, "%s (0x%08lX)", what, (unsigned long)e);
    return n < 0 ? 0 : (uint64_t)n < cap ? (uint64_t)n : cap;
}

// Direct3D's compiler takes up to some seconds, and a stage of another size needs the same shader again: the last few are
// kept here, and all of them in files that may go at any time.
static bool kept_at(uint64_t name, wchar_t out[400]) {
    wchar_t home[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", home, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    static const wchar_t *const folders[] = {L"\\Bloodify-Win", L"\\Bloodify-Win\\cache", L"\\Bloodify-Win\\cache\\shaders"};
    for (int i = 0; i < 3; i++) { _snwprintf_s(out, 400, _TRUNCATE, L"%ls%ls", home, folders[i]); CreateDirectoryW(out, NULL); }
    return _snwprintf_s(out, 400, _TRUNCATE, L"%ls%ls\\%016llx.dxbc", home, folders[2], (unsigned long long)name) > 0;
}
static void keep(uint64_t name, ID3DBlob *code) {
    wchar_t to[400], half[420];
    if (!kept_at(name, to)) return;
    // Whole or not at all: another Bloodify may read it.
    _snwprintf_s(half, 420, _TRUNCATE, L"%ls.%lu", to, GetCurrentThreadId());
    if (FAILED(D3DWriteBlobToFile(code, half, TRUE)) || !MoveFileExW(half, to, MOVEFILE_REPLACE_EXISTING)) DeleteFileW(half);
}
typedef struct { uint64_t name; ID3DBlob *code; uint64_t used; } Known;
static Known g_known[12];
static uint64_t g_turn;
static SRWLOCK g_known_lock = SRWLOCK_INIT;
static ID3DBlob *compiled(const char *text, size_t n, const char *entry, const char *kind, ID3DBlob **says, HRESULT *e) {
    uint64_t name = 14695981039346656037ull;
    for (size_t i = 0; i < n; i++) name = (name ^ (uint8_t)text[i]) * 1099511628211ull;
    for (const char *p = entry; *p; p++) name = (name ^ (uint8_t)*p) * 1099511628211ull;
    ID3DBlob *code = NULL;
    AcquireSRWLockExclusive(&g_known_lock);
    for (int i = 0; i < 12; i++) if (g_known[i].code && g_known[i].name == name) { g_known[i].used = ++g_turn; code = g_known[i].code; ID3D10Blob_AddRef(code); }
    ReleaseSRWLockExclusive(&g_known_lock);
    *e = S_OK;
    if (code) return code;
    // Strict: `isnan` and what min and max make of no number would be thought away otherwise.
    wchar_t at[400];
    ID3D11ShaderReflection *sound = NULL;
    bool there = kept_at(name, at) && SUCCEEDED(D3DReadFileToBlob(at, &code));
    // A damaged file is as good as none.
    if (there && FAILED(D3DReflect(ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), &IID_ID3D11ShaderReflection, (void **)&sound))) { LET_GO(code); there = false; }
    LET_GO(sound);
    if (!there) *e = D3DCompile(text, n, "visual", NULL, NULL, entry, kind, D3DCOMPILE_IEEE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &code, says);
    if (FAILED(*e)) return NULL;
    if (!there) keep(name, code);
    AcquireSRWLockExclusive(&g_known_lock);
    Known *k = g_known;
    for (int i = 1; i < 12; i++) if (g_known[i].used < k->used) k = &g_known[i];
    LET_GO(k->code);
    *k = (Known){name, code, ++g_turn};
    ID3D10Blob_AddRef(code);
    ReleaseSRWLockExclusive(&g_known_lock);
    return code;
}

void vd_close(uint64_t h) {
    Stage *s = (Stage *)(uintptr_t)h;
    if (!s) return;
    if (s->shown) { LET_GO(g_chip.last); g_chip.last = s->see[s->last]; s->see[s->last] = NULL; }
    for (int i = 0; i < 2; i++) { LET_GO(s->see[i]); LET_GO(s->onto[i]); LET_GO(s->picture[i]); }
    LET_GO(s->onto_out); LET_GO(s->out); LET_GO(s->back);
    LET_GO(s->chain); // the layer holds on to the last one until there is another
    LET_GO(s->hear); LET_GO(s->frame); LET_GO(s->params); LET_GO(s->heard); LET_GO(s->count);
    LET_GO(s->whole); LET_GO(s->from); LET_GO(s->to);
    LET_GO(s->vs); LET_GO(s->show_vs); LET_GO(s->look); LET_GO(s->show); LET_GO(s->smooth); LET_GO(s->cut);
    LET_GO(s->fence); LET_GO(s->c4);
    // What is let go stays in memory until the chip is told.
    if (s->c) { ID3D11DeviceContext_ClearState(s->c); ID3D11DeviceContext_Flush(s->c); }
    LET_GO(s->c); LET_GO(s->device);
    if (s->done) CloseHandle(s->done);
    if (s->next) CloseHandle(s->next);
    free(s);
}

static void draw(Stage *s, ID3D11VertexShader *vs, ID3D11PixelShader *ps, ID3D11RenderTargetView *onto, ID3D11ShaderResourceView *see, ID3D11Buffer **bs, UINT many, D3D11_RECT only);
// Both pictures begin as the last one of the stage before, or black.
static HRESULT begin_with(Stage *s, ID3D11ShaderResourceView *last) {
    const float black[4] = {0};
    HRESULT e = S_OK;
    ID3DBlob *v = last ? compiled(SHOW, sizeof SHOW - 1, "again_vs", "vs_5_0", NULL, &e) : NULL, *p = v ? compiled(SHOW, sizeof SHOW - 1, "again_ps", "ps_5_0", NULL, &e) : NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    if (p) e = ID3D11Device_CreateVertexShader(s->device, ID3D10Blob_GetBufferPointer(v), ID3D10Blob_GetBufferSize(v), NULL, &vs);
    if (p && SUCCEEDED(e)) e = ID3D11Device_CreatePixelShader(s->device, ID3D10Blob_GetBufferPointer(p), ID3D10Blob_GetBufferSize(p), NULL, &ps);
    for (int i = 0; i < 2; i++) {
        if (ps) draw(s, vs, ps, s->onto[i], last, NULL, 0, (D3D11_RECT){0, 0, (LONG)s->w, (LONG)s->h});
        else ID3D11DeviceContext_ClearRenderTargetView(s->c, s->onto[i], black);
    }
    ID3D11RenderTargetView *none = NULL;
    ID3D11DeviceContext_OMSetRenderTargets(s->c, 1, &none, NULL);
    for (int i = 0; i < 2; i++) ID3D11DeviceContext_GenerateMips(s->c, s->see[i]);
    LET_GO(vs); LET_GO(ps); LET_GO(v); LET_GO(p);
    return e;
}

static HRESULT buffer(Stage *s, UINT size, ID3D11Buffer **out) {
    D3D11_BUFFER_DESC d = {.ByteWidth = size, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    return ID3D11Device_CreateBuffer(s->device, &d, NULL, out);
}
static HRESULT set_up(Stage *s) {
    HRESULT e = take_chip(s);
    ID3D11Device5 *d5 = NULL;
    if (SUCCEEDED(e)) e = ID3D11Device_QueryInterface(s->device, &IID_ID3D11Device5, (void **)&d5);
    if (SUCCEEDED(e)) e = ID3D11DeviceContext_QueryInterface(s->c, &IID_ID3D11DeviceContext4, (void **)&s->c4);
    if (SUCCEEDED(e)) e = ID3D11Device5_CreateFence(d5, 0, D3D11_FENCE_FLAG_NONE, &IID_ID3D11Fence, (void **)&s->fence);
    LET_GO(d5);
    s->done = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (SUCCEEDED(e) && !s->done) e = E_OUTOFMEMORY;
    D3D11_TEXTURE2D_DESC t = {.Width = s->w, .Height = s->h, .MipLevels = 0, .ArraySize = 1, .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, .MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS};
    for (int i = 0; i < 2; i++) {
        D3D11_RENDER_TARGET_VIEW_DESC top = {.Format = t.Format, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D};
        if (SUCCEEDED(e)) e = ID3D11Device_CreateTexture2D(s->device, &t, NULL, &s->picture[i]);
        if (SUCCEEDED(e)) e = ID3D11Device_CreateShaderResourceView(s->device, (ID3D11Resource *)s->picture[i], NULL, &s->see[i]);
        if (SUCCEEDED(e)) e = ID3D11Device_CreateRenderTargetView(s->device, (ID3D11Resource *)s->picture[i], &top, &s->onto[i]);
    }
    t.MipLevels = 1; t.Format = DXGI_FORMAT_B8G8R8A8_UNORM; t.BindFlags = D3D11_BIND_RENDER_TARGET; t.MiscFlags = 0;
    if (SUCCEEDED(e) && g_window && FAILED(open_chain(s))) { LET_GO(s->out); LET_GO(s->chain); }
    if (SUCCEEDED(e) && !s->out) e = ID3D11Device_CreateTexture2D(s->device, &t, NULL, &s->out);
    if (SUCCEEDED(e)) e = ID3D11Device_CreateRenderTargetView(s->device, (ID3D11Resource *)s->out, NULL, &s->onto_out);
    t.BindFlags = 0; t.Usage = D3D11_USAGE_STAGING; t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (SUCCEEDED(e) && !s->chain) e = ID3D11Device_CreateTexture2D(s->device, &t, NULL, &s->back);
    if (SUCCEEDED(e)) e = buffer(s, 32, &s->frame);
    if (SUCCEEDED(e)) e = buffer(s, PARAMS, &s->params);
    D3D11_BUFFER_DESC b = {.ByteWidth = HEARD, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
    D3D11_SHADER_RESOURCE_VIEW_DESC floats = {.Format = DXGI_FORMAT_R32_FLOAT, .ViewDimension = D3D11_SRV_DIMENSION_BUFFER, .Buffer = {.NumElements = HEARD / 4}};
    if (SUCCEEDED(e)) e = ID3D11Device_CreateBuffer(s->device, &b, NULL, &s->heard);
    if (SUCCEEDED(e)) e = ID3D11Device_CreateShaderResourceView(s->device, (ID3D11Resource *)s->heard, &floats, &s->hear);
    if (SUCCEEDED(e)) e = buffer(s, 16, &s->count);
    D3D11_SAMPLER_DESC m = {.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR, .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP, .MaxLOD = D3D11_FLOAT32_MAX};
    if (SUCCEEDED(e)) e = ID3D11Device_CreateSamplerState(s->device, &m, &s->smooth);
    D3D11_RASTERIZER_DESC r = {.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .ScissorEnable = TRUE};
    if (SUCCEEDED(e)) e = ID3D11Device_CreateRasterizerState(s->device, &r, &s->cut);
    D3D11_QUERY_DESC q = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT};
    if (SUCCEEDED(e)) e = ID3D11Device_CreateQuery(s->device, &q, &s->whole);
    q.Query = D3D11_QUERY_TIMESTAMP;
    if (SUCCEEDED(e)) e = ID3D11Device_CreateQuery(s->device, &q, &s->from);
    if (SUCCEEDED(e)) e = ID3D11Device_CreateQuery(s->device, &q, &s->to);
    ID3DBlob *v = NULL, *p = NULL;
    if (SUCCEEDED(e)) v = compiled(SHOW, sizeof SHOW - 1, "show_vs", "vs_5_0", NULL, &e);
    if (SUCCEEDED(e)) p = compiled(SHOW, sizeof SHOW - 1, "show_ps", "ps_5_0", NULL, &e);
    if (SUCCEEDED(e)) e = ID3D11Device_CreateVertexShader(s->device, ID3D10Blob_GetBufferPointer(v), ID3D10Blob_GetBufferSize(v), NULL, &s->show_vs);
    if (SUCCEEDED(e)) e = ID3D11Device_CreatePixelShader(s->device, ID3D10Blob_GetBufferPointer(p), ID3D10Blob_GetBufferSize(p), NULL, &s->show);
    LET_GO(v); LET_GO(p);
    if (FAILED(e)) return e;
    e = begin_with(s, s->chain || g_chip.resizes ? g_chip.last : NULL);
    LET_GO(g_chip.last);
    return e;
}

// 0 and why, when it can not be.
uint64_t vd_open(uint64_t w, uint64_t h, uint8_t *why, size_t cap, uint64_t *n) {
    Stage *s = calloc(1, sizeof *s);
    if (!s) return 0;
    s->w = (UINT)w;
    s->h = (UINT)h;
    HRESULT e = set_up(s);
    if (SUCCEEDED(e)) return (uint64_t)(uintptr_t)s;
    *n = tell(why, cap, "Direct3D has no place to draw on", e);
    vd_close((uint64_t)(uintptr_t)s);
    return 0;
}

// A stage of another size in place of `h`, which goes on from its last picture and wears no visual yet. 0 and why, when it can
// not be: then `h` is still there.
uint64_t vd_resize(uint64_t h, uint64_t w, uint64_t high, uint8_t *why, size_t cap, uint64_t *n) {
    Stage *s = (Stage *)(uintptr_t)h;
    LET_GO(g_chip.last);
    g_chip.last = s->see[s->last]; ID3D11ShaderResourceView_AddRef(g_chip.last);
    g_chip.resizes = true;
    uint64_t made = vd_open(w, high, why, cap, n);
    g_chip.resizes = false;
    LET_GO(g_chip.last);
    if (!made) return 0;
    s->shown = false; // its picture was handed on already
    vd_close(h);
    return made;
}

// Takes another visual; the one before stays when this one has a fault. Answers 1, or 0 and why.
int32_t vd_look(uint64_t h, const uint8_t *text, size_t len, uint8_t *why, size_t cap, uint64_t *n) {
    Stage *s = (Stage *)(uintptr_t)h;
    ID3DBlob *says = NULL;
    HRESULT e;
    ID3DBlob *v = compiled((const char *)text, len, "vis_vs", "vs_5_0", &says, &e), *p = NULL;
    if (v) p = compiled((const char *)text, len, "vis_ps", "ps_5_0", &says, &e);
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    if (p) e = ID3D11Device_CreateVertexShader(s->device, ID3D10Blob_GetBufferPointer(v), ID3D10Blob_GetBufferSize(v), NULL, &vs);
    if (p && SUCCEEDED(e)) e = ID3D11Device_CreatePixelShader(s->device, ID3D10Blob_GetBufferPointer(p), ID3D10Blob_GetBufferSize(p), NULL, &ps);
    if (ps) {
        LET_GO(s->vs); LET_GO(s->look);
        s->vs = vs; s->look = ps;
    } else {
        *n = tell(why, cap, says ? (const char *)ID3D10Blob_GetBufferPointer(says) : "Direct3D refuses the shader", e);
        LET_GO(vs);
    }
    LET_GO(v); LET_GO(p); LET_GO(says);
    return ps != NULL;
}

static bool wait_for_it(Stage *s) {
    if (FAILED(ID3D11DeviceContext4_Signal(s->c4, s->fence, ++s->turn))) return false;
    ID3D11DeviceContext_Flush(s->c);
    if (FAILED(ID3D11Fence_SetEventOnCompletion(s->fence, s->turn, s->done))) return false;
    return WaitForSingleObject(s->done, 5000) == WAIT_OBJECT_0 && ID3D11Device_GetDeviceRemovedReason(s->device) == S_OK;
}
static void clock_on(Stage *s) { ID3D11DeviceContext_Begin(s->c, (ID3D11Asynchronous *)s->whole); ID3D11DeviceContext_End(s->c, (ID3D11Asynchronous *)s->from); }
static void clock_off(Stage *s) { ID3D11DeviceContext_End(s->c, (ID3D11Asynchronous *)s->to); ID3D11DeviceContext_End(s->c, (ID3D11Asynchronous *)s->whole); }
static HRESULT answer(Stage *s, ID3D11Query *q, void *out, UINT size) {
    HRESULT e;
    for (int i = 0; (e = ID3D11DeviceContext_GetData(s->c, (ID3D11Asynchronous *)q, out, size, 0)) == S_FALSE && i < 200; i++) Sleep(i > 20);
    return e;
}
// The seconds the GPU took, once it is done. A clock that was changed meanwhile tells nothing: 0.
static double took(Stage *s) {
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT w;
    UINT64 a, b;
    if (answer(s, s->whole, &w, sizeof w) != S_OK || answer(s, s->from, &a, sizeof a) != S_OK || answer(s, s->to, &b, sizeof b) != S_OK) return 0;
    return w.Disjoint || !w.Frequency || b < a ? 0 : (double)(b - a) / (double)w.Frequency;
}
static void draw(Stage *s, ID3D11VertexShader *vs, ID3D11PixelShader *ps, ID3D11RenderTargetView *onto, ID3D11ShaderResourceView *see, ID3D11Buffer **bs, UINT many, D3D11_RECT only) {
    ID3D11DeviceContext *c = s->c;
    D3D11_VIEWPORT port = {0, 0, (float)s->w, (float)s->h, 0, 1};
    ID3D11ShaderResourceView *none = NULL, *views[2] = {see, s->hear};
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &none);
    ID3D11DeviceContext_OMSetRenderTargets(c, 1, &onto, NULL);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 2, views);
    ID3D11DeviceContext_RSSetViewports(c, 1, &port);
    ID3D11DeviceContext_RSSetState(c, s->cut);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(c, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, ps, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(c, 0, 1, &s->smooth);
    if (many) ID3D11DeviceContext_PSSetConstantBuffers(c, 0, many, bs);
    // In strips: some chips can only be interrupted between two triangles, and the screen waits for none of them for long.
    for (LONG k = 0, y = only.top; k < STRIPS; k++) {
        LONG end = only.top + (only.bottom - only.top) * (k + 1) / STRIPS;
        if (end == y) continue;
        D3D11_RECT strip = {only.left, y, only.right, end};
        ID3D11DeviceContext_RSSetScissorRects(c, 1, &strip);
        ID3D11DeviceContext_Draw(c, 3, 0);
        y = end;
    }
}

// What the next picture is drawn from.
void vd_begin(uint64_t h, const uint8_t *frame, size_t fn, const uint8_t *params, size_t pn, const float *heard, size_t hn) {
    Stage *s = (Stage *)(uintptr_t)h;
    uint8_t all[PARAMS] = {0};
    if (fn < 32 || pn > PARAMS || hn * 4 != HEARD) return;
    // A screen that is dark takes few pictures: then few are drawn. Here, as the chip's own waiting would count as its work.
    if (s->waits) WaitForSingleObject(s->next, 1000);
    s->waits = false;
    memcpy(all, params, pn);
    ID3D11DeviceContext_UpdateSubresource(s->c, (ID3D11Resource *)s->frame, 0, NULL, frame, 0, 0);
    ID3D11DeviceContext_UpdateSubresource(s->c, (ID3D11Resource *)s->params, 0, NULL, all, 0, 0);
    ID3D11DeviceContext_UpdateSubresource(s->c, (ID3D11Resource *)s->heard, 0, NULL, heard, 0, 0);
}
// Draws a piece of picture `count` and waits. Answers the seconds the GPU took, below 0 when it is gone.
double vd_piece(uint64_t h, uint64_t count, uint64_t x, uint64_t y, uint64_t w, uint64_t high) {
    Stage *s = (Stage *)(uintptr_t)h;
    if (!s->look) return -1;
    ID3D11Buffer *bs[2] = {s->frame, s->params};
    clock_on(s);
    draw(s, s->vs, s->look, s->onto[count % 2], s->see[(count + 1) % 2], bs, 2, (D3D11_RECT){(LONG)x, (LONG)y, (LONG)(x + w), (LONG)(y + high)});
    clock_off(s);
    return wait_for_it(s) ? took(s) : -1;
}
// Whether its pictures go right under the window.
int32_t vd_is_under(uint64_t h) { return ((Stage *)(uintptr_t)h)->chain != NULL; }
// Shows picture `count` as the screen would: under the window, or it writes it to `sheet` if there is one.
double vd_show(uint64_t h, uint64_t count, int32_t blurs, uint64_t sheet) {
    Stage *s = (Stage *)(uintptr_t)h;
    UINT n[4] = {(UINT)(count % 4096)};
    ID3D11DeviceContext_UpdateSubresource(s->c, (ID3D11Resource *)s->count, 0, NULL, n, 0, 0);
    clock_on(s);
    if (blurs) {
        ID3D11RenderTargetView *none = NULL;
        ID3D11DeviceContext_OMSetRenderTargets(s->c, 1, &none, NULL);
        ID3D11DeviceContext_GenerateMips(s->c, s->see[count % 2]);
    }
    draw(s, s->show_vs, s->show, s->onto_out, s->see[count % 2], &s->count, 1, (D3D11_RECT){0, 0, (LONG)s->w, (LONG)s->h});
    if (!s->chain) ID3D11DeviceContext_CopyResource(s->c, (ID3D11Resource *)s->back, (ID3D11Resource *)s->out);
    clock_off(s);
    if (!wait_for_it(s)) return -1;
    double t = took(s);
    s->last = (int)(count % 2);
    if (s->chain) {
        if (FAILED(IDXGISwapChain1_Present(s->chain, 1, 0)) || !s->shown && !lay(s->chain, s->w, s->h)) return -1;
        s->shown = true;
        s->waits = s->next != NULL;
        return t;
    }
    Sheet *to = (Sheet *)(uintptr_t)sheet;
    if (to && to->w == s->w && to->h == s->h) {
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ID3D11DeviceContext_Map(s->c, (ID3D11Resource *)s->back, 0, D3D11_MAP_READ, 0, &m))) return -1;
        AcquireSRWLockExclusive(&to->lock);
        for (UINT y = 0; y < s->h; y++) memcpy(to->data + (size_t)y * s->w * 4, (uint8_t *)m.pData + (size_t)y * m.RowPitch, (size_t)s->w * 4);
        ReleaseSRWLockExclusive(&to->lock);
        ID3D11DeviceContext_Unmap(s->c, (ID3D11Resource *)s->back, 0);
    }
    return t;
}
// The picture that `vd_show` made last: rows from the top, blue, green, red, 255.
void vd_pixels(uint64_t h, uint8_t *out, size_t n) {
    Stage *s = (Stage *)(uintptr_t)h;
    D3D11_MAPPED_SUBRESOURCE m;
    if (!s->back || n != (size_t)s->w * s->h * 4 || FAILED(ID3D11DeviceContext_Map(s->c, (ID3D11Resource *)s->back, 0, D3D11_MAP_READ, 0, &m))) return;
    for (UINT y = 0; y < s->h; y++) memcpy(out + (size_t)y * s->w * 4, (uint8_t *)m.pData + (size_t)y * m.RowPitch, (size_t)s->w * 4);
    ID3D11DeviceContext_Unmap(s->c, (ID3D11Resource *)s->back, 0);
}
