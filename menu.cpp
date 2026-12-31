// In-game settings menu (Dear ImGui). It leaves the game's window alone: no
// window procedure is replaced and no message is held back, the mouse is simply
// read once per frame. Everything here exists only while the menu is open.
#define CINTERFACE
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include "imgui.h"
#include "menu.h"

static ImGuiContext       *s_ctx;
static IDirect3DTexture9  *s_font;
static IDirect3DDevice9Ex *s_dev;          // s_font's device; not a reference of its own
static LARGE_INTEGER       s_last;

struct Vertex { float x, y, z, rhw; D3DCOLOR col; float u, v; };
#define VERTEX_FVF (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1)

extern "C" int menu_holds(const IDirect3DDevice9Ex *dev) { return s_font && s_dev == dev; }

extern "C" void menu_free_graphics(void)
{
    IDirect3DTexture9 *t = s_font;
    s_font = NULL; s_dev = NULL;           // first: releasing it can call back into the mod
    if (t) IDirect3DTexture9_Release(t);
}

extern "C" void menu_close(void)
{
    menu_free_graphics();
    if (s_ctx) ImGui::DestroyContext(s_ctx);
    s_ctx = NULL;
}

static void open(UINT height)
{
    s_ctx = ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = io.LogFilename = NULL;
    io.MouseDrawCursor = true;             // the game hides the system cursor
    float scale = height > 720 ? height / 720.0f : 1.0f;
    ImFontConfig fc; fc.SizePixels = (float)(int)(13.0f * scale);
    io.Fonts->AddFontDefault(&fc);
    ImGui::StyleColorsDark();
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImGui::GetStyle().WindowRounding = 4 * scale;
    ImGui::GetStyle().MouseCursorScale = scale;
    QueryPerformanceCounter(&s_last);
}

static bool make_font(IDirect3DDevice9Ex *dev, const IDirect3DDevice9ExVtbl *o)
{
    if (s_font && s_dev == dev) return true;
    menu_free_graphics();
    unsigned char *px; int w, h; D3DLOCKED_RECT lr; IDirect3DTexture9 *t = NULL;
    ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&px, &w, &h);     // white, so the channel order doesn't matter
    if (FAILED(o->CreateTexture(dev, w, h, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t, NULL))) return false;
    if (FAILED(IDirect3DTexture9_LockRect(t, 0, &lr, NULL, 0))) { IDirect3DTexture9_Release(t); return false; }
    for (int y = 0; y < h; y++) memcpy((BYTE*)lr.pBits + (size_t)y * lr.Pitch, px + (size_t)y * w * 4, (size_t)w * 4);
    IDirect3DTexture9_UnlockRect(t, 0);
    s_font = t; s_dev = dev;
    return true;
}

static void read_input(HWND win, UINT w, UINT h)
{
    ImGuiIO &io = ImGui::GetIO(); LARGE_INTEGER now, f; POINT p; RECT rc;
    QueryPerformanceCounter(&now); QueryPerformanceFrequency(&f);
    float dt = (float)(now.QuadPart - s_last.QuadPart) / f.QuadPart;
    io.DeltaTime = dt < 0.0001f ? 0.0001f : dt > 0.1f ? 0.1f : dt;
    s_last = now;
    io.DisplaySize = ImVec2((float)w, (float)h);
    // The window can be a different size than the picture.
    if (GetCursorPos(&p) && ScreenToClient(win, &p) && GetClientRect(win, &rc) && rc.right > 0 && rc.bottom > 0)
        io.AddMousePosEvent((float)p.x * w / rc.right, (float)p.y * h / rc.bottom);
    int button = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    io.AddMouseButtonEvent(0, GetForegroundWindow() == win && (GetAsyncKeyState(button) & 0x8000));
}

static void help(const char *text)
{
    ImGui::SameLine(); ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text);
}

static int draw_menu(const MenuInfo *in, Settings *s)
{
    static const struct { int w, h; } sizes[] = { {0, 0}, {2560, 1440}, {3440, 1440}, {3840, 2160} };
    int result = 0; char text[64];
    const ImVec4 amber(1, 0.8f, 0.3f, 1);
    ImGui::SetNextWindowPos(ImVec2(40, 40), ImGuiCond_FirstUseEver);
    snprintf(text, sizeof text, "P4U2 NativeRes %s", in->version);
    ImGui::Begin(text, NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse);

    ImGui::SeparatorText("Character sprites");
    ImGui::RadioButton("Off (the game's own look)", &s->spriteFilter, 0);
    ImGui::RadioButton("Sharp", &s->spriteFilter, 1);
    help("Plain pixels, all the same size,\nwith their edges antialiased.");
    ImGui::RadioButton("Smooth", &s->spriteFilter, 2);
    help("Fully blended colours. Softer.");
    ImGui::RadioButton("xBR", &s->spriteFilter, 3);
    help("Crisp colours, with stair-stepped outlines\nredrawn as clean lines. Characters only;\nshadows and effects use Sharp.");
    ImGui::RadioButton("Pixel-perfect", &s->spriteFilter, 4);
    help("As the sprites would look at the game's native\n720p, scaled by a whole number. Exact at 1440p\n(2x) and 4K (3x). Characters only.");
    if (s->spriteFilter == 4) {
        static const char *const names[] = { "Automatic", "1x", "2x", "3x", "4x" };
        snprintf(text, sizeof text, "%dx", s->pixelScale);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
        if (ImGui::BeginCombo("Pixel size", s->pixelScale <= 4 ? names[s->pixelScale] : text)) {
            for (int i = 0; i < 5; i++) if (ImGui::Selectable(names[i], s->pixelScale == i)) s->pixelScale = i;
            ImGui::EndCombo();
        }
        if (!s->pixelScale && in->h % 720) ImGui::TextColored(amber, "%u lines isn't a whole multiple of 720,\nso Sharp or xBR may look better.", in->h);
    }

    ImGui::SeparatorText("Resolution");
    ImGui::Text("Rendering at %ux%u (the game alone: %ux%u)", in->w, in->h, in->natW, in->natH);
    snprintf(text, sizeof text, s->resW && s->resH ? "%dx%d" : "Same as the game's setting", s->resW, s->resH);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16);
    if (ImGui::BeginCombo("Render size", text)) {
        for (int i = 0; i < 4; i++) {
            snprintf(text, sizeof text, i ? "%dx%d" : "Same as the game's setting", sizes[i].w, sizes[i].h);
            if (ImGui::Selectable(text, s->resW == sizes[i].w && s->resH == sizes[i].h)) { s->resW = sizes[i].w; s->resH = sizes[i].h; }
        }
        ImGui::EndCombo();
    }
    help("Best left on the game's setting. A size that isn't\nyour screen's gets stretched to fit it.");
    bool on = s->enabled != 0;
    if (ImGui::Checkbox("Use NativeRes", &on)) s->enabled = on;
    help("Turning this off also turns off this menu. To get\nit back, set Enabled=1 in P4U2_nativeres.ini.");
    ImGui::TextDisabled("These two need Save and a restart of the game.");

    ImGui::Separator();
    if (ImGui::Button("Save settings")) result |= MENU_SAVE;
    ImGui::SameLine();
    if (ImGui::Button("Close")) result |= MENU_CLOSE;
    ImGui::SameLine();
    if (in->saved > 0) ImGui::TextDisabled("Saved");
    else if (in->saved < 0) ImGui::TextColored(amber, "Couldn't write the ini file");
    else if (s->menuKey >= VK_F1 && s->menuKey <= VK_F24) ImGui::TextDisabled("F%d opens and closes this", s->menuKey - VK_F1 + 1);
    ImGui::End();
    return result;
}

// The device state the menu needs. Exactly these are put back afterwards.
static const DWORD rs[][2] = {
    { D3DRS_ZENABLE, FALSE }, { D3DRS_ZWRITEENABLE, FALSE }, { D3DRS_STENCILENABLE, FALSE }, { D3DRS_FILLMODE, D3DFILL_SOLID },
    { D3DRS_SHADEMODE, D3DSHADE_GOURAUD }, { D3DRS_CULLMODE, D3DCULL_NONE }, { D3DRS_LIGHTING, FALSE }, { D3DRS_FOGENABLE, FALSE },
    { D3DRS_ALPHATESTENABLE, FALSE }, { D3DRS_ALPHABLENDENABLE, TRUE }, { D3DRS_SEPARATEALPHABLENDENABLE, FALSE }, { D3DRS_BLENDOP, D3DBLENDOP_ADD },
    { D3DRS_SRCBLEND, D3DBLEND_SRCALPHA }, { D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA }, { D3DRS_COLORWRITEENABLE, 7 }, { D3DRS_SRGBWRITEENABLE, FALSE },
    { D3DRS_SCISSORTESTENABLE, TRUE }, { D3DRS_CLIPPLANEENABLE, 0 }, { D3DRS_WRAP0, 0 }, { D3DRS_SPECULARENABLE, FALSE }, { D3DRS_MULTISAMPLEMASK, 0xffffffff } };
static const DWORD ts[][2] = {
    { D3DTSS_COLOROP, D3DTOP_MODULATE }, { D3DTSS_COLORARG1, D3DTA_TEXTURE }, { D3DTSS_COLORARG2, D3DTA_DIFFUSE }, { D3DTSS_ALPHAOP, D3DTOP_MODULATE },
    { D3DTSS_ALPHAARG1, D3DTA_TEXTURE }, { D3DTSS_ALPHAARG2, D3DTA_DIFFUSE }, { D3DTSS_TEXCOORDINDEX, 0 }, { D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE }, { D3DTSS_RESULTARG, D3DTA_CURRENT } };
static const DWORD ss[][2] = {
    { D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP }, { D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP }, { D3DSAMP_MINFILTER, D3DTEXF_LINEAR }, { D3DSAMP_MAGFILTER, D3DTEXF_LINEAR },
    { D3DSAMP_MIPFILTER, D3DTEXF_NONE }, { D3DSAMP_MAXMIPLEVEL, 0 }, { D3DSAMP_SRGBTEXTURE, FALSE } };
static const DWORD ts1[][2] = { { D3DTSS_COLOROP, D3DTOP_DISABLE }, { D3DTSS_ALPHAOP, D3DTOP_DISABLE } };

// What the game had set. A state block would be shorter, but restoring one also
// writes shader constants, and in tests it changed some the game hadn't set.
struct Saved {
    DWORD rs[ARRAYSIZE(::rs)], ts[ARRAYSIZE(::ts)], ts1[ARRAYSIZE(::ts1)], ss[ARRAYSIZE(::ss)];
    IDirect3DBaseTexture9 *tex; IDirect3DVertexShader9 *vs; IDirect3DPixelShader9 *ps; IDirect3DVertexDeclaration9 *decl;
    IDirect3DVertexBuffer9 *vb; UINT vbOffset, vbStride; IDirect3DIndexBuffer9 *ib;
    IDirect3DSurface9 *rt[4], *ds; D3DVIEWPORT9 vp; RECT scissor;
};

static void save_state(IDirect3DDevice9Ex *dev, const IDirect3DDevice9ExVtbl *o, Saved *g)
{
    memset(g, 0, sizeof *g);
    for (int i = 0; i < ARRAYSIZE(rs); i++)  o->GetRenderState(dev, (D3DRENDERSTATETYPE)rs[i][0], &g->rs[i]);
    for (int i = 0; i < ARRAYSIZE(ts); i++)  o->GetTextureStageState(dev, 0, (D3DTEXTURESTAGESTATETYPE)ts[i][0], &g->ts[i]);
    for (int i = 0; i < ARRAYSIZE(ts1); i++) o->GetTextureStageState(dev, 1, (D3DTEXTURESTAGESTATETYPE)ts1[i][0], &g->ts1[i]);
    for (int i = 0; i < ARRAYSIZE(ss); i++)  o->GetSamplerState(dev, 0, (D3DSAMPLERSTATETYPE)ss[i][0], &g->ss[i]);
    o->GetTexture(dev, 0, &g->tex); o->GetVertexShader(dev, &g->vs); o->GetPixelShader(dev, &g->ps); o->GetVertexDeclaration(dev, &g->decl);
    o->GetStreamSource(dev, 0, &g->vb, &g->vbOffset, &g->vbStride); o->GetIndices(dev, &g->ib);
    for (DWORD i = 0; i < 4; i++) if (FAILED(o->GetRenderTarget(dev, i, &g->rt[i]))) g->rt[i] = NULL;
    if (FAILED(o->GetDepthStencilSurface(dev, &g->ds))) g->ds = NULL;
    o->GetViewport(dev, &g->vp); o->GetScissorRect(dev, &g->scissor);
}

template<class T> static void drop(T *p) { if (p) p->lpVtbl->Release(p); }

static void restore_state(IDirect3DDevice9Ex *dev, const IDirect3DDevice9ExVtbl *o, Saved *g)
{
    for (DWORD i = 0; i < 4; i++) if (g->rt[i]) o->SetRenderTarget(dev, i, g->rt[i]);
    o->SetDepthStencilSurface(dev, g->ds);
    o->SetViewport(dev, &g->vp); o->SetScissorRect(dev, &g->scissor);     // setting a target changes both
    for (int i = 0; i < ARRAYSIZE(rs); i++)  o->SetRenderState(dev, (D3DRENDERSTATETYPE)rs[i][0], g->rs[i]);
    for (int i = 0; i < ARRAYSIZE(ts); i++)  o->SetTextureStageState(dev, 0, (D3DTEXTURESTAGESTATETYPE)ts[i][0], g->ts[i]);
    for (int i = 0; i < ARRAYSIZE(ts1); i++) o->SetTextureStageState(dev, 1, (D3DTEXTURESTAGESTATETYPE)ts1[i][0], g->ts1[i]);
    for (int i = 0; i < ARRAYSIZE(ss); i++)  o->SetSamplerState(dev, 0, (D3DSAMPLERSTATETYPE)ss[i][0], g->ss[i]);
    o->SetTexture(dev, 0, g->tex); o->SetVertexShader(dev, g->vs); o->SetPixelShader(dev, g->ps);
    if (g->decl) o->SetVertexDeclaration(dev, g->decl); else o->SetFVF(dev, 0);
    o->SetStreamSource(dev, 0, g->vb, g->vbOffset, g->vbStride); o->SetIndices(dev, g->ib);
    drop(g->tex); drop(g->vs); drop(g->ps); drop(g->decl); drop(g->vb); drop(g->ib); drop(g->ds);
    for (auto t : g->rt) drop(t);
}

static void draw_lists(IDirect3DDevice9Ex *dev, const IDirect3DDevice9ExVtbl *o, const ImDrawData *dd)
{
    D3DVIEWPORT9 vp = { 0, 0, (DWORD)dd->DisplaySize.x, (DWORD)dd->DisplaySize.y, 0, 1 };
    o->SetViewport(dev, &vp);
    o->SetVertexShader(dev, NULL); o->SetPixelShader(dev, NULL); o->SetFVF(dev, VERTEX_FVF);
    for (auto &x : rs) o->SetRenderState(dev, (D3DRENDERSTATETYPE)x[0], x[1]);
    for (auto &x : ts) o->SetTextureStageState(dev, 0, (D3DTEXTURESTAGESTATETYPE)x[0], x[1]);
    for (auto &x : ss) o->SetSamplerState(dev, 0, (D3DSAMPLERSTATETYPE)x[0], x[1]);
    for (auto &x : ts1) o->SetTextureStageState(dev, 1, (D3DTEXTURESTAGESTATETYPE)x[0], x[1]);
    o->SetTexture(dev, 0, (IDirect3DBaseTexture9*)s_font);

    ImVector<Vertex> vb;
    for (const ImDrawList *l : dd->CmdLists) {
        vb.resize(l->VtxBuffer.Size);
        for (int i = 0; i < vb.Size; i++) {
            const ImDrawVert &v = l->VtxBuffer[i];
            vb[i] = { v.pos.x - 0.5f, v.pos.y - 0.5f, 0, 1, v.col, v.uv.x, v.uv.y };
        }
        for (const ImDrawCmd &c : l->CmdBuffer) {
            RECT r = { (LONG)max(c.ClipRect.x, 0.0f), (LONG)max(c.ClipRect.y, 0.0f),
                       (LONG)min(c.ClipRect.z, dd->DisplaySize.x), (LONG)min(c.ClipRect.w, dd->DisplaySize.y) };
            if (c.UserCallback || !c.ElemCount || r.right <= r.left || r.bottom <= r.top) continue;
            o->SetScissorRect(dev, &r);
            o->DrawIndexedPrimitiveUP(dev, D3DPT_TRIANGLELIST, 0, vb.Size - c.VtxOffset, c.ElemCount / 3, l->IdxBuffer.Data + c.IdxOffset,
                                      sizeof(ImDrawIdx) == 2 ? D3DFMT_INDEX16 : D3DFMT_INDEX32, vb.Data + c.VtxOffset, sizeof(Vertex));
        }
    }
}

extern "C" int menu_frame(IDirect3DDevice9Ex *dev, const IDirect3DDevice9ExVtbl *o, HWND win, const MenuInfo *info, Settings *s)
{
    IDirect3DSurface9 *bb = NULL; D3DSURFACE_DESC d;
    if (FAILED(o->GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return 0;
    if (FAILED(IDirect3DSurface9_GetDesc(bb, &d))) { IDirect3DSurface9_Release(bb); return 0; }
    if (!s_ctx) open(d.Height);
    int result = 0;
    if (make_font(dev, o)) {
        read_input(win, d.Width, d.Height);
        ImGui::NewFrame();
        result = draw_menu(info, s);
        ImGui::Render();
        if (SUCCEEDED(o->BeginScene(dev))) {
            Saved g; save_state(dev, o, &g);
            o->SetRenderTarget(dev, 0, bb);
            for (DWORD i = 1; i < 4; i++) if (g.rt[i]) o->SetRenderTarget(dev, i, NULL);
            o->SetDepthStencilSurface(dev, NULL);
            draw_lists(dev, o, ImGui::GetDrawData());
            o->EndScene(dev);
            restore_state(dev, o, &g);
        }
    }
    IDirect3DSurface9_Release(bb);
    return result;
}
