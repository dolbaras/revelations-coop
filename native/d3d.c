/*
 * Direct3D 9 hooks: device creation (adapter, windowed for test instances), Reset, Present, screenshots.
 *
 * The exe imports d3d9.dll!Direct3DCreate9 by name, so the hook goes through its import slot; everything after that is COM
 * vtables (IDirect3D9::CreateDevice slot 16, IDirect3DDevice9::Reset 16, Present 17). Presents are also the "the stub is long
 * done, the game renders" marker: the first one is logged with the .text state.
 *
 *   REV1_SHOTDIR=<dir>  where screenshots go (default: rev1_coop\shots next to the exe)
 *   REV1_SHOTS=s1,s2    also save a frame this many seconds after the device was created
 *   F11 (game window in front) or the console command "shot": save the next presented frame as shotNNNN_SSS.bmp
 */
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "r1.h"
#include "devreset.h"
#include "flash2.h"
#include "split.h"

typedef IDirect3D9 *(WINAPI *Direct3DCreate9_t)(UINT);
typedef HRESULT (WINAPI *CreateDevice_t)(IDirect3D9 *, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS *, IDirect3DDevice9 **);
typedef HRESULT (WINAPI *Present_t)(IDirect3DDevice9 *, const RECT *, const RECT *, HWND, const RGNDATA *);
typedef HRESULT (WINAPI *Reset_t)(IDirect3DDevice9 *, D3DPRESENT_PARAMETERS *);
static Direct3DCreate9_t real_Direct3DCreate9;
static CreateDevice_t real_CreateDevice;
static Present_t real_Present;
static Reset_t real_Reset;

/* test hook (console `devreset <n>`, test instances only): the next n Reset calls answer DEVICELOST without the device
   being lost, so the wait in hook_Reset can be run for real. Requested here, run by hook_Present on the render thread. */
static LONG devreset_inject, devreset_test_pending;
static D3DPRESENT_PARAMETERS dr_pp;
/* fix026f: the second human's flashlight is written into the light while his viewport draws (flash2.c) */
typedef HRESULT (WINAPI *SetViewport_t)(IDirect3DDevice9 *, const D3DVIEWPORT9 *);
static SetViewport_t real_SetViewport;
static HRESULT WINAPI hook_SetViewport(IDirect3DDevice9 *d, const D3DVIEWPORT9 *v)
{
    if (v)
        flash2_viewport(v->X, v->Y, v->Width, v->Height, dr_pp.BackBufferWidth, dr_pp.BackBufferHeight);
    return real_SetViewport(d, v);
}   /* the last parameters of CreateDevice / Reset, for the test Reset */
static HRESULT do_reset(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *pp)
{
    if (devreset_inject > 0) {
        devreset_inject--;
        return (HRESULT)DEVRESET_LOST;
    }
    return real_Reset(dev, pp);
}
void d3d_devreset_request(int n) { InterlockedExchange(&devreset_test_pending, n); }

static char shot_dir[MAX_PATH];
static int shot_secs[32], shot_count, shot_next, shot_serial;
static DWORD t0;
static volatile LONG shot_asked;
static volatile unsigned frames;

unsigned d3d_frames(void) { return frames; }
void d3d_request_shot(void) { InterlockedExchange(&shot_asked, 1); }

static void save_frame(IDirect3DDevice9 *dev)
{
    IDirect3DSurface9 *bb = NULL, *sys = NULL;
    D3DSURFACE_DESC d;
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)))
        return;
    IDirect3DSurface9_GetDesc(bb, &d);
    if (d.Format != D3DFMT_X8R8G8B8 && d.Format != D3DFMT_A8R8G8B8) {
        r1_log("shot: back buffer format %d not supported", d.Format);
        goto done;
    }
    HRESULT hr = IDirect3DDevice9_CreateOffscreenPlainSurface(dev, d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, NULL);
    if (SUCCEEDED(hr) && FAILED(IDirect3DDevice9_GetRenderTargetData(dev, bb, sys))) {
        /* (a multisampled back buffer: resolve through a plain render target) */
        IDirect3DSurface9 *rt = NULL;
        hr = IDirect3DDevice9_CreateRenderTarget(dev, d.Width, d.Height, d.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, NULL);
        if (SUCCEEDED(hr))
            hr = IDirect3DDevice9_StretchRect(dev, bb, NULL, rt, NULL, D3DTEXF_NONE);
        if (SUCCEEDED(hr))
            hr = IDirect3DDevice9_GetRenderTargetData(dev, rt, sys);
        if (rt)
            IDirect3DSurface9_Release(rt);
    }
    if (SUCCEEDED(hr))
        hr = IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY);
    if (FAILED(hr)) {
        r1_log("shot: copy of the back buffer failed (hr=0x%08lx, %ux%u format %d multisample %d)", (unsigned long)hr, d.Width, d.Height,
               d.Format, d.MultiSampleType);
        goto done;
    }
    char path[MAX_PATH + 40];
    /* (the folders are made by the first screenshot, not at load: a player who never takes one gets no rev1_coop\ in the game folder;
     * the uninstaller removes them only while empty) */
    snprintf(path, sizeof path, "%s", shot_dir);
    char *up = strrchr(path, '\\');
    if (up && up > path) {
        *up = 0;
        CreateDirectoryA(path, NULL);
    }
    CreateDirectoryA(shot_dir, NULL);
    snprintf(path, sizeof path, "%s\\shot%04d_%03lu.bmp", shot_dir, ++shot_serial, (GetTickCount() - t0) / 1000);
    FILE *f = fopen(path, "wb");
    if (f) {
        DWORD row = d.Width * 4, size = row * d.Height;
        BITMAPFILEHEADER fh = {0x4d42, sizeof fh + sizeof(BITMAPINFOHEADER) + size, 0, 0, sizeof fh + sizeof(BITMAPINFOHEADER)};
        BITMAPINFOHEADER ih = {sizeof ih, (LONG)d.Width, -(LONG)d.Height, 1, 32, BI_RGB, size, 0, 0, 0, 0};
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(&ih, sizeof ih, 1, f);
        for (UINT y = 0; y < d.Height; y++)
            fwrite((BYTE *)lr.pBits + y * lr.Pitch, row, 1, f);
        fclose(f);
        r1_log("shot: %s (%ux%u)", path, d.Width, d.Height);
    } else
        r1_log("shot: cannot write %s", path);
    IDirect3DSurface9_UnlockRect(sys);
done:
    if (sys)
        IDirect3DSurface9_Release(sys);
    IDirect3DSurface9_Release(bb);
}

static HRESULT WINAPI hook_Reset(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *pp);

/* ====================================================================== fix026h LAB: one-frame device call trace (console `d3dtrace [frames]`) ======================================================================
 * Why: the split screen's HUD is drawn into each half's viewport and looks stretched (top/bottom: wide, side by side: narrow). To fix it at the right place the calls the GUI makes
 * must be seen: viewports, vertex shader constants, render targets, draws. The vtable slots are patched only when the command is first used; the trace is written to
 * <log>.d3d.txt by the render thread (Present) for the asked number of frames (1..3). Nothing runs unless the command is issued. */
enum { TR_VIEWPORT, TR_VSCONST, TR_RT, TR_DRAW, TR_CLEAR, TR_SCISSOR, TR_VS, TR_PS, TR_TRANSFORM, TR_PSCONST, TR_TEXTURE };
typedef struct { unsigned char type; unsigned char n; unsigned short a; unsigned b, c; float f[8]; } tr_ev;
#define TR_MAX 40000
static tr_ev tr_buf[TR_MAX];
static volatile LONG tr_n, tr_frames_left, tr_hooked;
static IDirect3DDevice9 *tr_dev;
static void *tr_real[16];
typedef HRESULT(WINAPI *f_vp)(IDirect3DDevice9 *, const D3DVIEWPORT9 *);
typedef HRESULT(WINAPI *f_vsc)(IDirect3DDevice9 *, UINT, const float *, UINT);
typedef HRESULT(WINAPI *f_rt)(IDirect3DDevice9 *, DWORD, IDirect3DSurface9 *);
typedef HRESULT(WINAPI *f_clear)(IDirect3DDevice9 *, DWORD, const D3DRECT *, DWORD, D3DCOLOR, float, DWORD);
typedef HRESULT(WINAPI *f_sc)(IDirect3DDevice9 *, const RECT *);
typedef HRESULT(WINAPI *f_dp)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT);
typedef HRESULT(WINAPI *f_dip)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
typedef HRESULT(WINAPI *f_dpup)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, const void *, UINT);
typedef HRESULT(WINAPI *f_dipup)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void *, D3DFORMAT, const void *, UINT);
typedef HRESULT(WINAPI *f_vs)(IDirect3DDevice9 *, void *);
typedef HRESULT(WINAPI *f_tf)(IDirect3DDevice9 *, D3DTRANSFORMSTATETYPE, const D3DMATRIX *);
static tr_ev *tr_get(int type)
{
    if (tr_frames_left <= 0)
        return NULL;
    LONG i = InterlockedIncrement(&tr_n) - 1;
    if (i >= TR_MAX)
        return NULL;
    tr_ev *e = &tr_buf[i];
    memset(e, 0, sizeof *e);
    e->type = (unsigned char)type;
    return e;
}
static HRESULT WINAPI tr_SetViewport(IDirect3DDevice9 *d, const D3DVIEWPORT9 *v)
{
    tr_ev *e = tr_get(TR_VIEWPORT);
    if (e && v) { e->f[0] = (float)v->X; e->f[1] = (float)v->Y; e->f[2] = (float)v->Width; e->f[3] = (float)v->Height; e->f[4] = v->MinZ; e->f[5] = v->MaxZ; }
    return ((f_vp)tr_real[0])(d, v);
}
static HRESULT WINAPI tr_SetVSC(IDirect3DDevice9 *d, UINT s, const float *p, UINT c)
{
    tr_ev *e = s == 10 ? NULL : tr_get(TR_VSCONST);   /* (register 10 is logged by hf_SetVSC with both the original and the sent values) */
    if (e && p) { e->a = (unsigned short)s; e->b = c; for (int i = 0; i < 8 && i < (int)c * 4; i++) e->f[i] = p[i]; }
    return ((f_vsc)tr_real[1])(d, s, p, c);
}
static HRESULT WINAPI tr_SetPSC(IDirect3DDevice9 *d, UINT s, const float *p, UINT c)
{
    tr_ev *e = tr_get(TR_PSCONST);
    if (e && p) { e->a = (unsigned short)s; e->b = c; for (int i = 0; i < 8 && i < (int)c * 4; i++) e->f[i] = p[i]; }
    return ((f_vsc)tr_real[2])(d, s, p, c);
}
static HRESULT WINAPI tr_SetRT(IDirect3DDevice9 *d, DWORD i, IDirect3DSurface9 *s)
{
    tr_ev *e = tr_get(TR_RT);
    if (e) {
        e->a = (unsigned short)i; e->b = (unsigned)(size_t)s;
        D3DSURFACE_DESC sd;
        if (s && SUCCEEDED(IDirect3DSurface9_GetDesc(s, &sd))) { e->f[0] = (float)sd.Width; e->f[1] = (float)sd.Height; e->f[2] = (float)sd.Format; }
    }
    return ((f_rt)tr_real[3])(d, i, s);
}
static HRESULT WINAPI tr_Clear(IDirect3DDevice9 *d, DWORD n, const D3DRECT *r, DWORD fl, D3DCOLOR c, float z, DWORD st)
{
    tr_ev *e = tr_get(TR_CLEAR);
    if (e) { e->b = fl; e->c = c; e->a = (unsigned short)n; if (r && n) { e->f[0] = (float)r->x1; e->f[1] = (float)r->y1; e->f[2] = (float)r->x2; e->f[3] = (float)r->y2; } }
    return ((f_clear)tr_real[4])(d, n, r, fl, c, z, st);
}
static HRESULT WINAPI tr_Scissor(IDirect3DDevice9 *d, const RECT *r)
{
    tr_ev *e = tr_get(TR_SCISSOR);
    if (e && r) { e->f[0] = (float)r->left; e->f[1] = (float)r->top; e->f[2] = (float)r->right; e->f[3] = (float)r->bottom; }
    return ((f_sc)tr_real[5])(d, r);
}
static HRESULT WINAPI tr_DP(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT s, UINT c)
{
    tr_ev *e = tr_get(TR_DRAW);
    if (e) { e->a = 0; e->b = t; e->c = c; }
    return ((f_dp)tr_real[6])(d, t, s, c);
}
static HRESULT WINAPI tr_DIP(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, INT bv, UINT mi, UINT nv, UINT si, UINT pc)
{
    tr_ev *e = tr_get(TR_DRAW);
    if (e) { e->a = 1; e->b = t; e->c = pc; e->f[0] = (float)nv; }
    return ((f_dip)tr_real[7])(d, t, bv, mi, nv, si, pc);
}
static HRESULT WINAPI tr_DPUP(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT c, const void *p, UINT st)
{
    tr_ev *e = tr_get(TR_DRAW);
    if (e) { e->a = 2; e->b = t; e->c = c; e->f[0] = (float)st; if (p && st >= 12) { const float *v = p; e->f[1] = v[0]; e->f[2] = v[1]; e->f[3] = v[2]; } }
    return ((f_dpup)tr_real[8])(d, t, c, p, st);
}
static HRESULT WINAPI tr_DIPUP(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT mi, UINT nv, UINT pc, const void *ix, D3DFORMAT ixf, const void *vd, UINT st)
{
    tr_ev *e = tr_get(TR_DRAW);
    if (e) { e->a = 3; e->b = t; e->c = pc; e->f[0] = (float)st; if (vd && st >= 12) { const float *v = vd; e->f[1] = v[0]; e->f[2] = v[1]; e->f[3] = v[2]; } }
    return ((f_dipup)tr_real[9])(d, t, mi, nv, pc, ix, ixf, vd, st);
}
static HRESULT WINAPI tr_SetVS(IDirect3DDevice9 *d, void *s)
{
    tr_ev *e = tr_get(TR_VS);
    if (e) e->b = (unsigned)(size_t)s;
    return ((f_vs)tr_real[10])(d, s);
}
static HRESULT WINAPI tr_SetPS(IDirect3DDevice9 *d, void *s)
{
    tr_ev *e = tr_get(TR_PS);
    if (e) e->b = (unsigned)(size_t)s;
    return ((f_vs)tr_real[11])(d, s);
}
typedef HRESULT(WINAPI *f_tex)(IDirect3DDevice9 *, DWORD, IDirect3DBaseTexture9 *);
static HRESULT WINAPI tr_SetTexture(IDirect3DDevice9 *d, DWORD stage, IDirect3DBaseTexture9 *t)
{
    tr_ev *e = tr_get(TR_TEXTURE);
    if (e) {
        e->a = (unsigned short)stage; e->b = (unsigned)(size_t)t;
        if (t && IDirect3DBaseTexture9_GetType(t) == D3DRTYPE_TEXTURE) {
            D3DSURFACE_DESC sd;
            if (SUCCEEDED(IDirect3DTexture9_GetLevelDesc((IDirect3DTexture9 *)t, 0, &sd))) { e->f[0] = (float)sd.Width; e->f[1] = (float)sd.Height; e->f[2] = (float)sd.Format; e->f[3] = (float)IDirect3DBaseTexture9_GetLevelCount(t); }
        }
    }
    return ((f_tex)tr_real[13])(d, stage, t);
}
static HRESULT WINAPI tr_SetTransform(IDirect3DDevice9 *d, D3DTRANSFORMSTATETYPE t, const D3DMATRIX *m)
{
    tr_ev *e = tr_get(TR_TRANSFORM);
    if (e && m) { e->a = (unsigned short)t; for (int i = 0; i < 8; i++) e->f[i] = ((const float *)m)[i]; }
    return ((f_tf)tr_real[12])(d, t, m);
}
static void tr_hook_all(IDirect3DDevice9 *dev)
{
    if (InterlockedExchange(&tr_hooked, 1))
        return;
    static const struct { int slot; void *fn; } tab[] = {{47, tr_SetViewport}, {94, tr_SetVSC}, {109, tr_SetPSC}, {37, tr_SetRT}, {43, tr_Clear}, {75, tr_Scissor}, {81, tr_DP}, {82, tr_DIP},
                                                          {83, tr_DPUP}, {84, tr_DIPUP}, {92, tr_SetVS}, {107, tr_SetPS}, {44, tr_SetTransform}, {65, tr_SetTexture}};
    for (int i = 0; i < 14; i++)
        tr_real[i] = r1_patch_vtable(dev, tab[i].slot, tab[i].fn);
    r1_log("d3dtrace: %d device slots patched", 14);
}
void d3d_trace_request(int frames)
{
    if (!tr_dev) { r1_log("d3dtrace: no device yet"); return; }
    tr_hook_all(tr_dev);
    InterlockedExchange(&tr_n, 0);
    InterlockedExchange(&tr_frames_left, frames < 1 ? 1 : frames > 3 ? 3 : frames);
}
static void tr_flush(void)
{
    static const char *nm[] = {"VIEWPORT", "VSC", "RT", "DRAW", "CLEAR", "SCISSOR", "VS", "PS", "XFORM", "PSC", "TEX"};
    char path[MAX_PATH + 16], lp[MAX_PATH];
    if (!r1_env("REV1_LOG", lp, sizeof lp))
        strcpy(lp, "rev1_coop.log");
    snprintf(path, sizeof path, "%s.d3d.txt", lp);
    FILE *f = fopen(path, "a");
    if (!f)
        return;
    LONG n = tr_n < TR_MAX ? tr_n : TR_MAX;
    fprintf(f, "=== frame trace %ld events (tick %lu)\n", (long)n, (unsigned long)GetTickCount());
    for (LONG i = 0; i < n; i++) {
        tr_ev *e = &tr_buf[i];
        fprintf(f, "%s a=%u b=%08x c=%08x f=%.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g\n", nm[e->type], e->a, e->b, e->c, e->f[0], e->f[1], e->f[2], e->f[3], e->f[4], e->f[5], e->f[6], e->f[7]);
    }
    fclose(f);
    r1_log("d3dtrace: %ld events written to %s", (long)n, path);
}

/* rel029a (queue item 4 of 0.2.8 / B): the second human's OWN low-health cue. The engine draws the damage overlay (uGUI_Damage, blood) and the grey pass for the FIRST human only (its condition
 * drives both); the second human's half showed nothing when he was in danger (the stock greyfix above only stops the first human's grey from covering his half). While the human of viewport 1 is in
 * danger (condition >= 1, the stock low-health limp) and the split shows both halves, this draws, over THAT half only and before Present: a grey wash (alpha blend, takes the colour out of the picture)
 * and a dark red vignette (alpha gradient at the four edges), both growing as his hp falls. It is the mod's own approximation, not the engine's pass (no shader copy of the scene): the HUD of that
 * half sits under the wash. Fixed-function pre-transformed triangles under a captured / re-applied state block. `split p2fx 0|1` (default 1), env REV1_P2FX=0. */
volatile LONG d3d_p2fx_on = 1;
static void *hf_real_vp;   /* (tentative: defined with the hudfit hooks below) */
int split_view_hp(int viewport, float *frac);
int split_view_danger(int viewport);
typedef struct { float x, y, z, rhw; DWORD c; } p2fx_v;
static volatile LONG p2fx_frames, p2fx_fail;
static void p2fx_quad(p2fx_v *v, float x0, float y0, float x1, float y1, DWORD c00, DWORD c10, DWORD c01, DWORD c11)
{
    p2fx_v a[4] = {{x0, y0, 0.0f, 1.0f, c00}, {x1, y0, 0.0f, 1.0f, c10}, {x0, y1, 0.0f, 1.0f, c01}, {x1, y1, 0.0f, 1.0f, c11}};
    v[0] = a[0], v[1] = a[1], v[2] = a[2], v[3] = a[2], v[4] = a[1], v[5] = a[3];
}
/* rel031 B: the stock grey of the first human is ONE constant matrix (diagonal 0.4863, off-diagonal 0.2568, whatever his hp: lab log "stock low-health grey"), applied by a full-viewport pass that reads
 * the scene. The second human's half gets the same matrix by the same kind of pass: the half of the back buffer is copied (StretchRect) into a render-target texture and drawn back over itself
 * with a small pixel shader (compiled at run time by d3dcompiler_47.dll, which every Windows 10 / 11 has; without it, or when any step fails, the old grey wash below stays). */
typedef struct { void **vt; } p2fx_blob;
typedef HRESULT(WINAPI *p2fx_compile_fn)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *, UINT, UINT, p2fx_blob **, p2fx_blob **);
static IDirect3DPixelShader9 *p2fx_ps;
static IDirect3DTexture9 *p2fx_tex;
static UINT p2fx_tw, p2fx_th;
static int p2fx_ps_state;   /* 0 not tried, 1 ready, -1 failed for good */
static volatile LONG p2fx_desat_frames;
void p2fx_release(void)
{
    if (p2fx_tex) { IDirect3DTexture9_Release(p2fx_tex); p2fx_tex = NULL; }
    p2fx_tw = p2fx_th = 0;
}
static int p2fx_make_ps(IDirect3DDevice9 *dev)
{
    if (p2fx_ps_state)
        return p2fx_ps_state > 0;
    p2fx_ps_state = -1;
    static const char src[] = "sampler2D s0 : register(s0); float4 k : register(c0);\n"
                              "float4 main(float2 uv : TEXCOORD0) : COLOR { float3 c = tex2D(s0, uv).rgb; return float4(c * k.x + dot(c, float3(1, 1, 1)) * k.y, 1); }\n";
    HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
    p2fx_compile_fn f = m ? (p2fx_compile_fn)(void *)GetProcAddress(m, "D3DCompile") : NULL;
    p2fx_blob *code = NULL, *err = NULL;
    if (!f || FAILED(f(src, sizeof src - 1, "p2fx", NULL, NULL, "main", "ps_2_0", 0, 0, &code, &err)) || !code) {
        r1_log("p2fx: the grey pass shader could not be compiled (%s): the grey wash is used", f ? "D3DCompile failed" : "d3dcompiler_47.dll not available");
        if (err) ((ULONG(WINAPI *)(void *))err->vt[2])(err);
        return 0;
    }
    void *bytes = ((void *(WINAPI *)(void *))code->vt[3])(code);
    HRESULT hr = IDirect3DDevice9_CreatePixelShader(dev, (const DWORD *)bytes, &p2fx_ps);
    ((ULONG(WINAPI *)(void *))code->vt[2])(code);
    if (err) ((ULONG(WINAPI *)(void *))err->vt[2])(err);
    if (FAILED(hr) || !p2fx_ps) {
        r1_log("p2fx: CreatePixelShader failed (0x%08lx): the grey wash is used", (unsigned long)hr);
        p2fx_ps = NULL;
        return 0;
    }
    p2fx_ps_state = 1;
    r1_log("p2fx: the grey pass shader is ready (ps_2_0, matrix 0.4863 / 0.2568 like the stock pass)");
    return 1;
}
/* 1 = drawn */
static int p2fx_desat(IDirect3DDevice9 *dev, int rx0, int ry0, int rx1, int ry1)
{
    if (!p2fx_make_ps(dev))
        return 0;
    IDirect3DSurface9 *rt0 = NULL;
    D3DSURFACE_DESC ddv;
    if (FAILED(IDirect3DDevice9_GetRenderTarget(dev, 0, &rt0)) || !rt0)
        return 0;
    IDirect3DSurface9_GetDesc(rt0, &ddv);
    IDirect3DSurface9_Release(rt0);
    D3DSURFACE_DESC *dd = &ddv;
    float x0 = (float)rx0, y0 = (float)ry0, x1 = (float)rx1, y1 = (float)ry1;
    if (!p2fx_tex || p2fx_tw != dd->Width || p2fx_th != dd->Height) {
        p2fx_release();
        if (FAILED(IDirect3DDevice9_CreateTexture(dev, dd->Width, dd->Height, 1, D3DUSAGE_RENDERTARGET, dd->Format, D3DPOOL_DEFAULT, &p2fx_tex, NULL)) || !p2fx_tex) {
            p2fx_tex = NULL;
            return 0;
        }
        p2fx_tw = dd->Width, p2fx_th = dd->Height;
    }
    IDirect3DSurface9 *bb = NULL, *ts = NULL;
    int ok = 0;
    if (SUCCEEDED(IDirect3DDevice9_GetRenderTarget(dev, 0, &bb)) && bb && SUCCEEDED(IDirect3DTexture9_GetSurfaceLevel(p2fx_tex, 0, &ts)) && ts) {
        RECT r = {(LONG)x0, (LONG)y0, (LONG)x1, (LONG)y1};
        if (SUCCEEDED(IDirect3DDevice9_StretchRect(dev, bb, &r, ts, &r, D3DTEXF_NONE)))
            ok = 1;
    }
    if (ts) IDirect3DSurface9_Release(ts);
    if (bb) IDirect3DSurface9_Release(bb);
    if (!ok)
        return 0;
    IDirect3DStateBlock9 *sb = NULL;
    if (FAILED(IDirect3DDevice9_CreateStateBlock(dev, D3DSBT_ALL, &sb)) || !sb)
        return 0;
    IDirect3DStateBlock9_Capture(sb);
    D3DVIEWPORT9 vp = {0, 0, dd->Width, dd->Height, 0.0f, 1.0f};
    ((HRESULT(WINAPI *)(IDirect3DDevice9 *, const D3DVIEWPORT9 *))hf_real_vp)(dev, &vp);
    struct { float x, y, z, rhw, u, v; } q[4];
    float W = (float)dd->Width, H = (float)dd->Height, xs[4] = {x0, x1, x0, x1}, ys[4] = {y0, y0, y1, y1};
    for (int i = 0; i < 4; i++)
        q[i].x = xs[i] - 0.5f, q[i].y = ys[i] - 0.5f, q[i].z = 0.0f, q[i].rhw = 1.0f, q[i].u = xs[i] / W, q[i].v = ys[i] / H;
    const float a = 0.4863f, b = (1.0f - a) * 0.5f;
    float k[4] = {a - b, b, 0.0f, 0.0f};
    static int dbg = -1;
    if (dbg < 0) { char e[8]; dbg = r1_env("REV1_P2FX_DBG", e, sizeof e) && e[0] == '1'; }
    if (dbg) k[0] = 1.0f, k[1] = -0.2f;   /* lab: an unmistakable result (darker picture) */
    IDirect3DDevice9_SetVertexShader(dev, NULL);
    IDirect3DDevice9_SetPixelShader(dev, p2fx_ps);
    IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, k, 1);
    IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZRHW | D3DFVF_TEX1);
    IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)p2fx_tex);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_SRGBTEXTURE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZWRITEENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_FOGENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHATESTENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_STENCILENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SCISSORTESTENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_COLORWRITEENABLE, 0xF);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SRGBWRITEENABLE, FALSE);
    HRESULT hr = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, (UINT)sizeof q[0]);
    IDirect3DStateBlock9_Apply(sb);
    IDirect3DStateBlock9_Release(sb);
    if (FAILED(hr))
        return 0;
    InterlockedIncrement(&p2fx_desat_frames);
    return 1;
}
static void p2fx_draw(IDirect3DDevice9 *dev)
{
    float frac = 1.0f;
    if (!d3d_p2fx_on || !hf_real_vp || !split_is_active() || split_view_hp(1, &frac) != 1)
        return;
    IDirect3DSurface9 *bb = NULL;
    D3DSURFACE_DESC dd;
    if (FAILED(IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb)
        return;
    IDirect3DSurface9_GetDesc(bb, &dd);
    IDirect3DSurface9_Release(bb);
    float W = (float)dd.Width, H = (float)dd.Height;
    split_state_t st;
    split_get_state(&st);
    float x0 = 0.0f, y0 = 0.0f, x1 = W, y1 = H;
    if (st.layout == SPLIT_TOP_BOTTOM)
        y0 = H * 0.5f;
    else
        x0 = W * 0.5f;
    if (p2fx_make_ps(dev))
        return;   /* the grey is the in-frame pass (p2fx_inframe, before the half's GUI, so the stock blood stays red on top); this wash is only the fallback without the shader */
    if (split_view_danger(0) == 1)
        return;   /* the stock pass covers both viewports: nothing of ours on top */
    float t = (0.40f - frac) / 0.35f;   /* 0 at 40 % hp, 1 at 5 % and below (the condition starts near 35 %) */
    t = t < 0.25f ? 0.25f : t > 1.0f ? 1.0f : t;
    /* rel031 B: the blood is the STOCK overlay (uGUI_Damage of the second cockpit set follows his own vital value: proven live, notes/release-031-prep.md), so the mod no longer draws its own red
     * vignette (0.2.9 - 0.3.0: both were on top of each other); only the grey part stays, a lighter wash than before so that the picture keeps its contrast like the stock desaturation. */
    DWORD ag = (DWORD)(255.0f * (0.16f + 0.30f * t));
    DWORD grey = (ag << 24) | 0x00909090u;
    p2fx_v v[6];
    p2fx_quad(v, x0, y0, x1, y1, grey, grey, grey, grey);
    IDirect3DStateBlock9 *sb = NULL;
    if (FAILED(IDirect3DDevice9_CreateStateBlock(dev, D3DSBT_ALL, &sb)) || !sb) {
        InterlockedIncrement(&p2fx_fail);
        return;
    }
    IDirect3DStateBlock9_Capture(sb);
    D3DVIEWPORT9 vp = {0, 0, dd.Width, dd.Height, 0.0f, 1.0f};
    ((HRESULT(WINAPI *)(IDirect3DDevice9 *, const D3DVIEWPORT9 *))hf_real_vp)(dev, &vp);
    IDirect3DDevice9_SetVertexShader(dev, NULL);
    IDirect3DDevice9_SetPixelShader(dev, NULL);
    IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    IDirect3DDevice9_SetTexture(dev, 0, NULL);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_BLENDOP, D3DBLENDOP_ADD);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZWRITEENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_FOGENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHATESTENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_STENCILENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SCISSORTESTENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_COLORWRITEENABLE, 0xF);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SRGBWRITEENABLE, FALSE);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    IDirect3DDevice9_SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    IDirect3DDevice9_SetTextureStageState(dev, 1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    HRESULT hr = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, 2, v, (UINT)sizeof(p2fx_v));
    IDirect3DStateBlock9_Apply(sb);
    IDirect3DStateBlock9_Release(sb);
    if (FAILED(hr))
        InterlockedIncrement(&p2fx_fail);
    if (InterlockedIncrement(&p2fx_frames) == 1)
        r1_log("p2fx: the second human is in danger (hp %.0f %%): own grey wash over his half (the blood is the stock overlay) (layout %s, half %.0f,%.0f - %.0f,%.0f of %.0fx%.0f)", (double)(frac * 100.0f), st.layout == SPLIT_TOP_BOTTOM ? "top/bottom" : "side by side",
               (double)x0, (double)y0, (double)x1, (double)y1, (double)W, (double)H);
}
void d3d_p2fx_stats(char *out, int size)
{
    snprintf(out, (size_t)size, "p2fx: %s, frames drawn %ld, failures %ld", d3d_p2fx_on ? "ON" : "off", (long)p2fx_frames, (long)p2fx_fail);
}

static HRESULT WINAPI hook_Present(IDirect3DDevice9 *dev, const RECT *s, const RECT *d, HWND w, const RGNDATA *r)
{
    unsigned n = ++frames;
    if (tr_frames_left > 0) {   /* fix026h trace: this Present ends a traced frame */
        if (InterlockedDecrement(&tr_frames_left) == 0)
            tr_flush();
    }
    LONG tn = InterlockedExchange(&devreset_test_pending, 0);
    if (tn > 0) {   /* `devreset <n>` (test): a Reset on this (render) thread with n injected lost answers */
        D3DPRESENT_PARAMETERS tp = dr_pp;
        devreset_inject = tn;
        HRESULT th = hook_Reset(dev, &tp);
        r1_log("devreset test: %ld injected lost answers, Reset returned 0x%08lx, %ld injections left", (long)tn, (unsigned long)th, (long)devreset_inject);
        devreset_inject = 0;
    }
    if (n == 1) {
        char st[160];
        r1_text_state(st, sizeof st);
        r1_log("first Present (the game renders): %s", st);
        r1_iat_check("first Present");
        lt_install();
        probe_install();
    }
    p2fx_draw(dev);      /* rel029a: the second human's own low-health cue (before the screenshots: they show it) */
    menu_present(dev);   /* the co-op lobby / title hint (nothing happens unless the menu module published a scene); BEFORE the screenshots so that they show it */
    /* F11: only while the game window is really in front (never reacts to keys meant for another window) */
    static int f11_was;
    HWND gw = testmode_window();
    int f11 = (GetAsyncKeyState(VK_F11) & 0x8000) && gw && GetForegroundWindow() == gw;
    if (f11 && !f11_was)
        shot_asked = 1;
    f11_was = f11;
    if (shot_asked && InterlockedExchange(&shot_asked, 0))
        save_frame(dev);
    if (shot_next < shot_count && GetTickCount() - t0 >= (DWORD)shot_secs[shot_next] * 1000) {
        shot_next++;
        save_frame(dev);
    }
    return real_Present(dev, s, d, w, r);
}

static void log_pp(const char *what, const D3DPRESENT_PARAMETERS *pp)
{
    if (!pp)
        return;
    r1_log("%s: %ux%u fmt=%d buffers=%u msaa=%d/%lu swap=%d hwnd=%p windowed=%d depth=%d/%d flags=0x%lx refresh=%u interval=0x%x thread %lu", what, pp->BackBufferWidth,
           pp->BackBufferHeight, pp->BackBufferFormat, pp->BackBufferCount, pp->MultiSampleType, pp->MultiSampleQuality, pp->SwapEffect, (void *)pp->hDeviceWindow, pp->Windowed,
           pp->EnableAutoDepthStencil, pp->AutoDepthStencilFormat, pp->Flags, pp->FullScreen_RefreshRateInHz, pp->PresentationInterval, GetCurrentThreadId());
}

/* device-lost recovery (devreset.h): the game shows a fatal error box at the first lost Reset, so the wait is here */
#define DEVRESET_BUDGET_MS 20000u
#define DEVRESET_POLL_MS   100u
struct devreset_ctx {
    IDirect3DDevice9 *dev;
    D3DPRESENT_PARAMETERS *pp;
};
static long devreset_coop(void *c) { return (long)IDirect3DDevice9_TestCooperativeLevel(((struct devreset_ctx *)c)->dev); }
static long devreset_reset(void *c)
{
    struct devreset_ctx *x = c;
    return (long)do_reset(x->dev, x->pp);
}
static void devreset_sleep(void *c, unsigned ms) { (void)c; Sleep(ms); }
static unsigned devreset_now(void *c) { (void)c; return (unsigned)GetTickCount(); }

static HRESULT WINAPI hook_Reset(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *pp)
{
    log_pp("device Reset asked", pp);
    menu_before_reset();
    if (testmode_force_windowed() && pp) {
        pp->Windowed = TRUE;                   /* a test instance never goes exclusive full screen; windowed needs refresh 0 */
        pp->FullScreen_RefreshRateInHz = 0;
    }
    if (pp)
        dr_pp = *pp;
    p2fx_release();   /* rel031: the grey pass's render-target texture goes before the Reset */
    HRESULT hr = do_reset(dev, pp);
    r1_log("device Reset %ux%u windowed=%d -> hr=0x%08lx", pp ? pp->BackBufferWidth : 0, pp ? pp->BackBufferHeight : 0, pp ? pp->Windowed : -1,
           (unsigned long)hr);
    if (devreset_is_lost((long)hr)) {
        struct devreset_ctx x = {dev, pp};
        unsigned tries = 0;
        r1_log("device lost on Reset (hr=0x%08lx): waiting up to %u s for TestCooperativeLevel, then Reset again", (unsigned long)hr,
               DEVRESET_BUDGET_MS / 1000u);
        hr = (HRESULT)devreset_wait((long)hr, devreset_coop, devreset_reset, devreset_sleep, devreset_now, &x,
                                    DEVRESET_BUDGET_MS, DEVRESET_POLL_MS, &tries);
        r1_log("device Reset after the wait: %u more Reset call(s) -> hr=0x%08lx%s", tries, (unsigned long)hr,
               devreset_is_lost((long)hr) ? " (still lost: the game will show its error)" : " (no longer lost: returned to the game)");
    }
    return hr;
}


/* ====================================================================== fix026h: the HUD of a split half keeps its proportions ======================================================================
 * Cause of the "stretched" HUD (live trace 2026-11-22, notes\split-hud-stretch.md): every GUI unit (cockpit weapon box and numbers, minimap, objective and help text,
 * messages) is drawn in the viewport pass of its half with the GUI projection constant (vertex shader register 10: x = 2 / screenW, y = -2 / screenH, then the offset -1 / +1)
 * that maps the WHOLE 16:9 screen onto the current D3D viewport. A half is 2:1 wide (top / bottom) or 1:2 tall (side by side), so the whole GUI is squeezed to half its height or
 * half its width: wide, flat boxes and text on top / bottom, narrow tall ones side by side. The world is not affected (the engine sets each camera's aspect from its rect).
 * Fix: while the split runs and the current viewport is not the GUI's aspect, the two scales and the two offsets of that constant are multiplied by the same factors per axis
 * (Ax = screenW * k / vpW, Ay = screenH * k / vpH, k = the largest uniform scale that fits): the 16:9 HUD is drawn in a centred 16:9 box of the half (centre of the half = centre
 * of the GUI, so the reticle stays in the middle of each view). Whole view (pause, cutscene, solo) is never touched: the aspects are equal there.
 * Switch: console `split hudfit 0|1` (default 1), env REV1_HUDFIT=0 at start. The device slots SetViewport (47) and SetVertexShaderConstantF (94) are patched once at device creation. */
volatile LONG d3d_hudfit_on = 1;
static volatile LONG hf_fixed;     /* constants changed so far (status) */
static D3DVIEWPORT9 hf_vp;
static volatile LONG hf_have;
static float hf_gui_w, hf_gui_h;   /* the whole screen's GUI size seen last in a GUI projection (2 / x scale, -2 / y scale) */
static void *hf_real_vp, *hf_real_vsc;
int split_is_active(void);
int scan1_view_open(void);
/* rel027z (owner img 8 / 9: the scan view of a half has the filtered world in strips above / below the scanner frame): while the scanner GUI is open, the part of the current viewport outside the centred
 * 16:9 box of the HUD fit is cleared to black once per frame, at the first GUI draw of the viewport of the scanning human (viewport 0: the own human's, also the second human's while he scans in his half).
 * `split scanbars 0|1` (default 1) */
volatile LONG d3d_scanbars_on = 1;
static unsigned hf_bars_frame, hf_bars_key;
static volatile LONG hf_bars_n;
static void hf_scanbars(IDirect3DDevice9 *d, float bw, float bh)
{
    unsigned vi = 0xFFFFFFFFu;
    if (!d3d_scanbars_on || !r1_safe_read((void *)(size_t)0x116C3E4u, &vi, 4) || vi != 0 || !scan1_view_open())
        return;
    unsigned key = hf_vp.X | (hf_vp.Y << 16) | 0x80000000u;
    if (hf_bars_frame == frames && hf_bars_key == key)
        return;
    hf_bars_frame = frames, hf_bars_key = key;
    int ox = (int)((hf_vp.Width - bw) * 0.5f), oy = (int)((hf_vp.Height - bh) * 0.5f), n = 0;
    D3DRECT r[4];
    if (oy > 1) {
        r[n].x1 = (LONG)hf_vp.X, r[n].y1 = (LONG)hf_vp.Y, r[n].x2 = (LONG)(hf_vp.X + hf_vp.Width), r[n].y2 = (LONG)(hf_vp.Y + oy), n++;
        r[n].x1 = (LONG)hf_vp.X, r[n].y1 = (LONG)(hf_vp.Y + hf_vp.Height - oy), r[n].x2 = (LONG)(hf_vp.X + hf_vp.Width), r[n].y2 = (LONG)(hf_vp.Y + hf_vp.Height), n++;
    }
    if (ox > 1) {
        r[n].x1 = (LONG)hf_vp.X, r[n].y1 = (LONG)hf_vp.Y, r[n].x2 = (LONG)(hf_vp.X + ox), r[n].y2 = (LONG)(hf_vp.Y + hf_vp.Height), n++;
        r[n].x1 = (LONG)(hf_vp.X + hf_vp.Width - ox), r[n].y1 = (LONG)hf_vp.Y, r[n].x2 = (LONG)(hf_vp.X + hf_vp.Width), r[n].y2 = (LONG)(hf_vp.Y + hf_vp.Height), n++;
    }
    if (n) {
        IDirect3DDevice9_Clear(d, (DWORD)n, r, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0);
        if (InterlockedIncrement(&hf_bars_n) <= 4)
            r1_log("hudfit: scan view: %d strip(s) of the viewport (%u,%u %ux%u) outside the %.0fx%.0f box cleared to black", n, (unsigned)hf_vp.X, (unsigned)hf_vp.Y, (unsigned)hf_vp.Width, (unsigned)hf_vp.Height, (double)bw, (double)bh);
    }
}
/* rel027h: the whole screen's size as the engine holds it (screen object [0x11E1B9C], ints at +0xB8 / +0xBC): the GUI space of every GUI unit is exactly that size, whatever the aspect */
static int hf_screen(float *w, float *h)
{
    unsigned p = 0, a = 0, b = 0;
    if (!r1_safe_read((void *)(size_t)0x11E1B9Cu, &p, 4) || !p || !r1_safe_read((void *)(size_t)(p + 0xB8u), &a, 4) || !r1_safe_read((void *)(size_t)(p + 0xBCu), &b, 4))
        return 0;
    if (a < 64 || b < 64 || a > 16384 || b > 16384)
        return 0;
    *w = (float)a, *h = (float)b;
    return 1;
}
static HRESULT WINAPI hf_SetViewport(IDirect3DDevice9 *d, const D3DVIEWPORT9 *v)
{
    if (v) {
        hf_vp = *v;
        hf_have = 1;
    }
    return ((HRESULT(WINAPI *)(IDirect3DDevice9 *, const D3DVIEWPORT9 *))hf_real_vp)(d, v);
}
/* rel028b (issue #3 items 4, lab 2026-11-30, d3dtrace of a P1-in-danger frame vs a normal one): the low-health GREY is one extra full-viewport colour pass the engine draws in EVERY viewport while
 * the first (own) human is in danger: pixel shader constants c1..c4 = a desaturation matrix (diagonal a, off-diagonal (1-a)/2, a = 0.4863 at hp ~330 of 1000), set by SetPixelShaderConstantF(1, 4).
 * The second human's half turned grey with him healthy. In a viewport whose human (the target of that viewport's camera manager) is NOT in danger (unit +0xF04 condition 0) the matrix is sent as the identity.
 * Not changed: a viewport whose human IS in danger (the stock grey stays), and the second human's own danger (the engine draws no grey pass for him: not made here). `split greyfix 0|1` (default 1). */
volatile LONG d3d_greyfix_on = 1;
static void *hf_real_psc;
static volatile LONG hf_grey_fixed;
int split_view_danger(int viewport);
static HRESULT WINAPI hf_SetPSC(IDirect3DDevice9 *d, UINT s, const float *p, UINT c)
{
    float f[16];
    if (s == 1 && c == 4 && p && d3d_greyfix_on && hf_have && split_is_active()) {
        float dg = p[0], of = p[1], sw = 0.0f, sh = 0.0f;
        int grey = dg > 0.05f && dg < 0.999f && of > 0.0005f && fabsf(p[5] - dg) < 0.003f && fabsf(p[10] - dg) < 0.003f && fabsf(p[2] - of) < 0.003f && fabsf(p[4] - of) < 0.003f && fabsf(p[6] - of) < 0.003f &&
                   fabsf(p[8] - of) < 0.003f && fabsf(p[9] - of) < 0.003f && fabsf(p[3]) < 0.001f && fabsf(p[7]) < 0.001f && fabsf(p[11]) < 0.001f && fabsf(dg + 2.0f * of - 1.0f) < 0.02f;
        if (grey && hf_screen(&sw, &sh)) {
            float vw = (float)hf_vp.Width, vh = (float)hf_vp.Height;
            int vk = -1;
            if (fabsf(vw - sw) < 2.0f && fabsf(vh - sh * 0.5f) < 2.0f)
                vk = (float)hf_vp.Y * 2.0f >= sh ? 1 : 0;
            else if (fabsf(vw - sw * 0.5f) < 2.0f && fabsf(vh - sh) < 2.0f)
                vk = (float)hf_vp.X * 2.0f >= sw ? 1 : 0;
            if (vk >= 0 && split_view_danger(vk) == 0) {
                memcpy(f, p, sizeof f);
                f[0] = f[5] = f[10] = 1.0f;
                f[1] = f[2] = f[4] = f[6] = f[8] = f[9] = 0.0f;
                if (InterlockedIncrement(&hf_grey_fixed) <= 3)
                    r1_log("hudfit: low-health grey pass of viewport %d (%.0f,%.0f %.0fx%.0f) sent as the identity: its human is not in danger", vk, (double)hf_vp.X, (double)hf_vp.Y, (double)vw, (double)vh);
                return ((HRESULT(WINAPI *)(IDirect3DDevice9 *, UINT, const float *, UINT))hf_real_psc)(d, s, f, c);
            }
            if (vk >= 0) {   /* rel031 B (lab calibration): the stock grey strength against the human's hp, a line whenever it moved by 0.02 */
                static float last_dg = -1.0f;
                static volatile LONG nlog;
                float fr = 1.0f;
                split_view_hp(vk, &fr);
                if (fabsf(dg - last_dg) > 0.02f && InterlockedIncrement(&nlog) <= 40) {
                    last_dg = dg;
                    r1_log("hudfit: stock low-health grey of viewport %d: diagonal %.4f, off-diagonal %.4f (his hp %.0f %%)", vk, (double)dg, (double)of, (double)(fr * 100.0f));
                }
            }
        }
    }
    return ((HRESULT(WINAPI *)(IDirect3DDevice9 *, UINT, const float *, UINT))hf_real_psc)(d, s, p, c);
}
/* rel031 B: the second human's grey, done where the stock does it for the first one: in his viewport, after the world and before the first GUI draw (so the blood overlay stays red on top of the grey). Once per frame. */
static unsigned p2fx_done_frame;
static void p2fx_inframe(IDirect3DDevice9 *d)
{
    unsigned fr = frames;
    float frac = 1.0f, sw = 0.0f, sh = 0.0f;
    if (!d3d_p2fx_on || !hf_have || p2fx_done_frame == fr || !split_is_active() || !hf_screen(&sw, &sh) || !p2fx_make_ps(d))
        return;
    float vw = (float)hf_vp.Width, vh = (float)hf_vp.Height;
    int second = (fabsf(vw - sw) < 2.0f && fabsf(vh - sh * 0.5f) < 2.0f && (float)hf_vp.Y * 2.0f >= sh) || (fabsf(vw - sw * 0.5f) < 2.0f && fabsf(vh - sh) < 2.0f && (float)hf_vp.X * 2.0f >= sw);
    if (!second || split_view_hp(1, &frac) != 1 || split_view_danger(0) == 1)
        return;
    p2fx_done_frame = fr;
    if (p2fx_desat(d, (int)hf_vp.X, (int)hf_vp.Y, (int)(hf_vp.X + hf_vp.Width), (int)(hf_vp.Y + hf_vp.Height))) {
        if (InterlockedIncrement(&p2fx_frames) == 1)
            r1_log("p2fx: the second human is in danger (hp %.0f %%): the stock grey matrix over his half by an own pass before his GUI (the blood is the stock overlay), half %u,%u %ux%u", (double)(frac * 100.0f), (unsigned)hf_vp.X, (unsigned)hf_vp.Y, (unsigned)hf_vp.Width,
                   (unsigned)hf_vp.Height);
    } else
        InterlockedIncrement(&p2fx_fail);
}
/* rel031 blood (owner 2026-12-04: the stock blood is a 16:9 box in the middle of a half): the last GUI projection constant (register 10) as the engine set it and as it was sent, and the DrawPrimitive hook
 * that tells the draws apart (discovery: console `split guidraw N` logs N GUI draws of the next frame: viewport, texture, shaders, the quad's vertices when the buffer can be read). */
static float hf_o10[4], hf_s10[4];
static volatile LONG hf_g10;          /* 1 = the last register 10 was a GUI projection of a split half, 2 = a GUI projection that was not changed */
static void *hf_real_dp;
static volatile LONG gd_left;
/* rel031 (owner 2026-12-04: the stock blood is a 16:9 box in the middle of a half and does not reach its edges): a GUI quad that covers the WHOLE GUI space (the engine's own full-screen overlays: the damage
 * blood / choke, and any other overlay the game builds as a 1280 x 720 rectangle) is drawn with the engine's own projection constant (register 10 as it set it: the GUI space on the WHOLE viewport) instead of
 * the 16:9 box of the HUD fit, so it fills the half (top / bottom or side by side) edge to edge, like the same overlay fills the whole screen of a single player. The quad is told by its vertices (the vertex
 * buffer of the draw is read: the quad is the rectangle +-640 x +-360 around the origin, the transform to the screen is the shaders'): 4 vertices of a strip, spanning at least 1270 x 710 units.
 * Only while the split is on and the last register 10 was a half's GUI projection (hf_g10 == 1): nothing changes for a single screen. `split guifull 0|1` (default 1), env REV1_GUIFULL=0. */
volatile LONG d3d_guifull_on = 1;
static volatile LONG gf_n, gf_scanned;
static int gf_is_full_quad(IDirect3DDevice9 *d, UINT st)
{
    IDirect3DVertexBuffer9 *vb = NULL;
    UINT off = 0, stride = 0;
    int full = 0;
    if (FAILED(IDirect3DDevice9_GetStreamSource(d, 0, &vb, &off, &stride)) || !vb)
        return 0;
    if (stride >= 12 && stride <= 64) {
        void *pv = NULL;
        if (SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb, off + st * stride, stride * 4, &pv, D3DLOCK_READONLY)) && pv) {
            float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
            for (int i = 0; i < 4; i++) {
                float v[2];
                memcpy(v, (const char *)pv + (size_t)i * stride, 8);
                if (v[0] < x0) x0 = v[0];
                if (v[0] > x1) x1 = v[0];
                if (v[1] < y0) y0 = v[1];
                if (v[1] > y1) y1 = v[1];
            }
            IDirect3DVertexBuffer9_Unlock(vb);
            full = (x1 - x0) >= 1270.0f && (x1 - x0) <= 1290.0f && (y1 - y0) >= 710.0f && (y1 - y0) <= 730.0f;
        }
    }
    IDirect3DVertexBuffer9_Release(vb);
    return full;
}
static HRESULT WINAPI hf_DP(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT st, UINT c)
{
    if (d3d_guifull_on && hf_g10 == 1 && hf_real_vsc && t == D3DPT_TRIANGLESTRIP && c == 2 && hf_have) {
        InterlockedIncrement(&gf_scanned);
        if (gf_is_full_quad(d, st)) {
            typedef HRESULT(WINAPI * vsc_fn)(IDirect3DDevice9 *, UINT, const float *, UINT);
            ((vsc_fn)hf_real_vsc)(d, 10, hf_o10, 1);
            HRESULT r = ((HRESULT(WINAPI *)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT))hf_real_dp)(d, t, st, c);
            ((vsc_fn)hf_real_vsc)(d, 10, hf_s10, 1);
            if (InterlockedIncrement(&gf_n) <= 6)
                r1_log("guifull: a full-screen GUI quad of viewport %u,%u %ux%u drawn on the whole viewport (register 10 %.5f %.5f %.3f %.3f instead of the box's %.5f %.5f %.3f %.3f) #%ld", (unsigned)hf_vp.X, (unsigned)hf_vp.Y,
                       (unsigned)hf_vp.Width, (unsigned)hf_vp.Height, (double)hf_o10[0], (double)hf_o10[1], (double)hf_o10[2], (double)hf_o10[3], (double)hf_s10[0], (double)hf_s10[1], (double)hf_s10[2], (double)hf_s10[3], (long)gf_n);
            return r;
        }
    }
    if (gd_left > 0 && hf_have && hf_g10 != 0 && InterlockedDecrement(&gd_left) >= 0) {   /* only the draws of a half's GUI pass */
        IDirect3DVertexBuffer9 *vb = NULL;
        UINT off = 0, stride = 0;
        float v[4][3] = {{0}};
        int lk = -1;
        if (SUCCEEDED(IDirect3DDevice9_GetStreamSource(d, 0, &vb, &off, &stride)) && vb) {
            void *pv = NULL;
            if (stride >= 12 && stride <= 64 && SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb, off + st * stride, stride * 4, &pv, D3DLOCK_READONLY)) && pv) {
                for (int i = 0; i < 4; i++)
                    memcpy(v[i], (const char *)pv + (size_t)i * stride, 12);
                IDirect3DVertexBuffer9_Unlock(vb);
                lk = 1;
            } else
                lk = 0;
            IDirect3DVertexBuffer9_Release(vb);
        }
        IDirect3DBaseTexture9 *bt = NULL;
        unsigned tw = 0, th = 0;
        IDirect3DDevice9_GetTexture(d, 0, &bt);
        if (bt && IDirect3DBaseTexture9_GetType(bt) == D3DRTYPE_TEXTURE) {
            D3DSURFACE_DESC sd;
            if (SUCCEEDED(IDirect3DTexture9_GetLevelDesc((IDirect3DTexture9 *)bt, 0, &sd)))
                tw = sd.Width, th = sd.Height;
        }
        if (bt)
            IDirect3DBaseTexture9_Release(bt);
        IDirect3DPixelShader9 *ps = NULL;
        IDirect3DVertexShader9 *vs = NULL;
        IDirect3DDevice9_GetPixelShader(d, &ps);
        IDirect3DDevice9_GetVertexShader(d, &vs);
        DWORD ab = 0, sb = 0, db = 0;
        IDirect3DDevice9_GetRenderState(d, D3DRS_ALPHABLENDENABLE, &ab);
        IDirect3DDevice9_GetRenderState(d, D3DRS_SRCBLEND, &sb);
        IDirect3DDevice9_GetRenderState(d, D3DRS_DESTBLEND, &db);
        r1_log("guidraw: vp %u,%u %ux%u prim %d start %u cnt %u stride %u tex %ux%u ps %p vs %p blend %lu/%lu/%lu g10=%ld reg10 %.5f %.5f %.3f %.3f -> %.5f %.5f %.3f %.3f vb(%d) %.1f,%.1f,%.1f | %.1f,%.1f,%.1f | %.1f,%.1f,%.1f | %.1f,%.1f,%.1f",
               (unsigned)hf_vp.X, (unsigned)hf_vp.Y, (unsigned)hf_vp.Width, (unsigned)hf_vp.Height, (int)t, st, c, stride, tw, th, (void *)ps, (void *)vs, (unsigned long)ab, (unsigned long)sb, (unsigned long)db, (long)hf_g10,
               (double)hf_o10[0], (double)hf_o10[1], (double)hf_o10[2], (double)hf_o10[3], (double)hf_s10[0], (double)hf_s10[1], (double)hf_s10[2], (double)hf_s10[3], lk, (double)v[0][0], (double)v[0][1], (double)v[0][2], (double)v[1][0],
               (double)v[1][1], (double)v[1][2], (double)v[2][0], (double)v[2][1], (double)v[2][2], (double)v[3][0], (double)v[3][1], (double)v[3][2]);
        if (ps)
            IDirect3DPixelShader9_Release(ps);
        if (vs)
            IDirect3DVertexShader9_Release(vs);
    }
    return ((HRESULT(WINAPI *)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT))hf_real_dp)(d, t, st, c);
}
void d3d_guidraw_request(int n)
{
    InterlockedExchange(&gd_left, n < 0 ? 0 : n > 3000 ? 3000 : n);
}
static HRESULT WINAPI hf_SetVSC(IDirect3DDevice9 *d, UINT s, const float *p, UINT c)
{
    float f[4];
    if (tr_frames_left > 0 && s == 10) {   /* lab trace (d3dtrace): what the device really gets for register 10: original in f[0..3], sent in f[4..7], n = 1 when changed */
        tr_ev *e = tr_get(TR_VSCONST);
        if (e && p) {
            e->a = (unsigned short)s;
            e->b = c;
            for (int i = 0; i < 4 && i < (int)c * 4; i++)
                e->f[i] = e->f[4 + i] = p[i];
            e->n = 2;
        }
    }
    if (s == 10 && c == 1 && p) {
        memcpy(hf_o10, p, 16);
        memcpy(hf_s10, p, 16);
        hf_g10 = 0;
    }
    if (s == 10 && c == 1 && p && d3d_hudfit_on && hf_have && p[0] > 0.0f && p[1] < 0.0f) {
        float W = 2.0f / p[0], H = -2.0f / p[1], vw = (float)hf_vp.Width, vh = (float)hf_vp.Height;
        float asp = W / H;
        float sw = 0.0f, sh = 0.0f;
        int gui = W >= 320.0f && H >= 180.0f && asp > 1.75f && asp < 1.80f;   /* the whole screen's GUI space (every GUI unit) */
        if (!gui && W >= 320.0f && H >= 180.0f && hf_screen(&sw, &sh) && fabsf(W - sw) < 1.5f && fabsf(H - sh) < 1.5f)
            gui = 1;   /* rel027h: any other aspect (ultrawide, 16:10, 4:3): the GUI space equals the screen's size */
        /* the minimap icons (uMapIcon) are drawn with a projection of the VIEWPORT's pixel space (W = vpW, H = vpH, positions computed with the half's size cell of 0.2.x): the same
         * fit, taken with the whole screen's size remembered from the GUI draws, lands them on the map */
        int icon = !gui && hf_gui_w > 0.0f && fabsf(W - vw) < 1.5f && fabsf(H - vh) < 1.5f;
        if (gui)
            p2fx_inframe(d);
        if (gui) {
            hf_gui_w = W;
            hf_gui_h = H;
        } else if (icon) {
            W = hf_gui_w;
            H = hf_gui_h;
        }
        /* rel027h (owner 2026-11-25, 1920x1080 live trace h27e): the GUI space is the FIXED 1280 x 720 whatever the screen is (register 10 = 0.001563, -0.002778, -1, 1 at 1920x1080 too), so
         * a half of a 1080p screen (1920 x 540) is BIGGER than the GUI space and the old "viewport not bigger than the GUI space" test never passed: the 1080p HUD stayed stretched. The viewport is
         * recognised as a half of the whole screen by the screen object's size instead (top/bottom: w = screen, h = screen / 2; side by side: w = screen / 2, h = screen). */
        float shw = 0.0f, shh = 0.0f;
        int half = hf_screen(&shw, &shh) ? ((fabsf(vw - shw) < 2.0f && fabsf(vh - shh * 0.5f) < 2.0f) || (fabsf(vw - shw * 0.5f) < 2.0f && fabsf(vh - shh) < 2.0f))
                                         : (vw <= W + 1.0f && vh <= H + 1.0f);
        if ((gui || icon) && vw >= 64.0f && vh >= 64.0f && half &&
            (vw * H - vh * W > 0.01f * vw * H || vh * W - vw * H > 0.01f * vw * H) && split_is_active()) {
            float k = vw / W < vh / H ? vw / W : vh / H;
            float ax = W * k / vw, ay = H * k / vh;
            f[0] = p[0] * ax;
            f[1] = p[1] * ay;
            f[2] = p[2] * ax;
            f[3] = p[3] * ay;
            InterlockedIncrement(&hf_fixed);
            memcpy(hf_s10, f, 16);
            hf_g10 = 1;
            if (gui)
                hf_scanbars(d, W * k, H * k);
            if (tr_frames_left > 0) {
                tr_ev *e = tr_get(TR_VSCONST);
                if (e) { e->a = 10; e->b = 1; e->n = 1; for (int i = 0; i < 4; i++) { e->f[i] = p[i]; e->f[4 + i] = f[i]; } }
            }
            return ((HRESULT(WINAPI *)(IDirect3DDevice9 *, UINT, const float *, UINT))hf_real_vsc)(d, s, f, c);
        }
    }
    return ((HRESULT(WINAPI *)(IDirect3DDevice9 *, UINT, const float *, UINT))hf_real_vsc)(d, s, p, c);
}
static void hf_install(IDirect3DDevice9 *dev)
{
    char e[8];
    if (r1_env("REV1_P2FX", e, sizeof e) && e[0] == '0')
        d3d_p2fx_on = 0;
    if (r1_env("REV1_HUDFIT", e, sizeof e) && e[0] == '0')
        d3d_hudfit_on = 0;
    if (r1_env("REV1_GUIFULL", e, sizeof e) && e[0] == '0')
        d3d_guifull_on = 0;
    hf_real_vp = r1_patch_vtable(dev, 47, (void *)hf_SetViewport);
    hf_real_vsc = r1_patch_vtable(dev, 94, (void *)hf_SetVSC);
    hf_real_dp = r1_patch_vtable(dev, 81, (void *)hf_DP);   /* rel031 blood: DrawPrimitive */
    hf_real_psc = r1_patch_vtable(dev, 109, (void *)hf_SetPSC);   /* rel028b: SetPixelShaderConstantF (the low-health grey pass per viewport) */
    r1_log("hudfit: SetPixelShaderConstantF %s (low-health grey per half)", hf_real_psc ? "hooked" : "NOT hooked");
    if (!hf_real_psc)
        d3d_greyfix_on = 0;
    r1_log("hudfit: SetViewport %s, SetVertexShaderConstantF %s, %s", hf_real_vp ? "hooked" : "NOT hooked", hf_real_vsc ? "hooked" : "NOT hooked",
           d3d_hudfit_on ? "on" : "off (REV1_HUDFIT=0)");
    if (!hf_real_vp || !hf_real_vsc)
        d3d_hudfit_on = 0;
}
int d3d_hudfit_is_on(void) { return d3d_hudfit_on != 0; }
void d3d_hudfit_set(int on) { InterlockedExchange(&d3d_hudfit_on, on != 0 && hf_real_vp && hf_real_vsc); }
unsigned d3d_hudfit_count(void) { return (unsigned)hf_fixed; }
void d3d_guifull_stats(char *out, int size) { snprintf(out, (size_t)size, "full-screen GUI quads on the whole half: %s, drawn %ld, quads scanned %ld", d3d_guifull_on ? "ON" : "OFF", (long)gf_n, (long)gf_scanned); }

static HRESULT WINAPI hook_CreateDevice(IDirect3D9 *d3d, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags, D3DPRESENT_PARAMETERS *pp,
                                        IDirect3DDevice9 **out)
{
    UINT use = (UINT)testmode_adapter_pick(d3d, focus, adapter);
    int was_full = pp && !pp->Windowed;
    log_pp("CreateDevice asked", pp);
    if (testmode_force_windowed() && pp) {   /* a test instance never goes exclusive full screen */
        pp->Windowed = TRUE;
        pp->FullScreen_RefreshRateInHz = 0;
    }
    D3DADAPTER_IDENTIFIER9 id;
    memset(&id, 0, sizeof id);
    IDirect3D9_GetAdapterIdentifier(d3d, use, 0, &id);
    r1_log("CreateDevice asked adapter %u, using %u (%s, vendor 0x%04lx device 0x%04lx) %ux%u fmt=%d windowed=%d (was %s) buffers=%u msaa=%d flags=0x%lx", adapter, use,
           id.Description, (unsigned long)id.VendorId, (unsigned long)id.DeviceId, pp ? pp->BackBufferWidth : 0, pp ? pp->BackBufferHeight : 0, pp ? pp->BackBufferFormat : 0, pp ? pp->Windowed : -1,
           was_full ? "full screen" : "windowed", pp ? pp->BackBufferCount : 0, pp ? pp->MultiSampleType : 0, flags);
    if (testmode_need_vendor() && id.VendorId != testmode_need_vendor()) {   /* REV1_VENDOR: never render on another GPU (the owner's discrete card is for his own game) */
        r1_log("CreateDevice ABORT: adapter %u is vendor 0x%04lx, REV1_VENDOR requires 0x%04x: the process ends before any device exists", use, (unsigned long)id.VendorId,
               testmode_need_vendor());
        TerminateProcess(GetCurrentProcess(), 0x5A5A);
        return D3DERR_NOTAVAILABLE;
    }
    HRESULT hr = real_CreateDevice(d3d, use, type, focus, flags, pp, out);
    r1_log("CreateDevice -> hr=0x%08lx", (unsigned long)hr);
    if (FAILED(hr) && use != adapter && !testmode_need_vendor())
        hr = real_CreateDevice(d3d, adapter, type, focus, flags, pp, out);
    if (SUCCEEDED(hr) && out && *out) {
        void *p;
        t0 = GetTickCount();
        tr_dev = *out;
        hf_install(*out);
        if (pp)
            dr_pp = *pp;
        if ((p = r1_patch_vtable(*out, 16, (void *)hook_Reset)))
            real_Reset = (Reset_t)p;
        if ((p = r1_patch_vtable(*out, 17, (void *)hook_Present)))
            real_Present = (Present_t)p;
        if ((p = r1_patch_vtable(*out, 47, (void *)hook_SetViewport)))
            real_SetViewport = (SetViewport_t)p;
    }
    return hr;
}

static IDirect3D9 *WINAPI hook_Direct3DCreate9(UINT sdk)
{
    IDirect3D9 *d3d = real_Direct3DCreate9(sdk);
    r1_log("Direct3DCreate9(%u) -> %p, %u adapters", sdk, (void *)d3d, d3d ? IDirect3D9_GetAdapterCount(d3d) : 0);
    if (d3d) {
        void *p = r1_patch_vtable(d3d, 16, (void *)hook_CreateDevice);
        if (p)
            real_CreateDevice = (CreateDevice_t)p;
        for (UINT i = 0; i < IDirect3D9_GetAdapterCount(d3d) && i < 4; i++) {
            D3DADAPTER_IDENTIFIER9 id;
            memset(&id, 0, sizeof id);
            if (SUCCEEDED(IDirect3D9_GetAdapterIdentifier(d3d, i, 0, &id)))
                r1_log("  adapter %u: %s (vendor 0x%04lx)", i, id.Description, id.VendorId);
        }
    }
    return d3d;
}

void d3d_install(void)
{
    char shots[256];
    t0 = GetTickCount();
    if (!r1_env("REV1_SHOTDIR", shot_dir, sizeof shot_dir)) {
        char exe[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, exe, MAX_PATH);
        char *slash = strrchr(exe, '\\');
        if (n && slash && slash - exe + 24 < MAX_PATH) {
            strcpy(slash + 1, "rev1_coop");
            snprintf(shot_dir, sizeof shot_dir, "%s\\shots", exe);
        }
    }
    if (r1_env("REV1_SHOTS", shots, sizeof shots))
        for (char *t = strtok(shots, ","); t && shot_count < 32; t = strtok(NULL, ","))
            shot_secs[shot_count++] = atoi(t);
    real_Direct3DCreate9 = (Direct3DCreate9_t)r1_patch_iat("d3d9.dll", "Direct3DCreate9", (void *)hook_Direct3DCreate9);
    r1_log("d3d: Direct3DCreate9 import %s, screenshots to %s", real_Direct3DCreate9 ? "hooked" : "NOT hooked", shot_dir);
}
