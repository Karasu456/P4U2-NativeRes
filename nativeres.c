#define _CRT_SECURE_NO_WARNINGS
// P4U2 NativeRes: d3d9.dll proxy that makes the game render at the resolution
// chosen in its settings instead of stretching a 1920x1080 image, and draws the
// character sprites with even pixels.
//
// Rule of thumb in this file: never remember what the game has bound. State
// blocks and Reset change it without telling us, so ask the device instead.
//
// Everything here is local: no network code, and files are only read from and
// written to local drives. Memory is never made writable and executable at once.
#define CINTERFACE
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "menu.h"

#define NATIVERES_VERSION "v1.0"

// ---------------------------------------------------------------- config/log

#define MAX_SIZE 16384             // largest texture any D3D9 hardware supports

// Everything we know about one device. The sizes are fixed when it is created,
// because that is when the game sizes its scene buffers; it keeps those when it
// later resets to another size.
#define NKINDS   6                 // entries in g_kinds
#define MAX_SEEN 512
typedef struct { IDirect3DPixelShader9 *ps; int kind; } Seen;
typedef struct { int n; Seen e[MAX_SEEN]; } SeenList;
typedef struct {
    IDirect3DDevice9Ex *dev;
    HWND  win;
    int   scaled;                  // 1 = we enlarge what the game renders into
    UINT  natW, natH;              // the game's own back buffer size
    UINT  tgtW, tgtH;              // what we render at
    float sx, sy;
    IDirect3DPixelShader9 *rep[NKINDS];
    int   repTried[NKINDS], nrep;
    // The game's pixel shaders seen so far and which sprite shader each one is
    // (0 = none). We hold a reference to each, so an address in this list can't
    // be reused for another shader.
    SeenList seen;
} Dev;

// Everything the mod relies on: settings, the addresses of d3d9's own functions
// and what we know about each device. This block has pages of its own that are
// read-only except while safe_write changes them, so nothing else in the game
// can change it by accident or by an ordinary write.
#define MAX_DEVS 4
#define MAX_TABS 8
typedef struct { void **vt; IDirect3DDevice9Ex *dev; IDirect3DDevice9ExVtbl orig; int recording; } DevTab;
typedef struct {
    Settings set;
    FILE   *log;
    wchar_t ini[MAX_PATH];         // empty = no settings file
    HMODULE real;                  // the system's d3d9.dll; never unloaded
    int     d3dHooked;
    IDirect3D9ExVtbl d3d;          // original IDirect3D9Ex methods
    HRESULT (WINAPI *scPresent)(IDirect3DSwapChain9Ex*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
    IDirect3DDevice9ExVtbl first;  // original device methods, for a table we don't know
    DevTab  tabs[MAX_TABS];        // original device methods per vtable; vt = NULL when free
    Dev     devs[MAX_DEVS];        // dev = NULL when free
} Safe;
#pragma section(".nrsafe", read, write)
__declspec(allocate(".nrsafe")) __declspec(align(4096)) static union { Safe s; BYTE pages[(sizeof(Safe) + 4095) & ~4095]; } g_safeMem = {0};
#define g_safe (*(const Safe*)&g_safeMem)
static SRWLOCK g_safeLock = SRWLOCK_INIT;

static void safe_write(const void *field, const void *v, size_t n)
{
    DWORD old;
    AcquireSRWLockExclusive(&g_safeLock);
    if (VirtualProtect(&g_safeMem, sizeof g_safeMem, PAGE_READWRITE, &old)) {
        memcpy((void*)field, v, n);
        VirtualProtect(&g_safeMem, sizeof g_safeMem, PAGE_READONLY, &old);
    }
    ReleaseSRWLockExclusive(&g_safeLock);
}

static void rlog(const char *fmt, ...)
{
    if (!g_safe.log) return;
    va_list ap; va_start(ap, fmt); vfprintf(g_safe.log, fmt, ap); va_end(ap);
    fflush(g_safe.log);
}

static int read_setting(const wchar_t *ini, const wchar_t *key, int def, int lo, int hi)
{
    int v = (int)GetPrivateProfileIntW(L"NativeRes", key, def, ini);
    if (v >= lo && v <= hi) return v;
    rlog("Setting %ls=%d is out of range (%d to %d), using %d\n", key, v, lo, hi, def);
    return def;
}

// Network shares and mapped network drives are left alone.
static int is_local(const wchar_t *path)
{
    wchar_t root[4] = { path[0], L':', L'\\', 0 };
    return path[0] && path[1] == L':' && GetDriveTypeW(root) != DRIVE_REMOTE;
}

// The menu's settings go through the same limits as the ini's.
static const struct { const wchar_t *key; size_t off; int def, lo, hi; } g_keys[] = {
    { L"Enabled",      offsetof(Settings, enabled),      1, 0, 1 },
    { L"RenderWidth",  offsetof(Settings, resW),         0, 0, MAX_SIZE },
    { L"RenderHeight", offsetof(Settings, resH),         0, 0, MAX_SIZE },
    { L"SpriteFilter", offsetof(Settings, spriteFilter), 4, 0, 4 },
    { L"PixelScale",   offsetof(Settings, pixelScale),   0, 0, 16 },
    { L"MenuKey",      offsetof(Settings, menuKey),      VK_F9, 0, 254 },
};
#define NKEYS (sizeof g_keys / sizeof *g_keys)
#define FIELD(set, i) (*(int*)((BYTE*)&(set) + g_keys[i].off))

static void load_config(const wchar_t *dir)
{
    Settings c; wchar_t ini[MAX_PATH] = L"";
    if (dir) swprintf(ini, MAX_PATH, L"%s\\P4U2_nativeres.ini", dir);
    for (int i = 0; i < (int)NKEYS; i++)
        FIELD(c, i) = dir ? read_setting(ini, g_keys[i].key, g_keys[i].def, g_keys[i].lo, g_keys[i].hi) : g_keys[i].def;
    safe_write(&g_safe.set, &c, sizeof c);
    safe_write(g_safe.ini, ini, sizeof ini);
}

static int save_config(void)
{
    Settings c = g_safe.set; wchar_t v[16]; int ok = g_safe.ini[0] != 0;
    for (int i = 0; i < (int)NKEYS && ok; i++) {
        swprintf(v, 16, L"%d", FIELD(c, i));
        ok = WritePrivateProfileStringW(L"NativeRes", g_keys[i].key, v, g_safe.ini);
    }
    rlog(ok ? "Settings saved\n" : "Couldn't save the settings: error %lu\n", GetLastError());
    return ok;
}

// ---------------------------------------------------------------- state

// The game's device can end up on a different vtable than the one we first
// patched, so its original methods are looked up per call.
static SRWLOCK g_tabLock = SRWLOCK_INIT;
static const DevTab *tab_for(void *vt)
{
    for (int i = 0; i < MAX_TABS; i++) if (g_safe.tabs[i].vt == vt) return &g_safe.tabs[i];
    return NULL;
}
static const IDirect3DDevice9ExVtbl *orig_for(IDirect3DDevice9Ex *dev)
{
    const DevTab *t = tab_for((void*)dev->lpVtbl);
    for (int i = 0; i < MAX_TABS && !t; i++) if (g_safe.tabs[i].dev == dev) t = &g_safe.tabs[i];
    return t ? &t->orig : &g_safe.first;
}
#define O(dev) orig_for(dev)
static void set_recording(const DevTab *t, int on) { safe_write(&t->recording, &on, sizeof on); }
static void heal_device(IDirect3DDevice9Ex *dev, const char *via);

// Replace one entry in a table of function pointers. Those tables are plain
// data, so write access is all this ever asks for, and only if some other tool
// hasn't left the table writable already. Executable memory is refused.
static int patch_slot(void **p, void *fn)
{
    MEMORY_BASIC_INFORMATION m; DWORD old = 0, now;
    if (!VirtualQuery(p, &m, sizeof m)) return 0;
    int writable = m.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY) && !(m.Protect & PAGE_GUARD);
    if (!writable && (m.Protect != PAGE_READONLY || !VirtualProtect(p, sizeof *p, PAGE_READWRITE, &old))) {
        rlog("Not patching a table with protection %lx\n", m.Protect);
        return 0;
    }
    InterlockedExchangePointer(p, fn);
    if (!writable) VirtualProtect(p, sizeof *p, old, &now);
    return 1;
}

// The game's palette shaders, identified by an FNV-1a hash of their bytecode
// (see sprite.hlsl for what each one does).
// Replacement bytecode is compiled at build time (gen_shaders.py); compiling
// at runtime stalled the game for over a second on the first character draw.
#include "sprite_shaders.h"

static const struct { unsigned long long hash; const char *def; const char *profile; const void *code; } g_kinds[] = {
    { 0 },
    { 0xfd319843b0062df3ull, "KIND_A", "ps_2_a", g_psA },
    { 0x3fa7c576e42215acull, "KIND_B", "ps_3_0", g_psB },
    { 0x9981f3916f0e7370ull, "KIND_C", "ps_3_0", g_psC },
    { 0xbef832f666c22d24ull, "KIND_D", "ps_2_a", g_psD },
    { 0x9273281ca978456bull, "KIND_E", "ps_2_a", g_psE },
};
C_ASSERT(sizeof g_kinds / sizeof *g_kinds == NKINDS);

static const Dev g_noDev = { NULL, NULL, 0, 0, 0, 0, 0, 1, 1 };
static SRWLOCK g_devLock = SRWLOCK_INIT;
static volatile DWORD g_devOwner;        // the thread that is changing g_safe.devs
static void lock_devs(void)   { AcquireSRWLockExclusive(&g_devLock); g_devOwner = GetCurrentThreadId(); }
static void unlock_devs(void) { g_devOwner = 0; ReleaseSRWLockExclusive(&g_devLock); }

static const Dev *state_of(IDirect3DDevice9Ex *dev)
{
    for (int i = 0; i < MAX_DEVS; i++) if (g_safe.devs[i].dev == dev) return &g_safe.devs[i];
    return &g_noDev;
}

// Releasing any shader makes d3d9 release the device as well, which lands in
// hk_Release. While we hold the lock that must not come back in here: see let_go.
static ULONG refs(IDirect3DPixelShader9 *ps)
{
    IDirect3DPixelShader9_AddRef(ps);
    return IDirect3DPixelShader9_Release(ps);
}

// Forget everything about a device that is gone. Compares addresses only.
static void forget_device(IDirect3DDevice9Ex *dev)
{
    static const DevTab noTab = {0}; static const Dev noDev = {0};
    lock_devs();
    for (int i = 0; i < MAX_DEVS; i++) if (g_safe.devs[i].dev == dev) safe_write(&g_safe.devs[i], &noDev, sizeof noDev);
    unlock_devs();
    AcquireSRWLockExclusive(&g_tabLock);
    for (int i = 0; i < MAX_TABS; i++) if (g_safe.tabs[i].dev == dev) safe_write(&g_safe.tabs[i], &noTab, sizeof noTab);
    ReleaseSRWLockExclusive(&g_tabLock);
}

// The shaders we hold keep their device alive. Once it has count references and
// they are all ours, the game is done with it: let go, which frees the device.
static int let_go(IDirect3DDevice9Ex *dev, ULONG count)
{
    static const Dev none = {0};
    IDirect3DPixelShader9 *mine[NKINDS + MAX_SEEN]; int n = 0;
    if (g_devOwner == GetCurrentThreadId()) return 0;       // called from refs()
    lock_devs();
    const Dev *D = state_of(dev);
    int held = D->nrep + D->seen.n + menu_holds(dev), ours = D != &g_noDev && held > 0 && count == (ULONG)held;
    for (int i = 0; ours && i < D->seen.n; i++) ours = refs(D->seen.e[i].ps) == 1;
    if (ours) {
        for (int k = 0; k < NKINDS; k++) if (D->rep[k]) mine[n++] = D->rep[k];
        for (int i = 0; i < D->seen.n; i++) mine[n++] = D->seen.e[i].ps;
        safe_write(D, &none, sizeof none);
    }
    unlock_devs();
    if (!ours) return 0;
    // Releasing the last one ends in hk_Release, which forgets the rest.
    if (menu_holds(dev)) menu_close();
    while (n--) IDirect3DPixelShader9_Release(mine[n]);
    rlog("Device released\n");
    return 1;
}

static ULONG WINAPI hk_Release(IDirect3DDevice9Ex *dev)
{
    ULONG n = O(dev)->Release(dev);
    if (!n) forget_device(dev);                 // dev is freed from here on
    else if (let_go(dev, n)) n = 0;
    return n;
}

static const Dev *free_state(void)
{
    for (int i = 0; i < MAX_DEVS; i++) if (!g_safe.devs[i].dev) return &g_safe.devs[i];
    return NULL;
}

// ---------------------------------------------------------------- render resolution
//
// The game always renders at 1920x1080 (scene buffers 1920x1152) and lets the
// window stretch that to the screen, whatever resolution is chosen. Its 2D is
// laid out in a 1280x768 virtual space and 3D uses matrices, so enlarging the
// back buffer, the buffers sized from it, and the viewports/rects that point
// into them makes it render natively at the chosen size.

// Private data on surfaces: SCALED marks the ones we enlarged. TWIN, on one of
// the game's own surfaces, holds its enlarged stand-in; d3d9 releases that
// together with the surface. NOTWIN marks one whose stand-in couldn't be made.
static const GUID GUID_SCALED = { 0x3f0c7a51, 0x8d1e, 0x4c5b, { 0x9e, 0x21, 0x50, 0x34, 0x55, 0x32, 0x4e, 0x01 } };
static const GUID GUID_TWIN   = { 0x3f0c7a51, 0x8d1e, 0x4c5b, { 0x9e, 0x21, 0x50, 0x34, 0x55, 0x32, 0x4e, 0x02 } };
static const GUID GUID_NOTWIN = { 0x3f0c7a51, 0x8d1e, 0x4c5b, { 0x9e, 0x21, 0x50, 0x34, 0x55, 0x32, 0x4e, 0x03 } };

static int tagged(IDirect3DSurface9 *s, const GUID *id)
{
    DWORD v, n = sizeof v;
    return SUCCEEDED(IDirect3DSurface9_GetPrivateData(s, id, &v, &n));
}
static void tag(IDirect3DSurface9 *s, const GUID *id)
{
    DWORD one = 1;
    IDirect3DSurface9_SetPrivateData(s, id, &one, sizeof one, 0);
}

// The size to render at: the ini override, else the resolution picked in the
// game's own settings, else the monitor the window is on.
static void target_size(HWND h, UINT *w, UINT *ht)
{
    *w = g_safe.set.resW; *ht = g_safe.set.resH;
    if (*w && *ht) return;
    wchar_t cfg[MAX_PATH]; DWORD n = GetEnvironmentVariableW(L"APPDATA", cfg, MAX_PATH);
    if (n && n < MAX_PATH - 40 && is_local(cfg)) {
        wcscat_s(cfg, MAX_PATH, L"\\P4U2\\Save\\p4u2configs.ini");
        *w = GetPrivateProfileIntW(L"GraphicsOption", L"iDisplayResolutionWidth", 0, cfg);
        *ht = GetPrivateProfileIntW(L"GraphicsOption", L"iDisplayResolutionHeight", 0, cfg);
        if (*w && *ht && *w <= MAX_SIZE && *ht <= MAX_SIZE) return;
    }
    MONITORINFO mi = { sizeof mi };
    *w = *ht = 0;
    if (GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY), &mi)) {
        *w = mi.rcMonitor.right - mi.rcMonitor.left; *ht = mi.rcMonitor.bottom - mi.rcMonitor.top;
    }
}

// Decide the sizes for a device that is about to be created.
static void plan_resolution(HWND fallback, const D3DPRESENT_PARAMETERS *pp, Dev *D)
{
    memset(D, 0, sizeof *D); D->sx = D->sy = 1;
    if (!g_safe.set.enabled || !pp) return;
    HWND h = pp->hDeviceWindow ? pp->hDeviceWindow : fallback;
    D->win = h;
    D->natW = pp->BackBufferWidth; D->natH = pp->BackBufferHeight;
    if (!D->natW || !D->natH) {                 // 0 = "use the window's client size"
        RECT rc; if (h && GetClientRect(h, &rc)) { D->natW = rc.right; D->natH = rc.bottom; }
    }
    UINT tw, th; target_size(h, &tw, &th);
    const char *mode = pp->Windowed ? "windowed" : "exclusive fullscreen";
    if (!D->natW || !D->natH || tw < D->natW || th < D->natH || (tw == D->natW && th == D->natH)) {
        rlog("Render resolution: keeping %ux%u (target %ux%u, %s)\n", D->natW, D->natH, tw, th, mode);
        return;
    }
    D->tgtW = tw; D->tgtH = th; D->scaled = 1;
    D->sx = (float)tw / D->natW; D->sy = (float)th / D->natH;
    rlog("Render resolution: game %ux%u -> %ux%u (x%.3f, x%.3f, %s)\n", D->natW, D->natH, tw, th, D->sx, D->sy, mode);
}

static void set_size(D3DPRESENT_PARAMETERS *pp, D3DDISPLAYMODEEX *fm, UINT w, UINT h)
{
    pp->BackBufferWidth = w; pp->BackBufferHeight = h;
    if (fm && !pp->Windowed) { fm->Width = w; fm->Height = h; }
}

static UINT scale(LONG v, float f) { return (UINT)(LONG)(v * f + (v < 0 ? -0.5f : 0.5f)); }

static RECT scale_rect(const RECT *r, float sx, float sy)
{
    RECT o = { (LONG)scale(r->left, sx), (LONG)scale(r->top, sy), (LONG)scale(r->right, sx), (LONG)scale(r->bottom, sy) };
    return o;
}

static int is_back_buffer(IDirect3DDevice9Ex *dev, IDirect3DSurface9 *s)
{
    IDirect3DSurface9 *bb;
    if (FAILED(O(dev)->GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return 0;
    IDirect3DSurface9_Release(bb);
    return bb == s;
}

// How much bigger a surface is than the game thinks. Returns 0 if it isn't.
// The game keeps using its original coordinates on the back buffer whatever
// size it later resets to, so that one goes by its real size.
static int surface_scale(IDirect3DDevice9Ex *dev, const Dev *D, IDirect3DSurface9 *s, float *sx, float *sy)
{
    if (!D->scaled || !s) return 0;
    *sx = D->sx; *sy = D->sy;
    if (tagged(s, &GUID_SCALED)) return 1;
    if (!is_back_buffer(dev, s)) return 0;
    D3DSURFACE_DESC d;
    if (FAILED(IDirect3DSurface9_GetDesc(s, &d))) return 0;
    *sx = (float)d.Width / D->natW; *sy = (float)d.Height / D->natH;
    return d.Width != D->natW || d.Height != D->natH;
}

// The same for whatever render target 0 is right now.
static int target_scale(IDirect3DDevice9Ex *dev, const Dev *D, float *sx, float *sy, D3DSURFACE_DESC *desc)
{
    IDirect3DSurface9 *s;
    if (!D->scaled || FAILED(O(dev)->GetRenderTarget(dev, 0, &s))) return 0;
    int r = surface_scale(dev, D, s, sx, sy);
    if (r && desc && FAILED(IDirect3DSurface9_GetDesc(s, desc))) r = 0;
    IDirect3DSurface9_Release(s);
    return r;
}

// Some of the game's surfaces are created while d3d9 has briefly put its own
// function table back, so we never see them being created. When the game uses
// one - a standalone render target or depth buffer as wide as its native back
// buffer - swap in an enlarged twin of it instead.
static IDirect3DSurface9 *twin(IDirect3DDevice9Ex *dev, const Dev *D, IDirect3DSurface9 *s)
{
    IDirect3DSurface9 *big = NULL; DWORD n = sizeof big; D3DSURFACE_DESC d; void *owner;
    if (!s || !D->scaled || tagged(s, &GUID_SCALED)) return s;
    if (SUCCEEDED(IDirect3DSurface9_GetPrivateData(s, &GUID_TWIN, &big, &n)) && big) {
        IDirect3DSurface9_Release(big);         // s still holds it
        return big;
    }
    if (FAILED(IDirect3DSurface9_GetDesc(s, &d)) || d.Width != D->natW || tagged(s, &GUID_NOTWIN)) return s;
    // Only standalone surfaces belong to the device; the others are texture
    // levels (enlarged when created) and back buffers.
    if (FAILED(IDirect3DSurface9_GetContainer(s, &IID_IDirect3DDevice9, &owner))) return s;
    IUnknown_Release((IUnknown*)owner);

    HRESULT hr = E_FAIL; big = NULL;
    UINT w = scale(d.Width, D->sx), h = scale(d.Height, D->sy);
    if (d.Usage & D3DUSAGE_RENDERTARGET)
        hr = O(dev)->CreateRenderTarget(dev, w, h, d.Format, d.MultiSampleType, d.MultiSampleQuality, FALSE, &big, NULL);
    else if (d.Usage & D3DUSAGE_DEPTHSTENCIL)
        hr = O(dev)->CreateDepthStencilSurface(dev, w, h, d.Format, d.MultiSampleType, d.MultiSampleQuality, FALSE, &big, NULL);
    rlog("Twin for %ux%u surface (usage %lx fmt%u ms%d): %ux%u hr=%08lx\n", d.Width, d.Height, d.Usage, d.Format, d.MultiSampleType, w, h, hr);
    if (SUCCEEDED(hr) && big) {
        tag(big, &GUID_SCALED);
        hr = IDirect3DSurface9_SetPrivateData(s, &GUID_TWIN, big, sizeof(IUnknown*), D3DSPD_IUNKNOWN);
        IDirect3DSurface9_Release(big);         // from here on s holds it
        if (SUCCEEDED(hr)) return big;
    }
    tag(s, &GUID_NOTWIN);
    return s;
}

// ---------------------------------------------------------------- palette sprite shaders

static int tex_size(IDirect3DBaseTexture9 *t, UINT *w, UINT *h)
{
    D3DSURFACE_DESC d;
    if (!t || IDirect3DBaseTexture9_GetType(t) != D3DRTYPE_TEXTURE) return 0;
    if (FAILED(IDirect3DTexture9_GetLevelDesc((IDirect3DTexture9*)t, 0, &d))) return 0;
    *w = d.Width; *h = d.Height; return 1;
}

static int bound_size(IDirect3DDevice9Ex *dev, DWORD stage, UINT *w, UINT *h)
{
    IDirect3DBaseTexture9 *t = NULL;
    if (FAILED(O(dev)->GetTexture(dev, stage, &t)) || !t) return 0;
    int ok = tex_size(t, w, h);
    IDirect3DBaseTexture9_Release(t);
    return ok;
}

static unsigned long long fnv1a(const BYTE *p, UINT n)
{
    unsigned long long h = 0xcbf29ce484222325ull;
    while (n--) h = (h ^ *p++) * 0x100000001b3ull;
    return h;
}

// Which of the game's sprite shaders this is, 0 if none.
static int classify(const Dev *D, IDirect3DPixelShader9 *ps)
{
    SeenList keep; keep.n = 0;
    IDirect3DPixelShader9 *drop[MAX_SEEN]; int kind = 0, ndrop = 0; UINT size = 0; BYTE *code;
    AcquireSRWLockShared(&g_devLock);
    for (int i = 0; i < D->seen.n; i++) if (D->seen.e[i].ps == ps) {
        kind = D->seen.e[i].kind;
        ReleaseSRWLockShared(&g_devLock);
        return kind;
    }
    ReleaseSRWLockShared(&g_devLock);

    if (FAILED(IDirect3DPixelShader9_GetFunction(ps, NULL, &size)) || !size || !(code = malloc(size))) return 0;
    if (SUCCEEDED(IDirect3DPixelShader9_GetFunction(ps, code, &size))) {
        unsigned long long h = fnv1a(code, size);
        for (int k = 1; k < NKINDS; k++) if (g_kinds[k].hash == h) kind = k;
        if (kind) rlog("Palette shader recognised as %s\n", g_kinds[kind].def);
        // While adding it, drop the ones the game has released since.
        lock_devs();
        for (int i = 0; i < D->seen.n; i++)
            if (D->seen.n == MAX_SEEN || refs(D->seen.e[i].ps) == 1) drop[ndrop++] = D->seen.e[i].ps;
            else keep.e[keep.n++] = D->seen.e[i];
        IDirect3DPixelShader9_AddRef(ps);
        keep.e[keep.n].ps = ps; keep.e[keep.n++].kind = kind;
        safe_write(&D->seen, &keep, offsetof(SeenList, e) + keep.n * sizeof *keep.e);
        unlock_devs();
        while (ndrop--) IDirect3DPixelShader9_Release(drop[ndrop]);     // can call hk_Release: not under the lock
    }
    free(code);
    return kind;
}

static IDirect3DPixelShader9 *replacement(IDirect3DDevice9Ex *dev, const Dev *D, int kind)
{
    if (D->rep[kind] || D->repTried[kind]) return D->rep[kind];
    const int one = 1, n = D->nrep + 1; IDirect3DPixelShader9 *rep = NULL;
    safe_write(&D->repTried[kind], &one, sizeof one);
    HRESULT hr = O(dev)->CreatePixelShader(dev, (const DWORD*)g_kinds[kind].code, &rep);
    if (SUCCEEDED(hr)) { safe_write(&D->rep[kind], &rep, sizeof rep); safe_write(&D->nrep, &n, sizeof n); }
    rlog("Replacement %s (%s): hr=%08lx\n", g_kinds[kind].def, g_kinds[kind].profile, hr);
    return D->rep[kind];
}

// Screen pixels per native-720p pixel for pixel-perfect mode.
static int pixel_scale(const Dev *D)
{
    if (g_safe.set.pixelScale > 0) return g_safe.set.pixelScale;
    int s = (int)((D->scaled ? D->tgtH : D->natH) / 720.0f + 0.001f);
    return s < 1 ? 1 : s;
}

// Pixel-perfect applies only to draws into the main scene buffers, whose
// pixels line up with the screen.
static int drawing_scene(IDirect3DDevice9Ex *dev, const Dev *D)
{
    float sx, sy; IDirect3DSurface9 *s; D3DSURFACE_DESC d;
    if (D->scaled) return target_scale(dev, D, &sx, &sy, NULL);
    if (FAILED(O(dev)->GetRenderTarget(dev, 0, &s))) return 0;
    int r = SUCCEEDED(IDirect3DSurface9_GetDesc(s, &d)) && d.Width == D->natW;
    IDirect3DSurface9_Release(s);
    return r;
}

// What to put back after a draw whose shader we swapped.
typedef struct { IDirect3DPixelShader9 *ps; UINT reg; float old[2][4]; } Swap;

// Filtering palette indices garbles colours, so the game's palette shaders are
// swapped, for this draw, for versions that filter after the palette lookup.
// Everything else is left alone.
static void pre_draw(IDirect3DDevice9Ex *dev, Swap *sw)
{
    IDirect3DPixelShader9 *ps = NULL, *rep; UINT w, h, pw, ph; int kind;
    sw->ps = NULL;
    const Dev *D = state_of(dev);
    if (!g_safe.set.spriteFilter || D == &g_noDev || FAILED(O(dev)->GetPixelShader(dev, &ps)) || !ps) return;
    if ((kind = classify(D, ps)) && bound_size(dev, 1, &pw, &ph) && pw == 256 && ph == 1 &&
        bound_size(dev, 0, &w, &h) && (rep = replacement(dev, D, kind))) {
        // params: x = sharp texel edges, y = xBR edge reconstruction, z = pixel-perfect
        // block size. y and z are ps_3_0 only; the ps_2 shaders fall back to sharp.
        float pp = g_safe.set.spriteFilter == 4 && drawing_scene(dev, D) ? (float)pixel_scale(D) : 0;
        float size[4] = { (float)w, (float)h, 1.0f / w, 1.0f / h };
        float par[4] = { g_safe.set.spriteFilter == 2 ? 0.0f : 1.0f, g_safe.set.spriteFilter == 3 ? 1.0f : 0.0f, pp, 0 }, c[2][4];
        int ps3 = !strcmp(g_kinds[kind].profile, "ps_3_0");
        memcpy(c[ps3 ? 0 : 1], size, sizeof size); memcpy(c[ps3 ? 1 : 0], par, sizeof par);
        sw->reg = ps3 ? 220 : 30;
        if (SUCCEEDED(O(dev)->GetPixelShaderConstantF(dev, sw->reg, sw->old[0], 2))) {
            O(dev)->SetPixelShader(dev, rep);
            O(dev)->SetPixelShaderConstantF(dev, sw->reg, c[0], 2);
            sw->ps = ps;                        // keep our reference until post_draw
            return;
        }
    }
    IDirect3DPixelShader9_Release(ps);
}

static void post_draw(IDirect3DDevice9Ex *dev, Swap *sw)
{
    if (!sw->ps) return;
    O(dev)->SetPixelShader(dev, sw->ps);
    O(dev)->SetPixelShaderConstantF(dev, sw->reg, sw->old[0], 2);
    IDirect3DPixelShader9_Release(sw->ps);
}

// ---------------------------------------------------------------- device hooks

#define DEV IDirect3DDevice9Ex *dev

// Buffers the game sizes from its back buffer are the ones as wide as it. If
// there's no room for an enlarged one, the game gets the size it asked for.
static int scale_size(const Dev *D, UINT *w, UINT *h)
{
    if (!D->scaled || *w != D->natW) return 0;
    *w = scale(*w, D->sx); *h = scale(*h, D->sy);
    return 1;
}

static HRESULT WINAPI hk_CreateTexture(DEV, UINT w, UINT h, UINT lv, DWORD use, D3DFORMAT f, D3DPOOL pool, IDirect3DTexture9 **out, HANDLE *sh)
{
    UINT ow = w, oh = h;
    int scaled = (use & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) && scale_size(state_of(dev), &w, &h);
    heal_device(dev, "createtexture");
    HRESULT hr = O(dev)->CreateTexture(dev, w, h, lv, use, f, pool, out, sh);
    if (!scaled) return hr;
    rlog("CreateTexture %ux%u -> %ux%u fmt%u hr=%08lx\n", ow, oh, w, h, f, hr);
    if (FAILED(hr)) return O(dev)->CreateTexture(dev, ow, oh, lv, use, f, pool, out, sh);
    for (DWORD i = 0, n = IDirect3DTexture9_GetLevelCount(*out); i < n; i++) {
        IDirect3DSurface9 *s;
        if (SUCCEEDED(IDirect3DTexture9_GetSurfaceLevel(*out, i, &s))) { tag(s, &GUID_SCALED); IDirect3DSurface9_Release(s); }
    }
    return hr;
}

static HRESULT WINAPI hk_CreateRenderTarget(DEV, UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, DWORD q, BOOL lock, IDirect3DSurface9 **out, HANDLE *sh)
{
    UINT ow = w, oh = h;
    int scaled = scale_size(state_of(dev), &w, &h);
    HRESULT hr = O(dev)->CreateRenderTarget(dev, w, h, f, ms, q, lock, out, sh);
    if (!scaled) return hr;
    rlog("CreateRenderTarget %ux%u -> %ux%u fmt%u ms%d hr=%08lx\n", ow, oh, w, h, f, ms, hr);
    if (FAILED(hr)) return O(dev)->CreateRenderTarget(dev, ow, oh, f, ms, q, lock, out, sh);
    tag(*out, &GUID_SCALED);
    return hr;
}

static HRESULT WINAPI hk_CreateDepthStencilSurface(DEV, UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, DWORD q, BOOL discard, IDirect3DSurface9 **out, HANDLE *sh)
{
    UINT ow = w, oh = h;
    int scaled = scale_size(state_of(dev), &w, &h);
    HRESULT hr = O(dev)->CreateDepthStencilSurface(dev, w, h, f, ms, q, discard, out, sh);
    if (!scaled) return hr;
    rlog("CreateDepthStencilSurface %ux%u -> %ux%u fmt%u ms%d hr=%08lx\n", ow, oh, w, h, f, ms, hr);
    if (FAILED(hr)) return O(dev)->CreateDepthStencilSurface(dev, ow, oh, f, ms, q, discard, out, sh);
    tag(*out, &GUID_SCALED);
    return hr;
}

// In a window the back buffer can be any size, so keep it at ours. In exclusive
// fullscreen it is the display mode, which the game takes from its settings.
static HRESULT do_reset(DEV, int ex, D3DPRESENT_PARAMETERS *pp, D3DDISPLAYMODEEX *fm)
{
    const Dev *D = state_of(dev); D3DPRESENT_PARAMETERS asked; HRESULT hr;
#define RESET() (ex ? O(dev)->ResetEx(dev, pp, fm) : O(dev)->Reset(dev, pp))
    menu_free_graphics();
    if (!pp) return RESET();
    asked = *pp;
    int ours = D->scaled && pp->Windowed;
    if (ours) set_size(pp, NULL, D->tgtW, D->tgtH);
    hr = RESET();
    rlog("Reset%s %ux%u %s hr=%08lx\n", ex ? "Ex" : "", pp->BackBufferWidth, pp->BackBufferHeight, pp->Windowed ? "windowed" : "exclusive fullscreen", hr);
    if (ours && FAILED(hr) && hr != D3DERR_DEVICELOST && hr != D3DERR_DEVICENOTRESET) {
        *pp = asked; ours = 0;
        hr = RESET();
        rlog("Retried at the game's own size: hr=%08lx\n", hr);
    }
#undef RESET
    if (ours) set_size(pp, NULL, asked.BackBufferWidth ? asked.BackBufferWidth : D->natW, asked.BackBufferHeight ? asked.BackBufferHeight : D->natH);
    heal_device(dev, "reset");
    return hr;
}

static HRESULT WINAPI hk_Reset(DEV, D3DPRESENT_PARAMETERS *pp) { return do_reset(dev, 0, pp, NULL); }
static HRESULT WINAPI hk_ResetEx(DEV, D3DPRESENT_PARAMETERS *pp, D3DDISPLAYMODEEX *fm) { return do_reset(dev, 1, pp, fm); }

static HRESULT WINAPI hk_SetDepthStencilSurface(DEV, IDirect3DSurface9 *s)
{
    heal_device(dev, "setdepth");
    return O(dev)->SetDepthStencilSurface(dev, twin(dev, state_of(dev), s));
}

static HRESULT WINAPI hk_SetRenderTarget(DEV, DWORD i, IDirect3DSurface9 *s)
{
    heal_device(dev, "setrendertarget");
    return O(dev)->SetRenderTarget(dev, i, twin(dev, state_of(dev), s));
}

static HRESULT WINAPI hk_SetViewport(DEV, const D3DVIEWPORT9 *vp)
{
    float sx, sy; D3DSURFACE_DESC rd;
    if (!vp || !target_scale(dev, state_of(dev), &sx, &sy, &rd)) return O(dev)->SetViewport(dev, vp);
    D3DVIEWPORT9 v = *vp;
    v.X = scale(vp->X, sx); v.Y = scale(vp->Y, sy);
    v.Width = scale(vp->X + vp->Width, sx) - v.X; v.Height = scale(vp->Y + vp->Height, sy) - v.Y;
    if (v.X + v.Width > rd.Width) v.Width = rd.Width > v.X ? rd.Width - v.X : 0;
    if (v.Y + v.Height > rd.Height) v.Height = rd.Height > v.Y ? rd.Height - v.Y : 0;
    return O(dev)->SetViewport(dev, &v);
}

// Report viewports and scissor rects in the game's own units, so saving and
// restoring them doesn't scale them twice. D3DX's sprite and font helpers also
// build their pixel-to-screen mapping from the viewport; with the enlarged one
// they placed the game's 1080p pixel coordinates 1:1 (button glyphs at 3/4 of
// their position and size).
static HRESULT WINAPI hk_GetViewport(DEV, D3DVIEWPORT9 *vp)
{
    float sx, sy; HRESULT hr = O(dev)->GetViewport(dev, vp);
    if (SUCCEEDED(hr) && vp && target_scale(dev, state_of(dev), &sx, &sy, NULL)) {
        DWORD x1 = scale(vp->X + vp->Width, 1 / sx), y1 = scale(vp->Y + vp->Height, 1 / sy);
        vp->X = scale(vp->X, 1 / sx); vp->Y = scale(vp->Y, 1 / sy);
        vp->Width = x1 - vp->X; vp->Height = y1 - vp->Y;
    }
    return hr;
}

static HRESULT WINAPI hk_SetScissorRect(DEV, const RECT *r)
{
    float sx, sy;
    if (!r || !target_scale(dev, state_of(dev), &sx, &sy, NULL)) return O(dev)->SetScissorRect(dev, r);
    RECT s = scale_rect(r, sx, sy);
    return O(dev)->SetScissorRect(dev, &s);
}

static HRESULT WINAPI hk_GetScissorRect(DEV, RECT *r)
{
    float sx, sy; HRESULT hr = O(dev)->GetScissorRect(dev, r);
    if (SUCCEEDED(hr) && r && target_scale(dev, state_of(dev), &sx, &sy, NULL)) *r = scale_rect(r, 1 / sx, 1 / sy);
    return hr;
}

static HRESULT WINAPI hk_Clear(DEV, DWORD n, const D3DRECT *r, DWORD flags, D3DCOLOR col, float z, DWORD st)
{
    float sx, sy; HRESULT hr = D3D_OK; RECT s[32];
    if (!n || !r || !target_scale(dev, state_of(dev), &sx, &sy, NULL)) return O(dev)->Clear(dev, n, r, flags, col, z, st);
    for (DWORD k; n && SUCCEEDED(hr); n -= k, r += k) {     // D3DRECT and RECT have the same layout
        k = min(n, 32);
        for (DWORD i = 0; i < k; i++) s[i] = scale_rect((const RECT*)&r[i], sx, sy);
        hr = O(dev)->Clear(dev, k, (const D3DRECT*)s, flags, col, z, st);
    }
    return hr;
}

static HRESULT WINAPI hk_ColorFill(DEV, IDirect3DSurface9 *s, const RECT *r, D3DCOLOR col)
{
    float sx, sy; RECT s2; const Dev *D = state_of(dev);
    s = twin(dev, D, s);
    if (r && surface_scale(dev, D, s, &sx, &sy)) { s2 = scale_rect(r, sx, sy); r = &s2; }
    return O(dev)->ColorFill(dev, s, r, col);
}

// Reading back an enlarged surface into a buffer of the size the game expects:
// shrink it first.
static HRESULT WINAPI hk_GetRenderTargetData(DEV, IDirect3DSurface9 *s, IDirect3DSurface9 *dst)
{
    float sx, sy; D3DSURFACE_DESC a, b; IDirect3DSurface9 *tmp = NULL; const Dev *D = state_of(dev);
    s = twin(dev, D, s);
    if (dst && surface_scale(dev, D, s, &sx, &sy) && SUCCEEDED(IDirect3DSurface9_GetDesc(s, &a)) &&
        SUCCEEDED(IDirect3DSurface9_GetDesc(dst, &b)) && (a.Width != b.Width || a.Height != b.Height) &&
        a.MultiSampleType == D3DMULTISAMPLE_NONE &&
        SUCCEEDED(O(dev)->CreateRenderTarget(dev, b.Width, b.Height, a.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &tmp, NULL))) {
        HRESULT hr = O(dev)->StretchRect(dev, s, NULL, tmp, NULL, D3DTEXF_LINEAR);
        if (SUCCEEDED(hr)) hr = O(dev)->GetRenderTargetData(dev, tmp, dst);
        IDirect3DSurface9_Release(tmp);
        return hr;
    }
    return O(dev)->GetRenderTargetData(dev, s, dst);
}

static HRESULT WINAPI hk_StretchRect(DEV, IDirect3DSurface9 *s, const RECT *sr, IDirect3DSurface9 *d, const RECT *dr, D3DTEXTUREFILTERTYPE f)
{
    float sx, sy; RECT s2, d2; const Dev *D = state_of(dev);
    s = twin(dev, D, s); d = twin(dev, D, d);
    if (sr && surface_scale(dev, D, s, &sx, &sy)) { s2 = scale_rect(sr, sx, sy); sr = &s2; }
    if (dr && surface_scale(dev, D, d, &sx, &sy)) { d2 = scale_rect(dr, sx, sy); dr = &d2; }
    return O(dev)->StretchRect(dev, s, sr, d, dr, f);
}

// While a state block is being recorded d3d9 uses another function table, and
// afterwards it puts its own back. Hook what we need each time, right away.
static HRESULT WINAPI hk_BeginStateBlock(DEV)
{
    HRESULT hr = O(dev)->BeginStateBlock(dev);
    const DevTab *t = tab_for((void*)dev->lpVtbl);
    if (SUCCEEDED(hr) && t) set_recording(t, 1);
    heal_device(dev, "beginstateblock");
    return hr;
}

static HRESULT WINAPI hk_EndStateBlock(DEV, IDirect3DStateBlock9 **out)
{
    HRESULT hr = O(dev)->EndStateBlock(dev, out);
    const DevTab *t = tab_for((void*)dev->lpVtbl);
    if (t) set_recording(t, 0);
    heal_device(dev, "endstateblock");
    return hr;
}

static HRESULT WINAPI hk_DrawPrimitive(DEV, D3DPRIMITIVETYPE pt, UINT sv, UINT n)
{
    Swap sw; pre_draw(dev, &sw);
    HRESULT hr = O(dev)->DrawPrimitive(dev, pt, sv, n);
    post_draw(dev, &sw);
    return hr;
}

static HRESULT WINAPI hk_DrawIndexedPrimitive(DEV, D3DPRIMITIVETYPE pt, INT base, UINT minI, UINT nv, UINT si, UINT n)
{
    Swap sw; pre_draw(dev, &sw);
    HRESULT hr = O(dev)->DrawIndexedPrimitive(dev, pt, base, minI, nv, si, n);
    post_draw(dev, &sw);
    return hr;
}

static HRESULT WINAPI hk_DrawPrimitiveUP(DEV, D3DPRIMITIVETYPE pt, UINT n, const void *v, UINT stride)
{
    Swap sw; pre_draw(dev, &sw);
    HRESULT hr = O(dev)->DrawPrimitiveUP(dev, pt, n, v, stride);
    post_draw(dev, &sw);
    return hr;
}

static HRESULT WINAPI hk_DrawIndexedPrimitiveUP(DEV, D3DPRIMITIVETYPE pt, UINT minI, UINT nv, UINT n, const void *idx, D3DFORMAT ifmt, const void *v, UINT stride)
{
    Swap sw; pre_draw(dev, &sw);
    HRESULT hr = O(dev)->DrawIndexedPrimitiveUP(dev, pt, minI, nv, n, idx, ifmt, v, stride);
    post_draw(dev, &sw);
    return hr;
}

// The settings menu. While it's closed all that happens is a look at one key.
static void show_menu(DEV)
{
    static int open, wasDown, saved;
    const Dev *D = state_of(dev); const DevTab *t = tab_for((void*)dev->lpVtbl);
    if (D == &g_noDev || !g_safe.set.menuKey || !t || t->recording) return;
    int down = GetForegroundWindow() == D->win && (GetAsyncKeyState(g_safe.set.menuKey) & 0x8000);
    if (down && !wasDown) { open = !open; saved = 0; if (!open) menu_close(); }
    wasDown = down;
    if (!open) return;

    MenuInfo in = { NATIVERES_VERSION, D->natW, D->natH, D->scaled ? D->tgtW : D->natW, D->scaled ? D->tgtH : D->natH, saved };
    Settings now = g_safe.set, s = now;
    int r = menu_frame(dev, &t->orig, D->win, &in, &s);
    for (int i = 0; i < (int)NKEYS; i++) if (FIELD(s, i) < g_keys[i].lo || FIELD(s, i) > g_keys[i].hi) s = now;
    if (memcmp(&s, &now, sizeof s)) { safe_write(&g_safe.set, &s, sizeof s); saved = 0; }
    if (r & MENU_SAVE) saved = save_config() ? 1 : -1;
    if (r & MENU_CLOSE) { open = 0; menu_close(); }
}

// Present source rects refer to the (scaled) back buffer.
static const RECT *present_rect(DEV, const RECT *a, RECT *tmp)
{
    IDirect3DSurface9 *bb; float sx, sy; const Dev *D = state_of(dev);
    if (!a || !D->scaled || FAILED(O(dev)->GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return a;
    if (surface_scale(dev, D, bb, &sx, &sy)) { *tmp = scale_rect(a, sx, sy); a = tmp; }
    IDirect3DSurface9_Release(bb);
    return a;
}

static HRESULT WINAPI hk_Present(DEV, const RECT *a, const RECT *b, HWND w, const RGNDATA *r)
{
    RECT tmp; heal_device(dev, "present"); show_menu(dev);
    return O(dev)->Present(dev, present_rect(dev, a, &tmp), b, w, r);
}

static HRESULT WINAPI hk_PresentEx(DEV, const RECT *a, const RECT *b, HWND w, const RGNDATA *r, DWORD f)
{
    RECT tmp; heal_device(dev, "present"); show_menu(dev);
    return O(dev)->PresentEx(dev, present_rect(dev, a, &tmp), b, w, r, f);
}

static HRESULT WINAPI hk_SC_Present(IDirect3DSwapChain9Ex *sc, const RECT *a, const RECT *b, HWND w, const RGNDATA *r, DWORD f)
{
    IDirect3DDevice9 *d = NULL; RECT tmp;
    if (SUCCEEDED(IDirect3DSwapChain9Ex_GetDevice(sc, &d))) {
        heal_device((IDirect3DDevice9Ex*)d, "present");
        show_menu((IDirect3DDevice9Ex*)d);
        a = present_rect((IDirect3DDevice9Ex*)d, a, &tmp);
        IDirect3DDevice9_Release(d);
    }
    return g_safe.scPresent(sc, a, b, w, r, f);
}

// rec = 0: not while a state block is recorded, where our shader swap would end
// up in the block.
typedef struct { size_t off; void *hk; const char *name; int rec; } Slot;
#define S(n)  { offsetof(IDirect3DDevice9ExVtbl, n), (void*)hk_##n, #n, 1 }
#define SN(n) { offsetof(IDirect3DDevice9ExVtbl, n), (void*)hk_##n, #n, 0 }
static const Slot g_slots[] = {
    S(Release),
    S(CreateTexture), S(CreateRenderTarget), S(CreateDepthStencilSurface),
    S(SetRenderTarget), S(SetDepthStencilSurface), S(SetViewport), S(GetViewport),
    S(SetScissorRect), S(GetScissorRect), S(Clear), S(ColorFill), S(GetRenderTargetData), S(StretchRect),
    S(Present), S(PresentEx), S(Reset), S(ResetEx), S(EndStateBlock), SN(BeginStateBlock),
    SN(DrawPrimitive), SN(DrawIndexedPrimitive), SN(DrawPrimitiveUP), SN(DrawIndexedPrimitiveUP),
};
#undef S
#undef SN
#define NSLOTS (sizeof g_slots / sizeof *g_slots)

static int in_d3d9(void *p)
{
    MEMORY_BASIC_INFORMATION mbi;
    return g_safe.real && VirtualQuery(p, &mbi, sizeof mbi) && mbi.AllocationBase == (void*)g_safe.real;
}

// Hook the device's current vtable, and re-hook any slot that was put back to
// a d3d9.dll function since we last looked. Slots taken over by some other
// hooker (pointing outside d3d9.dll) are left alone to avoid call loops.
static void heal_device(IDirect3DDevice9Ex *dev, const char *via)
{
    void **vt = (void**)dev->lpVtbl;
    int fresh = 0;
    AcquireSRWLockExclusive(&g_tabLock);
    const DevTab *t = tab_for(vt);
    if (!t) {
        DevTab add = {0}; add.vt = vt; add.dev = dev; add.orig = *dev->lpVtbl;
        if (!(t = tab_for(NULL))) { ReleaseSRWLockExclusive(&g_tabLock); return; }
        fresh = 1;
        safe_write(t, &add, sizeof add);
        if (!g_safe.first.Release) safe_write(&g_safe.first, &add.orig, sizeof add.orig);
        rlog("Hooking device vtable #%d (via %s)\n", (int)(t - g_safe.tabs), via);
    }
    for (size_t i = 0; i < NSLOTS; i++) {
        void **p = (void**)((BYTE*)vt + g_slots[i].off);
        if (*p == g_slots[i].hk || (t->recording && !g_slots[i].rec)) continue;
        if (!fresh && !in_d3d9(*p)) {
            static int warned[NSLOTS];
            if (!warned[i]) { warned[i] = 1; rlog("Slot %s taken by a foreign hook, leaving it\n", g_slots[i].name); }
            continue;
        }
        void *const *keep = (void *const*)((const BYTE*)&t->orig + g_slots[i].off);
        if (*keep != *p) safe_write(keep, p, sizeof *p);
        patch_slot(p, g_slots[i].hk);
    }
    ReleaseSRWLockExclusive(&g_tabLock);
}

static void hook_device(IDirect3DDevice9Ex *dev, const D3DPRESENT_PARAMETERS *pp, DWORD flags)
{
    if (pp) rlog("Device created: backbuffer %ux%u fmt%u ms%d windowed%d swap%d refresh%u flags%lx\n",
                 pp->BackBufferWidth, pp->BackBufferHeight, pp->BackBufferFormat, pp->MultiSampleType,
                 pp->Windowed, pp->SwapEffect, pp->FullScreen_RefreshRateInHz, flags);
    heal_device(dev, "create");

    IDirect3DSwapChain9 *sc;
    if (SUCCEEDED(O(dev)->GetSwapChain(dev, 0, &sc))) {
        IDirect3DSwapChain9ExVtbl *vt = (IDirect3DSwapChain9ExVtbl*)sc->lpVtbl;
        if (vt->Present != hk_SC_Present && (!g_safe.scPresent || in_d3d9((void*)vt->Present))) {
            safe_write(&g_safe.scPresent, &vt->Present, sizeof vt->Present);
            patch_slot((void**)&vt->Present, (void*)hk_SC_Present);
        }
        IDirect3DSwapChain9_Release(sc);
    }
}

// ---------------------------------------------------------------- IDirect3D9Ex hooks

static HRESULT do_create(IDirect3D9Ex *d3d, int ex, UINT ad, D3DDEVTYPE ty, HWND w, DWORD fl, D3DPRESENT_PARAMETERS *pp, D3DDISPLAYMODEEX *fm, IDirect3DDevice9Ex **out)
{
#define CREATE() (ex ? g_safe.d3d.CreateDeviceEx(d3d, ad, ty, w, fl, pp, fm, out) : g_safe.d3d.CreateDevice(d3d, ad, ty, w, fl, pp, (IDirect3DDevice9**)out))
    Dev plan; const Dev *D; D3DPRESENT_PARAMETERS asked = {0}; D3DDISPLAYMODEEX askedMode = {0};
    if (!pp || (fl & D3DCREATE_ADAPTERGROUP_DEVICE)) return CREATE();   // an array of settings: not ours to change
    if (!free_state()) { rlog("Too many devices, leaving this one alone\n"); return CREATE(); }
    asked = *pp; if (fm) askedMode = *fm;
    plan_resolution(w, pp, &plan);
    if (plan.scaled) set_size(pp, fm, plan.tgtW, plan.tgtH);
    HRESULT hr = CREATE();
    if (FAILED(hr)) rlog("CreateDevice%s %ux%u failed: %08lx\n", ex ? "Ex" : "", pp->BackBufferWidth, pp->BackBufferHeight, hr);
    if (FAILED(hr) && plan.scaled) {
        *pp = asked; if (fm) *fm = askedMode;
        plan.scaled = 0; plan.sx = plan.sy = 1;
        hr = CREATE();
        rlog("Retried at the game's own size: hr=%08lx\n", hr);
    }
#undef CREATE
    if (SUCCEEDED(hr)) {
        forget_device(*out);                    // in case one at this address was freed unseen
        lock_devs();
        plan.dev = *out;
        if ((D = free_state())) safe_write(D, &plan, sizeof plan);
        unlock_devs();
        hook_device(*out, pp, fl);
    }
    if (plan.scaled) {                          // the game keeps seeing its own values
        set_size(pp, NULL, asked.BackBufferWidth ? asked.BackBufferWidth : plan.natW, asked.BackBufferHeight ? asked.BackBufferHeight : plan.natH);
        if (fm) *fm = askedMode;
    }
    return hr;
}

static HRESULT WINAPI hk_CreateDevice(IDirect3D9Ex *d3d, UINT ad, D3DDEVTYPE ty, HWND w, DWORD fl, D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **out)
{
    return do_create(d3d, 0, ad, ty, w, fl, pp, NULL, (IDirect3DDevice9Ex**)out);
}

static HRESULT WINAPI hk_CreateDeviceEx(IDirect3D9Ex *d3d, UINT ad, D3DDEVTYPE ty, HWND w, DWORD fl, D3DPRESENT_PARAMETERS *pp, D3DDISPLAYMODEEX *fm, IDirect3DDevice9Ex **out)
{
    return do_create(d3d, 1, ad, ty, w, fl, pp, fm, out);
}

// ---------------------------------------------------------------- exports

// The system's own d3d9.dll, by full path, with everything it needs also taken
// from the system folder and never from the game's.
static void *real(const char *name)
{
    static const wchar_t dll[] = L"\\d3d9.dll";
    if (!g_safe.real) {
        wchar_t p[MAX_PATH]; UINT n = GetSystemDirectoryW(p, MAX_PATH);
        if (!n || n + sizeof dll / sizeof *dll > MAX_PATH) return NULL;
        wcscat_s(p, MAX_PATH, dll);
        HMODULE h = LoadLibraryExW(p, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!h) { rlog("Can't load the system d3d9.dll: error %lu\n", GetLastError()); return NULL; }
        safe_write(&g_safe.real, &h, sizeof h);
    }
    return g_safe.real ? (void*)GetProcAddress(g_safe.real, name) : NULL;
}

// The game's tables point into this DLL once hooked, so it must never unload.
static int stay_loaded(void)
{
    HMODULE h;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)(void*)hk_CreateDeviceEx, &h);
}

HRESULT WINAPI Direct3DCreate9Ex(UINT sdk, IDirect3D9Ex **out)
{
    HRESULT (WINAPI *fn)(UINT, IDirect3D9Ex**) = real("Direct3DCreate9Ex");
    if (!fn) return D3DERR_NOTAVAILABLE;
    HRESULT hr = fn(sdk, out);
    if (g_safe.set.enabled && SUCCEEDED(hr) && !g_safe.d3dHooked && stay_loaded()) {
        const int one = 1;
        IDirect3D9ExVtbl *vt = (IDirect3D9ExVtbl*)(*out)->lpVtbl;
        safe_write(&g_safe.d3d, vt, sizeof g_safe.d3d);
        patch_slot((void**)&vt->CreateDevice, (void*)hk_CreateDevice);
        patch_slot((void**)&vt->CreateDeviceEx, (void*)hk_CreateDeviceEx);
        safe_write(&g_safe.d3dHooked, &one, sizeof one);
        rlog("Direct3DCreate9Ex hooked\n");
    }
    return hr;
}

IDirect3D9 *WINAPI Direct3DCreate9(UINT sdk)
{
    IDirect3D9 *(WINAPI *fn)(UINT) = real("Direct3DCreate9");
    return fn ? fn(sdk) : NULL;
}

int  WINAPI D3DPERF_BeginEvent(D3DCOLOR c, LPCWSTR n) { int (WINAPI *f)(D3DCOLOR, LPCWSTR) = real("D3DPERF_BeginEvent"); return f ? f(c, n) : 0; }
int  WINAPI D3DPERF_EndEvent(void)                    { int (WINAPI *f)(void) = real("D3DPERF_EndEvent"); return f ? f() : 0; }
void WINAPI D3DPERF_SetMarker(D3DCOLOR c, LPCWSTR n)  { void (WINAPI *f)(D3DCOLOR, LPCWSTR) = real("D3DPERF_SetMarker"); if (f) f(c, n); }
void WINAPI D3DPERF_SetRegion(D3DCOLOR c, LPCWSTR n)  { void (WINAPI *f)(D3DCOLOR, LPCWSTR) = real("D3DPERF_SetRegion"); if (f) f(c, n); }
BOOL WINAPI D3DPERF_QueryRepeatFrame(void)            { BOOL (WINAPI *f)(void) = real("D3DPERF_QueryRepeatFrame"); return f ? f() : 0; }
void WINAPI D3DPERF_SetOptions(DWORD o)               { void (WINAPI *f)(DWORD) = real("D3DPERF_SetOptions"); if (f) f(o); }
DWORD WINAPI D3DPERF_GetStatus(void)                  { DWORD (WINAPI *f)(void) = real("D3DPERF_GetStatus"); return f ? f() : 0; }

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        wchar_t dir[MAX_PATH], lp[MAX_PATH];
        DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH);
        wchar_t *s = n && n < MAX_PATH ? wcsrchr(dir, L'\\') : NULL;
        int ok = s && s - dir < MAX_PATH - 24 && is_local(dir);     // room for our file names
        if (ok) {
            *s = 0;
            swprintf(lp, MAX_PATH, L"%s\\P4U2_nativeres.log", dir);
            FILE *f = _wfopen(lp, L"wN");       // N: not inherited by other programs
            safe_write(&g_safe.log, &f, sizeof f);
        }
        load_config(ok ? dir : NULL);
        rlog("P4U2 NativeRes " NATIVERES_VERSION " loaded. Enabled=%d SpriteFilter=%d PixelScale=%d\n", g_safe.set.enabled, g_safe.set.spriteFilter, g_safe.set.pixelScale);
    }
    return TRUE;
}
