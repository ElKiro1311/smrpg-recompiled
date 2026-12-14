// (SMRPG) Game functions that the runtime replaces inside lasgame.dll without regenerating the code: this object is
// linked first, with --allow-multiple-definition (Makefile), so its definition wins over the generated one for every
// call, including those inside the same generated file and the indirect jump table.
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"

// runtime/hle/unity_screen.c (lo exporta smrpg-recomp.exe)
extern void rt_unity_screen_size(int32_t *w, int32_t *h);

// main 0x70006b7204 (UnityPlayer, Switch): Unity's screen resolution. In the game: 1280x720, or 1920x1080 depending on
// the operation mode (TV) and the performance mode, through a Unity player setting (+0x1c of the object from
// 0x7000631100). The runtime is always in TV mode: 1920x1080, widened to the aspect ratio of the player's display if
// the "Widescreen" setting asks for it (rt_unity_screen_size). (x0, x1) = (int *width, int *height).
void f_70006b7204(Cpu *c) {
    int32_t *w = (int32_t *)(uintptr_t)c->x[0], *h = (int32_t *)(uintptr_t)c->x[1];
    *w = 1920;
    *h = 1080;
    rt_unity_screen_size(w, h);
}

// main 0x700062f1d0 (UnityPlayer, the Switch screen manager): SetResolution(width, height). The same as the original
// except for two things, so that the game's screen can follow the player's display on the fly (21:9, 16:10...):
//  - the original stores the size clamped to the Switch's (+0xc0 = min(width, 1920), +0xc4 = min(height, 1080): what
//    Screen.width / height read): with 2560x1080 requested on the fly, the scene stayed 1920 wide and the runtime
//    stretched it; here it is stored whole, as at startup (that path doesn't clamp);
//  - the original sets +0xc9 ("a custom resolution was applied") for any size that isn't 1280x720 or 1920x1080, and
//    with it set its mode change handlers no longer do anything; here it isn't set.
// (and without its "Requested resolution ... is not a 16:9 aspect ratio" warning). It is used by the handler of the
// performance mode change notification (0x700062ed24, vtable +0x30), which runtime/hle/unity_screen.c triggers when the
// window's aspect ratio changes.
void f_7000de69c0(Cpu *c);
void f_700057bef0(Cpu *c);
void f_7000237cf0(Cpu *c);
void f_7000256b4c(Cpu *c);
static uint32_t display_mode_now(Cpu *c) {  // (the current display mode entry: +0x30 + index +0x4c * 0xa8, +0x64)
    f_7000de69c0(c);
    uint64_t d = c->x[0];
    return LD32(LD64(d + 0x30) + (uint64_t)((int64_t)(int32_t)LD32(d + 0x4c) * 0xa8) + 0x64);
}
void f_700062f1d0(Cpu *c) {
    uint64_t self = c->x[0], ret = c->x[30];
    uint32_t w = (uint32_t)c->x[1], h = (uint32_t)c->x[2];
    uint32_t mode_before = LD32(self + 0xcc);
    c->x[30] = 0x700062f1fcull;
    uint32_t mode_new = display_mode_now(c);
    bool mode_changed = mode_before != mode_new, size_changed = true;
    c->x[0] = self, c->pc = LD64(LD64(self) + 0xb0), c->x[30] = 0x700062f228ull;  // (the current width)
    rt_dispatch(c);
    if ((uint32_t)c->x[0] == w) {
        c->x[0] = self, c->pc = LD64(LD64(self) + 0xb8), c->x[30] = 0x700062f240ull;  // (the current height)
        rt_dispatch(c);
        size_changed = (uint32_t)c->x[0] != h;
        if (!mode_changed && !size_changed) {
            c->x[0] = 0, c->x[30] = ret;
            return;
        }
    }
    c->x[30] = 0x700062f2bcull;
    f_700057bef0(c);
    uint64_t g = c->x[0];
    c->x[0] = g, c->pc = LD64(LD64(g) + 0x6c0), c->x[30] = 0x700062f2c8ull;
    rt_dispatch(c);
    ST32(self + 0xc0, w);  // (without the clamp to 1920x1080)
    ST32(self + 0xc4, h);
    c->x[30] = 0x700062f2ecull;
    ST32(self + 0xcc, display_mode_now(c));
    ST8(self + 0xc9, 0);  // (never "custom")
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    ST8(self + 0xc8, size_changed);
    ST8(self + 0xd0, mode_changed);
    c->x[30] = 0x700062f344ull;
    f_7000237cf0(c);
    c->x[30] = 0x700062f348ull;
    f_7000256b4c(c);
    c->x[0] = 1, c->x[30] = ret;
    static int logged;
    if (logged++ < 8) fprintf(stderr, "[unity] SetResolution %ux%u (no cropping)\n", w, h);
}

// ---------------------------------------------------------------- the UI in widescreen
// main 0x7001fdb520 = UnityEngine.UI.CanvasScaler.HandleScaleWithScreenSize (Unity 2021.3's uGUI; names and addresses
// from the IL2CPP dump). It does the same as the original (uGUI's open-source code) with one difference: the screen
// size first goes through rt_unity_ui_scale_screen (runtime/hle/unity_screen.c), which on a screen wider (or taller)
// than 16:9 gives the 16:9 that fits inside. The branch for secondary displays (targetDisplay > 0) isn't here: the
// Switch has one.
//   fields (CanvasScaler): 0x1c m_ReferencePixelsPerUnit, 0x24 m_ReferenceResolution (x, y), 0x2c m_ScreenMatchMode
//   (0 width or height, 1 expand, 2 shrink), 0x30 m_MatchWidthOrHeight, 0x48 m_Canvas, 0x50 m_PrevScaleFactor,
//   0x54 m_PrevReferencePixelsPerUnit.
extern void rt_unity_ui_scale_screen(float *w, float *h);
void f_70022fb850(Cpu *c);  // Canvas.get_renderingDisplaySize: Vector2 en (s0, s1)
void f_70022fb0d0(Cpu *c);  // Canvas.set_scaleFactor(s0)
void f_70022fb170(Cpu *c);  // Canvas.set_referencePixelsPerUnit(s0)

static inline float sreg(Cpu *c, int n) {
    float f;
    memcpy(&f, &c->v[n], 4);
    return f;
}
static inline void set_sreg(Cpu *c, int n, float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    c->v[n] = b;
}
static inline float ldf(uint64_t a) {
    float f;
    memcpy(&f, (const void *)(uintptr_t)a, 4);
    return f;
}
static inline void stf(uint64_t a, float f) { memcpy((void *)(uintptr_t)a, &f, 4); }

// (diagnostics, LARECOMP_LOG_CANVAS=1) the object name of each CanvasScaler the first time it is scaled:
// UnityEngine.Object.get_name (main 0x700179fc20) returns a System.String (length at +0x10, UTF-16 at +0x14)
void f_700179fc20(Cpu *c);
static void log_canvas(Cpu *c, uint64_t self, float sw, float sh, float scale) {
    static int on = -1;
    static uint64_t seen[256];
    static int nseen;
    if (on < 0) on = getenv("LARECOMP_LOG_CANVAS") != NULL;
    if (!on || nseen >= 256) return;
    for (int i = 0; i < nseen; i++) if (seen[i] == self) return;
    seen[nseen++] = self;
    uint64_t lr = c->x[30];
    c->x[0] = self, c->x[1] = 0, c->x[30] = 0x7001fdb520ull;
    f_700179fc20(c);
    c->x[30] = lr;
    char name[96] = "?";
    uint64_t s = c->x[0];
    if (s) {
        int32_t n = (int32_t)LD32(s + 0x10), k = 0;
        for (int32_t i = 0; i < n && k < 95; i++) {
            uint16_t ch = *(const uint16_t *)(uintptr_t)(s + 0x14 + 2 * (uint64_t)i);
            name[k++] = ch < 128 ? (char)ch : '?';
        }
        name[k] = 0;
    }
    char line[300];  // (a single write, like the runtime's rt_log: the UCRT is the same one, and so is stderr)
    int len = snprintf(line, sizeof line, "[canvas] %s: ref %.0fx%.0f mode %d match %.2f screen %.0fx%.0f scale %.3f\n",
                       name, ldf(self + 0x24), ldf(self + 0x28), (int)LD32(self + 0x2c), ldf(self + 0x30), sw, sh, scale);
    if (len > 0) fwrite(line, 1, (size_t)len < sizeof line ? (size_t)len : sizeof line - 1, stderr);
}

void f_7001fdb520(Cpu *c) {
    uint64_t self = c->x[0], lr = c->x[30];
    uint64_t canvas = LD64(self + 0x48);
    if (!canvas) return;  // (the original would throw a NullReferenceException in the Canvas method)
    c->x[0] = canvas, c->x[1] = 0, c->x[30] = 0x7001fdb568ull;
    f_70022fb850(c);
    float sw = sreg(c, 0), sh = sreg(c, 1);
    float ow = sw, oh = sh;
    rt_unity_ui_scale_screen(&sw, &sh);
    float rx = ldf(self + 0x24), ry = ldf(self + 0x28), scale = 0;
    switch ((int32_t)LD32(self + 0x2c)) {
    case 0: {  // Mathf.Log(x, 2) in double precision, like Math.Log; Mathf.Lerp with t in [0, 1]; 2 raised to the result
        float lw = (float)(log((double)(sw / rx)) / log(2.0)), lh = (float)(log((double)(sh / ry)) / log(2.0));
        float t = ldf(self + 0x30);
        t = t < 0.f ? 0.f : t > 1.f ? 1.f : t;
        scale = exp2f(lw + (lh - lw) * t);
        break;
    }
    case 1: scale = fminf(sw / rx, sh / ry); break;
    case 2: scale = fmaxf(sw / rx, sh / ry); break;
    }
    log_canvas(c, self, ow, oh, scale);
    // SetScaleFactor and SetReferencePixelsPerUnit: only if they change
    if (scale != ldf(self + 0x50)) {
        c->x[0] = LD64(self + 0x48), c->x[1] = 0, c->x[30] = 0x7001fdb754ull;
        set_sreg(c, 0, scale);
        f_70022fb0d0(c);
        stf(self + 0x50, scale);
    }
    float ppu = ldf(self + 0x1c);
    if (ppu != ldf(self + 0x54)) {
        c->x[0] = LD64(self + 0x48), c->x[1] = 0, c->x[30] = 0x7001fdb778ull;
        set_sreg(c, 0, ppu);
        f_70022fb170(c);
        stf(self + 0x54, ppu);
    }
    c->x[30] = lr;
}

// ---------------------------------------------------------------- URP motion vectors
// main 0x7001838ee0 = UniversalRenderer.GetRenderPassInputs(ref RenderingData) (URP 12.1): what the passes in the queue
// ask for (depth, normals, color, motion). With "motion", URP enqueues its MotionVectorRenderPass, which draws
// _MotionVectorTexture (RG16F: the camera's motion, from the depth, and each object's, with its matrices from the
// previous frame). The game never asks for it; the runtime forces it (rt_force_motion_vectors) for the temporal
// upscalers, which need it, along with the depth texture the camera's motion comes from.
// The same as the original (URP's open-source code) in everything else. Fields: UniversalRenderer +0xf8
// m_ActiveRenderPassQueue (List: +0x10 items, +0x18 count), +0x410 m_RenderingMode (1 deferred); ScriptableRenderPass
// +0x10 renderPassEvent, +0xc0 m_Input (1 depth, 2 normals, 4 color, 8 motion).
// Returns RenderPassInputSummary (16 bytes) in x0 (six booleans, bytes 0-5) and x1 (two RenderPassEvent).
extern int rt_force_motion_vectors(void);  // runtime/hle/unity_screen.c
void f_70000c4150(Cpu *c);  // il2cpp: initialize the metadata a method uses (once)
void f_7001838ee0(Cpu *c) {
    uint64_t self = c->x[0];
    if (!(LD8(0x7003cb4bc3ull) & 1)) {  // (the same three as the original, the first time)
        uint64_t lr = c->x[30];
        c->x[0] = LD64(0x7003a547d0ull), c->x[30] = 0x7001838f1cull;
        f_70000c4150(c);
        c->x[0] = LD64(0x7003a56520ull), c->x[30] = 0x7001838f28ull;
        f_70000c4150(c);
        c->x[0] = LD64(0x7003a56528ull), c->x[30] = 0x7001838f34ull;
        f_70000c4150(c);
        ST8(0x7003cb4bc3ull, 1);
        c->x[30] = lr;
    }
    int32_t before_main = (int32_t)LD32(self + 0x410) == 1 ? 210 : 250;  // BeforeRenderingGbuffer / BeforeRenderingOpaques
    bool depth = false, prepass = false, normals = false, color = false, color_created = false, motion = false;
    int32_t normal_at = 250, earliest = 550;  // BeforeRenderingOpaques, BeforeRenderingPostProcessing
    uint64_t list = LD64(self + 0xf8), items = list ? LD64(list + 0x10) : 0;
    int32_t n = list ? (int32_t)LD32(list + 0x18) : 0;
    uint64_t dbuf = LD64(LD64(0x7003a547d0ull));  // (the DBufferRenderPass class)
    for (int32_t i = 0; i < n && items; i++) {
        uint64_t pass = LD64(items + 0x20 + 8 * (uint64_t)i);
        if (!pass) continue;
        uint32_t in = LD32(pass + 0xc0);
        int32_t ev = (int32_t)LD32(pass + 0x10);
        bool nd = in & 1, nn = (in & 2) != 0, nc = (in & 4) != 0, nm = (in & 8) != 0;
        if (dbuf) {  // pass is DBufferRenderPass: its class hierarchy (depth at +0x12c, table at +0xc8)
            uint64_t k = LD64(pass);
            uint8_t kd = LD8(k + 0x12c), dd = LD8(dbuf + 0x12c);
            if (dd && kd >= dd && LD64(LD64(k + 0xc8) + 8 * (uint64_t)dd - 8) == dbuf) color_created = true;
        }
        depth |= nd;
        prepass |= nn || (nd && ev <= before_main);
        normals |= nn;
        color |= nc;
        motion |= nm;
        if (nd && ev < earliest) earliest = ev;
        if ((nn || nd) && ev < normal_at) normal_at = ev;
    }
    if (rt_force_motion_vectors()) motion = depth = true;
    c->x[0] = (uint64_t)depth | (uint64_t)prepass << 8 | (uint64_t)normals << 16 | (uint64_t)color << 24 |
              (uint64_t)color_created << 32 | (uint64_t)motion << 40;
    c->x[1] = (uint64_t)(uint32_t)normal_at | (uint64_t)(uint32_t)earliest << 32;
}

// ---------------------------------------------------------------- screen captures as the background, in widescreen
// The field menus (Menu.StartScreenCapture, coroutine main 0x7001f4dd40) and the minigames (their ScreenCapture) copy
// the whole screen (Screen.width x Screen.height, ReadPixels: 2560x1080 with the screen widened) and set it as the
// background in a RawImage, directly or blurred by GaussianBlur (at half the size, same aspect ratio). That RawImage
// measures 1920x1080 on the canvas, the console's 16:9: in widescreen (the canvas takes up the full width,
// rt_unity_ui_scale_screen) it stayed in the center with the capture squeezed inside it and the canvas's background at
// the sides ("the game shrinks when you open a menu"; measured: horizontal scale 0.75 with correlation 0.988, gray in
// the 320 pixels on each side of 2560x1080).
// main 0x7001e93320 = UnityEngine.UI.RawImage.set_texture: the same as the original (uGUI: if it changes, it stores it
// and marks vertices and material dirty), and then, if the new texture has the aspect ratio of the game's screen and
// the RawImage is a 16:9 box spanning the full height of the canvas (>= 1000 of the 1080 units), its width becomes the
// texture's (RectTransform.SetSizeWithCurrentAnchors, centered: it grows on both sides). With a taller screen (16:10),
// its height. If it later gets another texture, it goes back to its own size.
// (DrawCaptureImage, another capture with its own camera and a 16:9 quad, hasn't been seen in use: only GS.TestFade,
// for testing, and the odd scene FadeWithEffect enable it. Left alone.)
void f_700179f800(Cpu *c);  // UnityEngine.Object.op_Equality
void f_70000c4330(Cpu *c);  // il2cpp: a class's static constructor (once)
void f_70000c4090(Cpu *c);  // il2cpp: the garbage collector's write barrier (field, value)
void f_7001c459f0(Cpu *c);  // Graphic.get_rectTransform
void f_70017a5670(Cpu *c);  // RectTransform.get_rect -> (x, y, width, height) in s0-s3
void f_70017a6f20(Cpu *c);  // RectTransform.SetSizeWithCurrentAnchors(Axis axis, float size)
extern double rt_unity_screen_aspect(void);
static int tex_dim(Cpu *c, uint64_t tex, int slot) {  // Texture.width (vtable +0x188) / height (+0x1a8)
    uint64_t vt = LD64(tex);
    c->x[0] = tex, c->x[1] = LD64(vt + slot + 8), c->pc = LD64(vt + slot), c->x[30] = 0x7001e933f0ull;
    rt_dispatch(c);
    return (int32_t)c->x[0];
}
static void rect_size(Cpu *c, uint64_t rt, int axis, float v) {
    c->x[0] = rt, c->x[1] = (uint32_t)axis, c->x[2] = 0, c->x[30] = 0x7001e933f0ull;
    set_sreg(c, 0, v);
    f_70017a6f20(c);
}
static void capture_image_fit(Cpu *c, uint64_t img, uint64_t tex) {
    static struct { uint64_t img; float w0, h0, w1, h1; } fitted[32];
    static int nfit;
    double ga = rt_unity_screen_aspect(), a169 = 16.0 / 9.0;
    c->x[0] = img, c->x[1] = 0, c->x[30] = 0x7001e933f0ull;
    f_7001c459f0(c);
    uint64_t rt = c->x[0];
    if (!rt || !LD64(rt + 0x10)) return;
    c->x[0] = rt, c->x[1] = 0, c->x[30] = 0x7001e933f0ull;
    f_70017a5670(c);
    float rw = sreg(c, 2), rh = sreg(c, 3);
    int k = -1;
    for (int i = 0; i < nfit; i++) if (fitted[i].img == img) k = i;
    double ta = 0;
    if (tex && LD64(tex + 0x10)) {
        int tw = tex_dim(c, tex, 0x188), th = tex_dim(c, tex, 0x1a8);
        if (tw > 0 && th > 0) ta = (double)tw / th;
    }
    bool wide_screen = fabs(ga - a169) > 0.01 * a169;
    bool screen_tex = ta > 0 && fabs(ta - ga) < 0.02 * ga;
    if (wide_screen && screen_tex) {
        bool box169 = rh > 0 && fabs(rw / rh - a169) < 0.01 * a169;
        if (k < 0 && !(box169 && (ga > a169 ? rh >= 1000 : rw >= 1800))) return;
        if (k >= 0 && (fabsf(rw - fitted[k].w1) > 1 || fabsf(rh - fitted[k].h1) > 1)) return;  // (someone else moved it)
        float w = ga > a169 ? (float)(rh * ta) : rw, h = ga > a169 ? rh : (float)(rw / ta);
        if (k < 0 && nfit < 32) k = nfit++, fitted[k].img = img, fitted[k].w0 = rw, fitted[k].h0 = rh;
        if (k >= 0) fitted[k].w1 = w, fitted[k].h1 = h;
        if (w != rw) rect_size(c, rt, 0, w);
        if (h != rh) rect_size(c, rt, 1, h);
        static int nlog;
        if (nlog++ < 6)
            fprintf(stderr, "[unity] background screenshot: RawImage %.0fx%.0f -> %.0fx%.0f (texture aspect %.3f)\n",
                    rw, rh, w, h, ta);
    } else if (k >= 0) {  // (another texture: back to the previous size, if nobody changed it)
        if (fabsf(rw - fitted[k].w1) <= 1 && fabsf(rh - fitted[k].h1) <= 1) {
            if (fitted[k].w0 != rw) rect_size(c, rt, 0, fitted[k].w0);
            if (fitted[k].h0 != rh) rect_size(c, rt, 1, fitted[k].h0);
        }
        fitted[k] = fitted[--nfit];
    }
}
void f_7001e93320(Cpu *c) {  // RawImage.set_texture(Texture value)
    uint64_t self = c->x[0], value = c->x[1], ret = c->x[30];
    if (!(LD8(0x7003cb7d8full) & 1)) {
        c->x[0] = LD64(0x7003a477b8ull), c->x[30] = 0x7001e9335cull;
        f_70000c4150(c);
        ST8(0x7003cb7d8full, 1);
    }
    uint64_t old = LD64(self + 0xd0);
    uint64_t cls = LD64(LD64(0x7003a477b8ull));  // (UnityEngine.Object: its static constructor)
    if (!LD32(cls + 0xe0)) {
        c->x[0] = cls, c->x[30] = 0x7001e9337cull;
        f_70000c4330(c);
    }
    c->x[0] = old, c->x[1] = value, c->x[2] = 0, c->x[30] = 0x7001e9338cull;
    f_700179f800(c);
    if (c->x[0] & 1) {  // (the same one)
        c->x[30] = ret;
        return;
    }
    ST64(self + 0xd0, value);
    c->x[0] = self + 0xd0, c->x[1] = value, c->x[30] = 0x7001e933b4ull;
    f_70000c4090(c);
    uint64_t vt = LD64(self);  // SetVerticesDirty, SetMaterialDirty (virtuales)
    c->x[0] = self, c->x[1] = LD64(vt + 0x300), c->pc = LD64(vt + 0x2f8), c->x[30] = 0x7001e933c8ull;
    rt_dispatch(c);
    vt = LD64(self);
    c->x[0] = self, c->x[1] = LD64(vt + 0x310), c->pc = LD64(vt + 0x308), c->x[30] = 0x7001e933f0ull;
    rt_dispatch(c);
    capture_image_fit(c, self, value);
    c->x[30] = ret;
}

// ---------------------------------------------------------------- battles at 60 FPS (runtime/hle/battle_rate.c)
// main 0x7001cd0500 = BattleManager.set_frame_rate(int frame_rate), at the start of every battle. The same as the
// original: if it already has a rate, nothing; it saves QualitySettings.vSyncCount (+0x1cc) and
// Application.targetFrameRate (+0x1d0) for reset_frame_rate, sets _frame_rate (+0x1c8) and vSyncCount = 2 for 30 or 1
// for 60. The difference: the rate goes through the runtime (rt_battle_frame_rate: 60, the one the game asks for, one
// logic step per frame), which also keeps the vsync at 60 Hz while it lasts. The class's static fields (so that the
// runtime can see when it ends: _instance at +0x10) come from the object itself: its class (+0x0) and, in it,
// static_fields (+0xb8), the way BattleManager.update reads them.
extern int rt_battle_frame_rate(uint64_t statics, int requested);
void f_7001678140(Cpu *c);  // QualitySettings.get_vSyncCount
void f_7001666000(Cpu *c);  // Application.get_targetFrameRate
void f_7001678180(Cpu *c);  // QualitySettings.set_vSyncCount(int)
void f_7001cd0500(Cpu *c) {
    uint64_t self = c->x[0], ret = c->x[30];
    int requested = (int32_t)c->x[1];
    if (LD32(self + 0x1c8)) return;
    c->x[0] = 0, c->x[30] = 0x7001cd0530ull;
    f_7001678140(c);
    ST32(self + 0x1cc, (uint32_t)c->x[0]);
    c->x[0] = 0, c->x[30] = 0x7001cd053cull;
    f_7001666000(c);
    ST32(self + 0x1d0, (uint32_t)c->x[0]);
    uint64_t klass = LD64(self), statics = klass ? LD64(klass + 0xb8) : 0;
    int rate = rt_battle_frame_rate(statics, requested);
    ST32(self + 0x1c8, (uint32_t)rate);
    if (rate == 30 || rate == 60) {
        c->x[0] = rate == 30 ? 2 : 1, c->x[1] = 0, c->x[30] = 0x7001cd0568ull;
        f_7001678180(c);
    }
    c->x[30] = ret;
}

// main 0x7001cd9250 = BattleManager.update (static; once per frame from the Update of an object in the scene). The
// original: the _instance == null guard and ONE call to update_common, and a second one if _frame_rate is 30 (the debug
// mode, which at a 60 Hz vsync gives 30 frames with two steps). With battle pacing (hle/battle_rate.c): while the
// battle has its rate of 60 set, the update_common steps are paced here by real time (60 per second: at the battle's
// 60 Hz vsync one per frame; at the "FPS limit" with LARECOMP_BATTLE_60=0, 0, 1, 2 or 3 per frame; 0 doesn't call
// update_common); on the step that is due, the controller
// snapshot (ControllerObserver._npadState) carries the press/release edges seen since the previous step, so that no
// press is lost between steps. With no battle, with the rate at 0 (the tail end of the battle), with
// LARECOMP_BATTLE_FPS=30 or with LARECOMP_BATTLE_FIX=0 (the plan answers -1): the usual behavior.
extern uint64_t rt_battle_statics(void);
extern int rt_battle_plan(int rate, uint64_t *npad, int frame);
extern void rt_battle_step_view(int k, uint64_t npad, uint64_t *b_set, uint64_t *p_set);
extern void rt_battle_step_note(void);
void f_7001cd9360(Cpu *c);  // BattleManager.update_common
void f_70017a4990(Cpu *c);  // UnityEngine.Time.get_frameCount

// ---------------------------------------------------------------- what the battle logic moves, drawn between its steps
// Above 60 FPS the battle logic still takes 60 steps a second (hle/battle_rate.c), and what it places - the characters
// along their paths (BattleMotion units: set_position / set_eulerAngles / set_localScale of the motion's object, every
// step), the effects (BattleEffectMotion, the same units), the afterimages (BattleAfterImageList.update) and the camera
// (BattleCamera.update -> adjust_camera_transform: position and euler angles every step) - only moved on the drawn
// frames that had a step: at 180 FPS in jumps every third frame, while the Animator moves the bones every frame.
// Measured with the writes of every Transform setter in one battle (from where, and on which object): inside the steps
// only those objects (and two bones, Head and Spine2, which the Animator also writes every frame); outside them the
// UI, the bones' turns (ComponentObject.late_update) and a billboard child of an effect (BillBoardCotroller.Update).
// So each drawn frame, after the late update (BattleManager.late_update -> late_update_common: the bones' turns, the
// objects that follow another by its change in position), those objects are found again from BattleManager (the
// camera, the five character lists update_common steps, each character's effect lists, the effect list) and the local
// position, rotation and scale of each are drawn between their states after the last two frames that had steps:
// lerp / slerp by how far this frame is towards the next step (rt_battle_interp_alpha, from the pacing's accumulator).
// Before the next steps, at the start of BattleManager.update (before the battle's flows too, which run after Update),
// each one gets its state back bit for bit, so the logic - and whatever follows in late_update_common - only ever
// sees its own values: set_localRotation normalizes what it is given (a quaternion read back from a transform can come
// back an ulp off), so after the setters (which also tell the renderers) a value that is not identical is written in
// place, where Transform's own getters and setters keep it.
// Not drawn in between: an object that changed on a drawn frame without a step (driven by something else, or put
// somewhere by a flow: until it holds still between two steps again), a jump (see IP_CUT_*: a placement, a warp, a
// camera cut), a change of parent, and the first step of a new object. One whose state is not the drawn one when it
// is due back (written by someone else in between) keeps what was written. Measured over whole battles (a hook on every
// Transform getter and setter, and Camera's conversions): while drawn in between, only the renderer (URP's camera
// setup), Unity's mouse events (SendMouseEvents, before Update) and the enemy names' screen placement
// (EnemyName.INFO.Update) read the camera, and nothing read or wrote the other objects. This draws those objects up to
// one logic step (16.7 ms) behind the logic, as any such interpolation does. At 60 FPS or below (each drawn frame has
// its step) nothing of this runs: drawn as before.
// LARECOMP_BATTLE_INTERP=0: off; LARECOMP_LOG_INTERP=1: a line per drawn frame (the camera's and the characters'
// positions, as the logic left them and as drawn) and a summary at the end of each battle.
extern float rt_battle_interp_alpha(int frame, int *steps);
void f_70017a5ea0(Cpu *c);  // Transform.get_localPosition -> (s0, s1, s2)
void f_70017a5fd0(Cpu *c);  // Transform.set_localPosition(s0, s1, s2)
void f_70017a7f10(Cpu *c);  // Transform.get_localRotation -> (s0, s1, s2, s3)
void f_70017a7ff0(Cpu *c);  // Transform.set_localRotation(s0, s1, s2, s3)
void f_70017a8710(Cpu *c);  // Transform.get_localScale -> (s0, s1, s2)
void f_70017a87c0(Cpu *c);  // Transform.set_localScale(s0, s1, s2)
void f_70017a7620(Cpu *c);  // Transform.get_parent
void f_700179b4c0(Cpu *c);  // GameObject.get_transform
void f_7001799d40(Cpu *c);  // Component.get_transform
#define IP_RA 0x7001cd95f8ull     // (the return address the calls below carry: in BattleManager.late_update_common)
// A jump: a move per step longer than IP_CUT_HARD, or longer than IP_CUT_MIN (IP_CUT_MIN_CHAR for a character) and
// four times the one before (from rest or from a slow move: a placement, a warp), in world units - for the effects
// drawn on a canvas (RectTransform), in its pixels, IP_CUT_UI to a unit; a turn of more than IP_CUT_DEG, or a scale
// that changes by more than half. Measured in Mushroom Way's battles: characters setting off at 0.30 and 0.43 a step,
// Mario's Jump leaving the ground at 0.757 a step (then 0.727, 0.698...: with IP_CUT_MIN for him too it was drawn as
// a jump, all of its first step on one frame and then nothing for two at 180 FPS), effects placed 2.36 and 2.44 away,
// a timing icon bobbing 1.6 to 9.6 pixels a step and placed 840 to 1830 pixels from where it was reset.
#define IP_CUT_HARD 4.0f
#define IP_CUT_MIN 0.75f
#define IP_CUT_MIN_CHAR 1.5f
#define IP_CUT_UI 100.0f
#define IP_CUT_DEG 45.0f
#define IP_MAX 256

typedef struct { float p[3], q[4], s[3]; uint64_t parent; } Pose;  // local state; parent = its native object
enum { IP_CAMERA, IP_CHARACTER, IP_EFFECT, IP_AFTERIMAGE };
typedef struct {
    uint64_t owner, obj, native;  // the game object that moves it (BattleMotion, BattleCamera, AfterImage), the wrapper
                                  // of its GameObject (its Camera for the camera) and that wrapper's native object
    Pose a, b;                    // after the step frame before last, and after the last one
    Pose last, shown;             // as the logic left it on the last drawn frame, and as drawn there
    uint32_t walk;                // the last walk that found it
    float step_move;              // how far it moved per step on the last step frame
    uint8_t kind, ui, conf, foreign, applied;  // ui: on a canvas; conf: has held still between steps since it last
                                               // changed without one
} IpObj;
static IpObj ip[IP_MAX];
static int ip_n, ip_applied;
static uint32_t ip_walks;
static struct { uint64_t frames, drawn, cuts, foreign, window, fixups, lost, ns; float max_move[4]; } ip_stat;
extern uint64_t plat_now_ns(void);
static int ip_log = -1;

static void pose_trs(Cpu *c, uint64_t tf, Pose *o) {
    c->x[0] = tf, c->x[1] = 0, c->x[30] = IP_RA;
    f_70017a5ea0(c);
    for (int i = 0; i < 3; i++) o->p[i] = sreg(c, i);
    c->x[0] = tf, c->x[1] = 0, c->x[30] = IP_RA;
    f_70017a7f10(c);
    for (int i = 0; i < 4; i++) o->q[i] = sreg(c, i);
    c->x[0] = tf, c->x[1] = 0, c->x[30] = IP_RA;
    f_70017a8710(c);
    for (int i = 0; i < 3; i++) o->s[i] = sreg(c, i);
}
static void pose_get(Cpu *c, uint64_t tf, Pose *o) {
    pose_trs(c, tf, o);
    c->x[0] = tf, c->x[1] = 0, c->x[30] = IP_RA;
    f_70017a7620(c);  // (Transform.get_parent: only its native object is kept, to compare)
    o->parent = c->x[0] ? LD64(c->x[0] + 0x10) : 0;
}
static int trs_eq(const Pose *x, const Pose *y) {  // (bit for bit)
    return !memcmp(x->p, y->p, sizeof x->p) && !memcmp(x->q, y->q, sizeof x->q) && !memcmp(x->s, y->s, sizeof x->s);
}
// The transform's local position, rotation and scale where Unity 2021 keeps them: its TransformHierarchy (native
// Transform +0x38) holds 0x30 bytes per transform at +0x18 (position, rotation, scale; the index at Transform +0x40),
// as Transform::GetLocalPosition / SetLocalRotation (main 0x7000516f2c, 0x700051b820) read and write them, after
// completing the hierarchy's job fence - which the getter called just before this has done.
static uint64_t trs_slot(uint64_t tf) {
    uint64_t n = LD64(tf + 0x10), h = n ? LD64(n + 0x38) : 0;
    return h ? LD64(h + 0x18) + (uint64_t)LD32(n + 0x40) * 0x30 : 0;
}
// Sets what differs from cur to *to with Unity's setters (which tell the renderers). exact: it must end up bit for bit
// *to (giving the logic its state back): what the setters left otherwise is written over in place. Returns 1 if so.
static int pose_set(Cpu *c, uint64_t tf, const Pose *cur, const Pose *to, int exact) {
    if (memcmp(cur->p, to->p, sizeof to->p)) {
        c->x[0] = tf, c->x[1] = 0, c->x[30] = IP_RA;
        for (int i = 0; i < 3; i++) set_sreg(c, i, to->p[i]);
        f_70017a5fd0(c);
    }
    if (memcmp(cur->q, to->q, sizeof to->q)) {
        c->x[0] = tf, c->x[1] = 0, c->x[30] = IP_RA;
        for (int i = 0; i < 4; i++) set_sreg(c, i, to->q[i]);
        f_70017a7ff0(c);
    }
    if (memcmp(cur->s, to->s, sizeof to->s)) {
        c->x[0] = tf, c->x[1] = 0, c->x[30] = IP_RA;
        for (int i = 0; i < 3; i++) set_sreg(c, i, to->s[i]);
        f_70017a87c0(c);
    }
    if (!exact) return 0;
    Pose now;
    pose_trs(c, tf, &now);
    if (trs_eq(&now, to)) return 0;
    uint64_t slot = trs_slot(tf);
    if (!slot) return 0;
    memcpy((void *)(uintptr_t)slot, to->p, sizeof to->p);
    memcpy((void *)(uintptr_t)(slot + 0x10), to->q, sizeof to->q);
    memcpy((void *)(uintptr_t)(slot + 0x20), to->s, sizeof to->s);
    return 1;
}
static void pose_lerp(Pose *o, const Pose *a, const Pose *b, float t) {
    for (int i = 0; i < 3; i++) {
        o->p[i] = a->p[i] + (b->p[i] - a->p[i]) * t;
        o->s[i] = a->s[i] + (b->s[i] - a->s[i]) * t;
    }
    float d = a->q[0] * b->q[0] + a->q[1] * b->q[1] + a->q[2] * b->q[2] + a->q[3] * b->q[3], sb = 1.0f;
    if (d < 0) d = -d, sb = -1.0f;  // (the shorter way round)
    float wa = 1.0f - t, wb = t;
    if (d < 0.9995f) {  // slerp; nearly the same rotation: a normalized lerp
        float th = acosf(d), st = sinf(th);
        wa = sinf((1.0f - t) * th) / st, wb = sinf(t * th) / st;
    }
    float n = 0;
    for (int i = 0; i < 4; i++) o->q[i] = wa * a->q[i] + wb * sb * b->q[i], n += o->q[i] * o->q[i];
    n = n > 0 ? 1.0f / sqrtf(n) : 1.0f;
    for (int i = 0; i < 4; i++) o->q[i] *= n;
    o->parent = b->parent;
}
static float pose_move(const Pose *a, const Pose *b) {
    float dx = b->p[0] - a->p[0], dy = b->p[1] - a->p[1], dz = b->p[2] - a->p[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}
// (b: the last step frame's state, s: this one's, after `steps` steps; prev: the move per step the time before; ui:
// on a canvas, in pixels)
// Returns 0 (not a jump), or why it is one: 1 a new parent, 2 too long a move, 3 a long move from rest or from a slow
// one, 4 a turn, 5 a scale.
static int pose_cut(const Pose *b, const Pose *s, int steps, float prev, int ui, int kind) {
    float k = ui ? IP_CUT_UI : 1.0f, mv = pose_move(b, s) / (float)steps;
    if (b->parent != s->parent) return 1;
    if (mv > IP_CUT_HARD * k) return 2;
    if (mv > (kind == IP_CHARACTER ? IP_CUT_MIN_CHAR : IP_CUT_MIN) * k && mv > 4.0f * prev) return 3;
    float d = fabsf(b->q[0] * s->q[0] + b->q[1] * s->q[1] + b->q[2] * s->q[2] + b->q[3] * s->q[3]);
    if (d < cosf(IP_CUT_DEG * 0.5f * 3.14159265f / 180.0f)) return 4;
    for (int i = 0; i < 3; i++)
        if (fabsf(s->s[i] - b->s[i]) > 0.5f * fmaxf(fabsf(b->s[i]), fabsf(s->s[i]))) return 5;
    return 0;
}
static int is_rect(uint64_t tf) {  // (a RectTransform: its class's name, Il2CppClass +0x10)
    uint64_t k = LD64(tf), n = k ? LD64(k + 0x10) : 0;
    return n && !strcmp((const char *)(uintptr_t)n, "RectTransform");
}
static IpObj *ip_find(uint64_t owner, uint64_t obj, uint64_t native) {
    for (int i = 0; i < ip_n; i++)
        if (ip[i].owner == owner && ip[i].obj == obj && ip[i].native == native) return &ip[i];
    return NULL;
}

// The objects the battle logic moves, found from BattleManager every time (never kept from one frame to the next:
// a pointer kept is only compared). fn gets each one's game object, wrapper and Transform.
typedef void (*IpFn)(Cpu *c, int kind, uint64_t owner, uint64_t obj, uint64_t tf, void *ctx);
static void ip_take(Cpu *c, int kind, uint64_t owner, uint64_t obj, IpFn fn, void *ctx) {
    if (!owner || !obj || !LD64(obj + 0x10)) return;  // (none, or destroyed: Unity clears the wrapper's native pointer)
    c->x[0] = obj, c->x[1] = 0, c->x[30] = IP_RA;
    if (kind == IP_CAMERA) f_7001799d40(c);  // Component.get_transform
    else f_700179b4c0(c);                    // GameObject.get_transform
    uint64_t tf = c->x[0];
    if (!tf || !LD64(tf + 0x10)) return;
    // (the wrappers in use go on the game thread's stack while fn calls the game: the garbage collector, if an
    // allocation there - get_parent's wrapper - starts it, sees them there and not in our variables)
    c->sp -= 32;
    ST64(c->sp, owner), ST64(c->sp + 8, obj), ST64(c->sp + 16, tf), ST64(c->sp + 24, 0);
    fn(c, kind, owner, obj, tf, ctx);
    c->sp += 32;
}
// List<T>: _items +0x10 (an array: length +0x18, items from +0x20), _size +0x18
static uint64_t ip_items(uint64_t list, int32_t *n) {
    uint64_t arr = list ? LD64(list + 0x10) : 0;
    *n = 0;
    if (!arr) return 0;
    int64_t size = (int32_t)LD32(list + 0x18), len = (int64_t)LD64(arr + 0x18);
    *n = (int32_t)(size < 0 ? 0 : size > len ? len : size);
    return arr + 0x20;
}
static void ip_motion(Cpu *c, int kind, uint64_t m, IpFn fn, void *ctx) {
    if (!m) return;
    ip_take(c, kind, m, LD64(m + 0x10), fn, ctx);  // BattleMotion._target_object
    uint64_t ai = LD64(m + 0x28);  // _afterimage: BattleAfterImageList._list (+0x30), AfterImage._obj (+0x10)
    int32_t n;
    uint64_t it = ai ? ip_items(LD64(ai + 0x30), &n) : 0;
    for (int32_t i = 0; it && i < n; i++) {
        uint64_t a = LD64(it + 8 * (uint64_t)i);
        if (a) ip_take(c, IP_AFTERIMAGE, a, LD64(a + 0x10), fn, ctx);
    }
}
static void ip_effects(Cpu *c, uint64_t el, IpFn fn, void *ctx) {  // (BattleEffectList._effect_list; their _motion)
    int32_t n;
    uint64_t it = el ? ip_items(LD64(el + 0x10), &n) : 0;
    for (int32_t i = 0; it && i < n; i++) {
        uint64_t e = LD64(it + 8 * (uint64_t)i);
        if (e) ip_motion(c, IP_EFFECT, LD64(e + 0x18), fn, ctx);
    }
}
static void ip_walk(Cpu *c, uint64_t inst, IpFn fn, void *ctx) {
    uint64_t bc = LD64(inst + 0x130);  // _battle_camera: its Camera (+0x10)
    if (bc) ip_take(c, IP_CAMERA, bc, LD64(bc + 0x10), fn, ctx);
    // the lists update_common steps: _pc_all_list, _enemy_list, _event_npc_list, _background_object_list,
    // _delete_enemy_list (BattleCharacterList._chara_list; BattleCharacter._motion, a BattleCharacterMotion with its
    // own effects: _effect_list +0xf0, _delete_effect_list +0xf8)
    static const uint32_t lists[] = {0x100, 0xe0, 0xe8, 0xf0, 0x108};
    for (int l = 0; l < 5; l++) {
        uint64_t cl = LD64(inst + lists[l]);
        int32_t n;
        uint64_t it = cl ? ip_items(LD64(cl + 0x10), &n) : 0;
        for (int32_t i = 0; it && i < n; i++) {
            uint64_t ch = LD64(it + 8 * (uint64_t)i), m = ch ? LD64(ch + 0x18) : 0;
            if (!m) continue;
            ip_motion(c, IP_CHARACTER, m, fn, ctx);
            ip_effects(c, LD64(m + 0xf0), fn, ctx);
            ip_effects(c, LD64(m + 0xf8), fn, ctx);
        }
    }
    ip_effects(c, LD64(inst + 0x160), fn, ctx);  // _effect_list
}

// (start of BattleManager.update: before the steps and the flows) each object drawn between steps gets its state back
static void ip_restore_one(Cpu *c, int kind, uint64_t owner, uint64_t obj, uint64_t tf, void *ctx) {
    (void)kind, (void)ctx;
    IpObj *e = ip_find(owner, obj, LD64(obj + 0x10));
    if (!e || !e->applied) return;
    e->applied = 0, ip_applied--;
    Pose cur;
    pose_trs(c, tf, &cur);
    if (!trs_eq(&cur, &e->shown)) {  // (written by someone else since it was drawn: that stays)
        e->foreign = 1, e->conf = 0, ip_stat.window++;
        return;
    }
    ip_stat.fixups += (uint64_t)pose_set(c, tf, &cur, &e->last, 1);
}
static void ip_restore(Cpu *c, uint64_t inst) {
    if (!ip_applied) return;
    uint64_t t0 = plat_now_ns();
    if (inst) ip_walk(c, inst, ip_restore_one, NULL);
    if (ip_applied) {  // (not found any more: gone with what was drawn)
        ip_stat.lost += (uint64_t)ip_applied;
        for (int i = 0; i < ip_n; i++) ip[i].applied = 0;
        ip_applied = 0;
    }
    ip_stat.ns += plat_now_ns() - t0;
}

// (BattleManager.late_update, after late_update_common) the state each object is in now, and the drawn one
typedef struct { float alpha; int steps, n, drawn; char line[700]; int len; } IpFrame;
static void ip_note(IpFrame *f, const char *tag, const Pose *t, const Pose *d) {
    if (f->len < (int)sizeof f->line - 120)
        f->len += snprintf(f->line + f->len, sizeof f->line - (size_t)f->len, " | %s %.4f,%.4f,%.4f d %.4f,%.4f,%.4f",
                           tag, t->p[0], t->p[1], t->p[2], d->p[0], d->p[1], d->p[2]);
}
static void ip_apply_one(Cpu *c, int kind, uint64_t owner, uint64_t obj, uint64_t tf, void *ctx) {
    IpFrame *f = ctx;
    uint64_t native = LD64(obj + 0x10);
    IpObj *e = ip_find(owner, obj, native);
    if (e && e->walk == ip_walks) return;  // (found twice in one walk)
    Pose s;
    pose_get(c, tf, &s);
    f->n++;
    if (!e) {
        if (ip_n == IP_MAX) return;
        e = &ip[ip_n++];
        memset(e, 0, sizeof *e);
        e->owner = owner, e->obj = obj, e->native = native, e->kind = (uint8_t)kind, e->ui = (uint8_t)is_rect(tf);
        e->a = e->b = e->last = s;
        e->walk = ip_walks;
        return;
    }
    e->walk = ip_walks;
    if (f->steps > 0) {  // a step frame: what the logic did
        float prev = e->step_move;
        e->step_move = pose_move(&e->b, &s) / (float)f->steps;
        int cut = e->foreign ? 0 : pose_cut(&e->b, &s, f->steps, prev, e->ui, kind);
        if (e->foreign || cut) {
            ip_stat.cuts += !e->foreign && !trs_eq(&s, &e->b);
            if (ip_log && cut) {
                static const char *const kinds[] = {"camera", "character", "effect", "afterimage"};
                static const char *const why[] = {"", "parent", "long move", "long move from rest", "turn", "scale"};
                float d = fabsf(e->b.q[0] * s.q[0] + e->b.q[1] * s.q[1] + e->b.q[2] * s.q[2] + e->b.q[3] * s.q[3]);
                fprintf(stderr, "[interp] jump (%s, %s%s): %.3f a step (%.3f the step before), turned %.1f deg\n",
                        kinds[kind], why[cut], e->ui ? ", canvas pixels" : "", (double)e->step_move, (double)prev,
                        (double)(2.0f * acosf(fminf(d, 1.0f)) * 180.0f / 3.14159265f));
            }
            e->a = e->b = s, e->foreign = 0;
        } else if (trs_eq(&s, &e->b)) e->a = e->b = s;
        else {
            float mv = e->step_move / (e->ui ? IP_CUT_UI : 1.0f);
            if (mv > ip_stat.max_move[kind]) ip_stat.max_move[kind] = mv;
            if (f->steps > 1)  // (about where the step before the last one left it)
                pose_lerp(&e->a, &e->b, &s, (float)(f->steps - 1) / (float)f->steps);
            else e->a = e->b;
            e->b = s;
        }
    } else if (!trs_eq(&s, &e->last) || s.parent != e->last.parent) {  // changed without a step: not the logic's alone
        ip_stat.foreign += !e->foreign;
        e->a = e->b = s, e->foreign = 1, e->conf = 0;
    } else e->conf = 1;
    e->last = s;
    Pose d = s;
    if (e->conf && !trs_eq(&e->a, &e->b)) {
        pose_lerp(&d, &e->a, &e->b, f->alpha);
        pose_set(c, tf, &s, &d, 0);
        pose_trs(c, tf, &e->shown);
        d = e->shown;
        e->applied = 1, ip_applied++, f->drawn++;
    }
    if (ip_log && (kind == IP_CAMERA || kind == IP_CHARACTER))
        ip_note(f, kind == IP_CAMERA ? "camera" : "character", &s, &d);
}
static void ip_summary(void) {
    if (ip_log && ip_stat.frames) {
        char line[400];
        int len = snprintf(line, sizeof line, "[interp] battle: %llu frames, %.1f objects drawn between steps per "
                           "frame; %llu jumps, %llu changed between steps, %llu written while drawn, %llu put back in "
                           "place, %llu lost; largest step (camera, characters, effects, afterimages): %.3f %.3f %.3f "
                           "%.3f; %.3f ms a frame\n",
                           (unsigned long long)ip_stat.frames, (double)ip_stat.drawn / (double)ip_stat.frames,
                           (unsigned long long)ip_stat.cuts, (unsigned long long)ip_stat.foreign,
                           (unsigned long long)ip_stat.window, (unsigned long long)ip_stat.fixups,
                           (unsigned long long)ip_stat.lost, (double)ip_stat.max_move[0], (double)ip_stat.max_move[1],
                           (double)ip_stat.max_move[2], (double)ip_stat.max_move[3],
                           (double)ip_stat.ns / 1e6 / (double)ip_stat.frames);
        if (len > 0) fwrite(line, 1, (size_t)len < sizeof line ? (size_t)len : sizeof line - 1, stderr);
    }
    memset(&ip_stat, 0, sizeof ip_stat);
}
static void ip_apply(Cpu *c, uint64_t inst) {
    if (ip_log < 0) ip_log = getenv("LARECOMP_LOG_INTERP") && atoi(getenv("LARECOMP_LOG_INTERP")) != 0;
    ip_restore(c, inst);  // (normally done already, by BattleManager.update: never take a drawn state for the logic's)
    c->x[0] = 0, c->x[30] = IP_RA;
    f_70017a4990(c);  // (Time.frameCount)
    int frame = (int32_t)c->x[0];
    IpFrame f = {0};
    f.alpha = rt_battle_interp_alpha(frame, &f.steps);
    if (f.alpha > 1.0f) f.alpha = 1.0f;
    if (f.alpha < 0) {  // (not interpolating: no history kept)
        ip_n = 0;
        if (ip_stat.frames) ip_summary();
        return;
    }
    uint64_t t0 = plat_now_ns();
    ip_walks++;
    if (ip_log)
        f.len = snprintf(f.line, sizeof f.line, "[interp] frame %d steps %d alpha %.3f", frame, f.steps,
                         (double)f.alpha);
    ip_walk(c, inst, ip_apply_one, &f);
    int k = 0;
    for (int i = 0; i < ip_n; i++)  // (forget what the walk didn't find)
        if (ip[i].walk == ip_walks) ip[k++] = ip[i];
    ip_n = k;
    ip_stat.frames++, ip_stat.drawn += (uint64_t)f.drawn, ip_stat.ns += plat_now_ns() - t0;
    if (ip_log && f.len > 0) {
        f.len += snprintf(f.line + f.len, sizeof f.line - (size_t)f.len, " | %d objects, %d drawn between\n", f.n,
                          f.drawn);
        fwrite(f.line, 1, (size_t)f.len < sizeof f.line ? (size_t)f.len : sizeof f.line - 1, stderr);
    }
}

// (since 0.57.0's tests) While a paced step runs, the game's code reads 1/60 s as Unity's frame time: the logic steps
// count it as the console's frame. BattleCharacterAnimator.update (main 0x7001e320b0) counts its motions' blend down
// by deltaTime x 60 on each step (_blend_count, +0x50), and internal_set_animator_speed (main 0x7001e32420) compares
// it with its threshold: at 180 FPS a step read 5.6 ms, a third of the console's frame, and every blend between
// motions (into an attack, back to idle) took three times as long (LARECOMP_DT_SITES measured it: 5.578 ms in a step).
int g_in_step;  // inside a paced update_common step (the frame time it reads: time_icall)
void f_7001cd9250(Cpu *c) {
    uint64_t inst = 0, s = rt_battle_statics();
    if (s) inst = LD64(s + 0x10);
    ip_restore(c, inst);  // (what was drawn between steps: the logic's own state back, before it runs)
    if (!inst) return;  // (the original's guard: _instance == null)
    int rate = (int)LD32(inst + 0x1c8);
    uint64_t npad = 0;
    c->x[0] = 0, c->x[30] = 0x7001cd92fcull;
    f_70017a4990(c);  // (Time.frameCount: the bones' turns ask for this frame's steps in its late update)
    int n = rt_battle_plan(rate, &npad, (int32_t)c->x[0]);
    if (n < 0) {  // (the pacing doesn't apply: like the original, one step per frame, two with a rate of 30)
        rt_battle_step_note();
        c->x[0] = inst, c->x[30] = 0x7001cd92fcull, f_7001cd9360(c);
        if (rate == 30) rt_battle_step_note(), c->x[0] = inst, c->x[30] = 0x7001cd92fcull, f_7001cd9360(c);
        return;
    }
    if (n > 0) {
        uint64_t ob = LD64(npad + 8), op = LD64(npad + 0x28);  // (the real snapshot, to restore it)
        for (int k = 0; k < n; k++) {
            uint64_t b_set, p_set;
            rt_battle_step_view(k, npad, &b_set, &p_set);
            ST64(npad + 8, b_set), ST64(npad + 0x28, p_set);
            rt_battle_step_note();
            g_in_step = 1;
            c->x[0] = inst, c->x[30] = 0x7001cd92fcull, f_7001cd9360(c);
            g_in_step = 0;
        }
        ST64(npad + 8, ob), ST64(npad + 0x28, op);
    }
    // (n == 0: no step is due this frame; the edges seen stay latched for the next step due)
}

// main 0x7001cd94c0 = BattleManager.late_update (static; once per drawn frame from GameMain.LateUpdate): the same as
// the original (if _instance != null, late_update_common), and then what the logic moves is drawn between its steps
// (above).
void f_7001cd9590(Cpu *c);  // BattleManager.late_update_common
void f_700179afe0(Cpu *c);  // UnityEngine.Object.op_Inequality

// ---------------------------------------------------------------- the sun's shadow map, larger
// The real-time shadows (the sun's, URP's main light: the battles' characters, the trees, the scenery) come from one
// shadow map of 2048 pixels on the console, split in 2 or 4 cascades (RenderParam.Apply sets the distance, 70 or 72
// units, and the cascades per scene): in a battle the whole arena falls in a cascade of 1024 x 1024 texels for ~70
// units, and Mario's shadow came out a blurred blob. The "Shadows" setting (settings_shadows: 4096 or 8192; 0 = the
// game's 2048) sets the size URP reads every frame (InitializeShadowData, main 0x70019b9000, from the asset:
// m_MainLightShadowsSupported +0x78, m_MainLightShadowmapResolution +0x7c, m_ShadowDistance +0xa0,
// m_ShadowCascadeCount +0xa4, m_SoftShadowsSupported +0xcc). URP sizes the atlas, its tiles and the soft shadows'
// offsets from it; nothing else changes. The game's value is put back with 0. LARECOMP_SHADOW_RES=<px> overrides it
// (tests); "[shadow]" lines log each change of these values.
void f_70016782e0(Cpu *c);  // QualitySettings.get_renderPipeline
extern int settings_shadows(void);
static void shadow_tick(Cpu *c) {
    static int env = -1, game_res = -1, last_res = -1, last_casc = -1, last_soft = -1;
    static float last_dist = -1;
    static uint64_t asset, asset_ok;
    if (env < 0) env = getenv("LARECOMP_SHADOW_RES") ? atoi(getenv("LARECOMP_SHADOW_RES")) : 0;
    c->x[0] = 0, c->x[30] = 0x7001cd94c0ull;
    f_70016782e0(c);
    uint64_t a = c->x[0];
    if (!a) return;
    if (a != asset) {  // (its class, by name: Il2CppClass +0x10)
        uint64_t k = LD64(a), n = k ? LD64(k + 0x10) : 0;
        asset = a, asset_ok = n && !strcmp((const char *)(uintptr_t)n, "UniversalRenderPipelineAsset");
        game_res = asset_ok ? (int)LD32(a + 0x7c) : -1;  // (the game's own, before any change)
    }
    if (!asset_ok) return;
    int want = env >= 256 && env <= 8192 ? env : settings_shadows();
    if (want < 256 || want > 8192) want = game_res;
    if (want > 0 && (int)LD32(a + 0x7c) != want) ST32(a + 0x7c, (uint32_t)want);
    int res = (int)LD32(a + 0x7c), casc = (int)LD32(a + 0xa4), soft = LD8(a + 0xcc) & 1;
    float dist;
    uint32_t dw = LD32(a + 0xa0);
    memcpy(&dist, &dw, 4);
    if (res != last_res || casc != last_casc || soft != last_soft || dist != last_dist) {
        fprintf(stderr, "[shadow] main light: %s, %d px, distance %.1f, %d cascade(s), soft %s\n",
                LD8(a + 0x78) & 1 ? "on" : "off", res, (double)dist, casc, soft ? "on" : "off");
        last_res = res, last_casc = casc, last_soft = soft, last_dist = dist;
    }
}

// ---------------------------------------------------------------- minigames at 60 FPS (runtime/hle/minigame_rate.c)
// MiniGameController.Instance (its static fields +0x0), set while a minigame runs: MiniGameController.
// ProcessScriptCommand (main 0x70020ab650) stores what MiniGameInitializer.CreateInstance made for the type (0-1 the
// Midas River waterfall, 10-11 its raft ride, 60-100 Booster Hill, 350 the quiz, ...) and clears it after Terminate.
// Its class through the TypeInfo variable at 0x7003a648a8, as that function reads it - only once its metadata is set
// up (its flag at 0x7003cb9139, or UpdateController's at 0x7003cb913a: before that the variable holds a token, and no
// minigame has run). LARECOMP_MINIGAME_TEST="<frame>:<type>,<frame>" (tests): at the first frame (Time.frameCount)
// ProcessScriptCommand(type, 0) creates that minigame, and between the two frames it is updated every frame through
// cmd_update_mini_game (main 0x7001afc430), as the field event's minigame loop does (creation alone runs nothing:
// from a field save nothing calls its Update); at the second its Instance is cleared, as the end does after Terminate.
// While it lasts the test also sets FieldSystem.IsPlayerLocked (statics +0x8, through its TypeInfo variable at
// 0x7003a579d8, the same one SetDeltaTime uses below), which is what the field event's own player lock does
// (ScriptCommandClass.cmd_player_lock, main 0x7001b04fe0, state 2: IsLocked = 0, IsPlayerLocked = 1): UpdateExecute
// and UpdateInFade then skip UpdatePlayerCharacter, so the field player does not move - and does not write the
// world map walker's transform - while the map is up, as in the real game. Cleared at the end frame.
extern void rt_minigame_note(uint64_t inst, const char *cls);
extern void rt_minigame_update(void);
void f_70020ab650(Cpu *c);  // MiniGameController.ProcessScriptCommand(int type, int subType)
void f_70020abcf0(Cpu *c);  // MiniGameController.UpdateController

// main 0x7001afc430 = ScriptCommandClass.cmd_update_mini_game: the field script's command that runs the minigame's
// Update, once per frame while it lasts. The same as the original (UpdateController with x0 = 0); it also tells the
// minigame pacing that the minigame is being updated (its safety net: runtime/hle/minigame_rate.c).
void f_7001afc430(Cpu *c) {
    rt_minigame_update();
    c->x[0] = 0;
    f_70020abcf0(c);
}
static void minigame_tick(Cpu *c) {
    static int test = -1, t_start, t_type, t_end;
    if (test < 0) {
        const char *v = getenv("LARECOMP_MINIGAME_TEST");
        test = v && sscanf(v, "%d:%d,%d", &t_start, &t_type, &t_end) == 3;
    }
    if (test) {
        // (the caller's registers and return address are borrowed below; f_7001cd94c0 keeps them from its own
        // frame, so save and put back both: the calls clobber x0-x18 and the vector registers, restore x30)
        Cpu saved = *c;
        c->x[0] = 0, c->x[30] = 0x7001cd94c0ull;
        f_70017a4990(c);  // (Time.frameCount)
        int frame = (int32_t)c->x[0];
        // FieldSystem statics, once SetDeltaTime's flag says the TypeInfo variable holds the class (see below).
        uint64_t fst = 0;
        if ((LD8(0x7003cb65bcull) & 1) && LD64(0x7003a579d8ull)) {
            uint64_t fk = LD64(LD64(0x7003a579d8ull));
            fst = fk ? LD64(fk + 0xb8) : 0;
        }
        if (frame == t_start) {
            // (take player control away the event's way first, so the field player cannot write the walker's
            // transform while the map runs: FieldSystem.IsPlayerLocked (statics +0x8) = 1, as cmd_player_lock
            // leaves it in state 2; its FieldInput.IsLocked (statics +0x0) = 0 goes to that class, not this one)
            if (fst) ST8(fst + 0x8, 1);
            c->x[0] = (uint32_t)t_type, c->x[1] = 0, c->x[30] = 0x7001cd94c0ull;
            f_70020ab650(c);  // ProcessScriptCommand(type, 0): creates the minigame
        }
        if (frame == t_end && ((LD8(0x7003cb9139ull) | LD8(0x7003cb913aull)) & 1)) {
            uint64_t k = LD64(LD64(0x7003a648a8ull)), st = k ? LD64(k + 0xb8) : 0;
            if (st) ST64(st, 0);
            // (give control back: the event's lock is released, IsPlayerLocked = 0)
            if (fst) ST8(fst + 0x8, 0);
        } else if (frame >= t_start && frame < t_end) {
            // (the field script's own loop: cmd_update_mini_game runs the minigame's Update once per frame;
            // from a field save nothing else does, so the test minigame must be driven here or it never runs -
            // the world map at issue #20, and the Yoshi race, are tested this way)
            c->x[0] = 0, c->x[30] = 0x7001cd94c0ull;
            f_7001afc430(c);  // cmd_update_mini_game
        }
        *c = saved;
    }
    // (the field's own time step: FieldSystem.SetDeltaTime, main 0x7001b2d300, sets its statics' deltaTime (+0x0) and
    // frame step (+0x4) by its mode (+0x14): 0 Unity's deltaTime and x60, 1 a fixed 1/60 and 1, 2 a fixed 1/30 and 2 -
    // logged when it changes; its TypeInfo variable at 0x7003a579d8, set up once that function's flag at 0x7003cb65bc
    // is)
    if (LD8(0x7003cb65bcull) & 1) {
        static int last_mode = -1;
        uint64_t fk = LD64(LD64(0x7003a579d8ull)), fst = fk ? LD64(fk + 0xb8) : 0;
        int mode = fst ? (int)LD32(fst + 0x14) : -1;
        if (mode != last_mode) {
            fprintf(stderr, "[field] time step mode %d (%s)\n", mode,
                    mode == 0 ? "Unity's deltaTime" : mode == 1 ? "a fixed 1/60" : mode == 2 ? "a fixed 1/30" : "?");
            last_mode = mode;
        }
    }
    uint64_t inst = 0;
    if ((LD8(0x7003cb9139ull) | LD8(0x7003cb913aull)) & 1) {  // (else no minigame so far)
        uint64_t var = LD64(0x7003a648a8ull), k = var ? LD64(var) : 0, st = k ? LD64(k + 0xb8) : 0;
        inst = st ? LD64(st) : 0;
    }
    // The beetle minigame (BakuretuKabutomusi_GameMain, a MonoBehaviour of its own, not a MiniGameController: none of
    // its controllers reads the time either - shellgeneCnt, heartgeneCnt, GameOverWaitCnt count frames): its statics'
    // GamePlaying (+0x8) is set by init and cleared at the end (<GameEnd>, which also unlocks the field's player);
    // Instance (+0x0), set by Start, stays. Counted while GamePlaying and its object alive (the wrapper's native
    // pointer, +0x10). Its TypeInfo variable at 0x7003a5c8e0 is set up once Start has run (its flag at 0x7003cb5919).
    // Not reached in the tests (the saves used are before it).
    if (!inst && (LD8(0x7003cb5919ull) & 1)) {
        uint64_t bk = LD64(LD64(0x7003a5c8e0ull)), bst = bk && LD32(bk + 0xe0) ? LD64(bk + 0xb8) : 0;
        uint64_t bi = bst && (LD8(bst + 0x8) & 1) ? LD64(bst) : 0;
        if (bi && LD64(bi + 0x10)) inst = bi, rt_minigame_update();  // (it updates itself every frame: no script)
    }
    uint64_t ik = inst ? LD64(inst) : 0, n = ik ? LD64(ik + 0x10) : 0;
    rt_minigame_note(inst, n ? (const char *)(uintptr_t)n : NULL);
}

// LARECOMP_BATTLE_TEST="<frame>:<encounter>,..." (tests, up to 16): at each frame (Time.frameCount)
// FieldSystem.StartBattle(encounter id) starts that battle from the field, as the game's own battle debug menus do but
// without their checks: any encounter in data_tbl/encounter.tbl, bosses too (the ones with _is_event_battle: 2006
// Mushroom Way's boss, 2007 Bandit's Way's, 2010 Kero Sewers'...). Seen: 2006 goes back to the field as usual; 2007,
// once won, throws in its field script (the field characters of its event are missing) and 2010 throws in its own
// battle event (BattleEvent.trigger_2010_2), both with or without the interpolation, so limits of the test.
void f_7001b32030(Cpu *c);  // FieldSystem.StartBattle(int encounterId)
static void battle_test_tick(Cpu *c) {
    static int n = -1, at[16], id[16];
    if (n < 0) {
        n = 0;
        const char *v = getenv("LARECOMP_BATTLE_TEST");
        for (int k; v && n < 16 && sscanf(v, "%d:%d%n", &at[n], &id[n], &k) == 2; v += k + (v[k] == ','), n++) {}
        if (n || v) fprintf(stderr, "[battle] test: %d battle(s) to start%s%s\n", n,
                            v && *v ? "; the rest of LARECOMP_BATTLE_TEST is ignored: " : "", v && *v ? v : "");
    }
    if (!n) return;
    c->x[0] = 0, c->x[30] = 0x7001cd94c0ull;
    f_70017a4990(c);  // (Time.frameCount)
    int frame = (int32_t)c->x[0];
    for (int i = 0; i < n; i++) {
        if (frame != at[i]) continue;
        fprintf(stderr, "[battle] test: FieldSystem.StartBattle(%d)\n", id[i]);
        c->x[0] = (uint32_t)id[i], c->x[1] = 0, c->x[30] = 0x7001cd94c0ull;
        f_7001b32030(c);
    }
}

// LARECOMP_LOG_DT=1 (tests): once a second, Unity's Time.deltaTime and unscaledDeltaTime averaged over the frames since
// the previous line, against the real time per frame (plat_now_ns), to check the game's clock at any FPS limit.
void f_70017a4780(Cpu *c);  // Time.get_deltaTime
void f_70017a4800(Cpu *c);  // Time.get_unscaledDeltaTime
static void dt_tick(Cpu *c) {
    static int on = -1;
    static uint64_t t0;
    static double sum_dt, sum_udt;
    static int n;
    if (on < 0) on = getenv("LARECOMP_LOG_DT") && atoi(getenv("LARECOMP_LOG_DT")) != 0;
    if (!on) return;
    c->x[0] = 0, c->x[30] = 0x7001cd94c0ull;
    f_70017a4780(c);
    sum_dt += sreg(c, 0);
    c->x[0] = 0, c->x[30] = 0x7001cd94c0ull;
    f_70017a4800(c);
    sum_udt += sreg(c, 0);
    n++;
    uint64_t now = plat_now_ns();
    if (!t0) t0 = now;
    if (now - t0 >= 1000000000ull) {
        fprintf(stderr, "[dt] %d frames in %.3f s: real %.3f ms a frame, deltaTime %.3f ms, unscaledDeltaTime "
                "%.3f ms\n", n, (now - t0) / 1e9, (now - t0) / 1e6 / n, sum_dt * 1000 / n, sum_udt * 1000 / n);
        t0 = now, n = 0, sum_dt = sum_udt = 0;
    }
}

// ---------------------------------------------------------------- the Thought Peek panel (the "Cheats" tab)
// Once per frame in a battle, with the setting on: copies the name, HP and element states of every living enemy whose
// type was already Thought Peeked out of the game's memory (runtime/hle/cheats_smrpg.c, the panel draws from that copy,
// never from the guest's memory). BattleManager._enemy_list (+0xe0, a BattleJoinCharacterList: its _chara_list +0x10 is
// a List<BattleCharacter>, _items +0x10, _size +0x18, elements from +0x20) -> BattleCharacter._param (+0x20, a
// BattleCharacterParam: _name +0x18, _hp +0x28 (BattlePointParam _max +0x10, _current +0x18), _is_defeated +0x82,
// _element +0xa8 (ElementManager._elements_state +0x10: an array of ints, length +0x18, from +0x20; the index is
// ElementKind: 1 Jump, 2 Fire, 3 Thunder, 4 Ice), _ei_data +0xc0 (EnemyInfoStatistics.Data: _is_open_think +0x1c, this battle's copy)).
// Nothing while the monster book's battles run (BattleManager's static _is_in_monster_book, +0x9). st: its statics.
extern int rt_peek_wanted(void);
extern void rt_peek_begin(void);
extern void rt_peek_add(const uint16_t *name, int len, int hp, int hp_max, const int32_t *el);
extern void rt_peek_end(int enemies, int unpeeked, int unreadable);
extern void rt_peek_none(int step, int a, int b);
extern void rt_peek_clear(void);
static int peek_ok(uint64_t p) { return p >= 0x10000 && !(p & 7); }  // (a guest pointer worth reading)
// Reading memory only, never calling the game (its accessor get_enemy_info_statistic creates an entry for a missing id).
// The live record is Manager._data (+0x10, a Dictionary<int, Data>; _k/_v are filled only by save()/load(), as a fallback
// here): _entries +0x18, _count +0x20 and _freeCount +0x28 (Dictionary.get_Count: count - freeCount), each
// Entry 0x18 bytes from +0x20 of the array (hashCode +0, next +4, key +8, value +0x10; the game's code takes the stride
// from the array class's element size, +0x100 of the class). An entry only counts with key == id, a readable value and
// Data._enemy_id (+0x14) == id.
static uint64_t peek_saved_dict(uint64_t mgr, int id) {
    uint64_t dict = peek_ok(mgr) ? LD64(mgr + 0x10) : 0, ents = peek_ok(dict) ? LD64(dict + 0x18) : 0;
    if (!peek_ok(ents)) return 0;
    uint64_t kl = LD64(ents);
    if (!peek_ok(kl) || LD32(kl + 0x100) != 0x18) return 0;
    int count = (int)LD32(dict + 0x20), len = (int)LD32(ents + 0x18);
    if (count < 0 || len < 0 || count > len || count > 4096) return 0;
    for (int i = 0; i < count; i++) {
        uint64_t e = ents + 0x20 + 0x18 * (uint64_t)i;
        if ((int)LD32(e + 4) < -1 || (int)LD32(e + 8) != id) continue;  // (next -1 ends a chain, -2 or less: a free slot)
        uint64_t d = LD64(e + 0x10);
        if (peek_ok(d) && (int)LD32(d + 0x14) == id) return d;
    }
    return 0;
}
// The saved record of an enemy type: GlobalWork (the static _inst, +0x0 of the class statics at +0xb8; the class is
// LD64(LD64(0x7003a58048)), as in GlobalWork.get_inst) -> _save_data +0x130 (SaveData) -> _en_info_statistics +0x148
// (EnemyInfoStatistics.Manager, GlobalWork.get_en_info_statistics). Its live record is the dictionary _data (+0x10,
// peek_saved_dict); _k +0x28 (List<int>) / _v +0x30 (List<Data>) are its saved form (the Data of enemy id _k[i] is _v[i]),
// read if the dictionary cannot be. The per-battle _ei_data is another object (the battle's own manager, GlobalWork +0x48,
// whose records start without the saved Thought Peek), so the panel asks the saved one too. Checked in the game: a save with
// enemy 1027 Thought Peeked, 42 records in both. Returns the Data, or 0 (no record, or something unreadable).
static uint64_t peek_saved_kv(uint64_t mgr, int id) {
    uint64_t kl = peek_ok(mgr) ? LD64(mgr + 0x28) : 0, vl = peek_ok(mgr) ? LD64(mgr + 0x30) : 0;
    if (!peek_ok(kl) || !peek_ok(vl)) return 0;
    uint64_t ka = LD64(kl + 0x10), va = LD64(vl + 0x10);
    int n = (int)LD32(kl + 0x18), nv = (int)LD32(vl + 0x18);
    if (!peek_ok(ka) || !peek_ok(va) || n < 0 || n > 4096 || nv < n) return 0;
    if ((int)LD32(ka + 0x18) < n || (int)LD32(va + 0x18) < n) return 0;
    for (int i = 0; i < n; i++) {
        if ((int)LD32(ka + 0x20 + 4 * (uint64_t)i) != id) continue;
        uint64_t d = LD64(va + 0x20 + 8 * (uint64_t)i);
        return peek_ok(d) ? d : 0;
    }
    return 0;
}
static uint64_t peek_saved(uint64_t mgr, int id) {
    uint64_t d = peek_saved_dict(mgr, id);
    return d ? d : peek_saved_kv(mgr, id);
}
static void peek_tick(uint64_t inst, uint64_t st) {
    if (!rt_peek_wanted()) {
        rt_peek_clear();
        return;
    }
    if (!peek_ok(st) || (LD8(st + 0x9) & 1) || !LD32(inst + 0x1c8)) {  // (_frame_rate: set up)
        rt_peek_none(1, peek_ok(st) ? (int)(LD8(st + 0x9) & 1) : -1, (int)LD32(inst + 0x1c8));
        rt_peek_clear();
        return;
    }
    uint64_t el = LD64(inst + 0xe0), list = peek_ok(el) ? LD64(el + 0x10) : 0;
    uint64_t items = peek_ok(list) ? LD64(list + 0x10) : 0;
    int size = peek_ok(list) ? (int)LD32(list + 0x18) : -1;
    if (!peek_ok(items) || size < 0 || size > 16 || (int)LD32(items + 0x18) < size) {
        rt_peek_none(2, size, peek_ok(items) ? (int)LD32(items + 0x18) : -1);
        rt_peek_clear();
        return;
    }
    uint64_t gv = LD64(0x7003a58048ull), gk = peek_ok(gv) ? LD64(gv) : 0;  // (the variable -> the class, as get_inst)
    uint64_t gs = peek_ok(gk) ? LD64(gk + 0xb8) : 0, gw = peek_ok(gs) ? LD64(gs) : 0;
    uint64_t sd = peek_ok(gw) ? LD64(gw + 0x130) : 0, saved = peek_ok(sd) ? LD64(sd + 0x148) : 0;
    int unpeeked = 0, unreadable = 0;
    rt_peek_begin();
    for (int i = 0; i < size; i++) {
        uint64_t ch = LD64(items + 0x20 + 8 * (uint64_t)i), p = peek_ok(ch) ? LD64(ch + 0x20) : 0;
        if (!peek_ok(p)) {
            unreadable++;
            continue;
        }
        if (LD8(p + 0x82) & 1) continue;  // (defeated)
        uint64_t data = LD64(p + 0xc0), name = LD64(p + 0x18), hp = LD64(p + 0x28), em = LD64(p + 0xa8);
        if (!peek_ok(data) || !peek_ok(name) || !peek_ok(hp)) {
            unreadable++;
            continue;
        }
        uint64_t rec = peek_saved(saved, (int)LD32(data + 0x14));  // (the saved record of this enemy type)
        if (!(LD8(data + 0x1c) & 1) && !(rec && (LD8(rec + 0x1c) & 1))) {  // (Thought Peeked neither in this battle nor in the save:
                                                                           // logged with the enemy id and the saved times defeated, -1 without record)
            rt_peek_none(3, (int)LD32(data + 0x14), rec ? (int)LD32(rec + 0x18) : -1);
            unpeeked++;
            continue;
        }
        int len = (int)LD32(name + 0x10);
        if (len < 0) len = 0;
        if (len > 31) len = 31;  // (rt_peek_add keeps 30 and marks a longer name)
        uint16_t chars[31];
        for (int k = 0; k < len; k++) chars[k] = (uint16_t)(*(const uint16_t *)(uintptr_t)(name + 0x14 + 2 * (uint64_t)k));
        int32_t st4[4] = {0, 0, 0, 0};
        uint64_t arr = peek_ok(em) ? LD64(em + 0x10) : 0;
        if (peek_ok(arr) && (int)LD32(arr + 0x18) >= 5)
            for (int k = 0; k < 4; k++) st4[k] = (int32_t)LD32(arr + 0x20 + 4 * (uint64_t)(k + 1));
        rt_peek_add(chars, len, (int)LD32(hp + 0x18), (int)LD32(hp + 0x10), st4);
    }
    rt_peek_end(size, unpeeked, unreadable);
}

void f_7001cd94c0(Cpu *c) {
    uint64_t ret = c->x[30];
    shadow_tick(c);
    minigame_tick(c);
    dt_tick(c);
    battle_test_tick(c);
    if (!(LD8(0x7003cb7056ull) & 1)) {  // (the original's metadata, the first time: BattleManager, UnityEngine.Object)
        c->x[0] = LD64(0x7003a57e48ull), c->x[30] = 0x7001cd94f0ull;
        f_70000c4150(c);
        c->x[0] = LD64(0x7003a477b8ull), c->x[30] = 0x7001cd94fcull;
        f_70000c4150(c);
        ST8(0x7003cb7056ull, 1);
    }
    uint64_t bm_var = LD64(0x7003a57e48ull), obj_var = LD64(0x7003a477b8ull);
    uint64_t k = LD64(bm_var);
    if (!LD32(k + 0xe0)) {  // (BattleManager's static constructor)
        c->x[0] = k, c->x[30] = 0x7001cd951cull;
        f_70000c4330(c);
        k = LD64(bm_var);
    }
    uint64_t inst = LD64(LD64(k + 0xb8) + 0x10);
    uint64_t ok = LD64(obj_var);
    if (!LD32(ok + 0xe0)) {  // (UnityEngine.Object's)
        c->x[0] = ok, c->x[30] = 0x7001cd9538ull;
        f_70000c4330(c);
    }
    c->x[0] = inst, c->x[1] = 0, c->x[2] = 0, c->x[30] = 0x7001cd9548ull;
    f_700179afe0(c);  // (_instance != null)
    if (c->x[0] & 1) {
        peek_tick(inst, LD64(k + 0xb8));
        c->x[0] = inst, c->x[30] = ret;
        f_7001cd9590(c);
        ip_apply(c, inst);  // (what the logic moves, drawn between its last two steps)
    } else {
        rt_peek_clear();  // (no battle: no panel)
        if (ip_n || ip_stat.frames) ip_n = 0, ip_summary();
    }
    c->x[30] = ret;
}

// ---------------------------------------------------------------- the bones' turns in battle, at any FPS limit
// main 0x7001e662c0 = BattleCharacterMotion.ComponentObject.late_update: a bone (the head, spine2 and the parts in
// _component_list of each BattleCharacterMotion; Mevius's clock hands) that the battle turns on top of the pose the
// Animator gave it this frame. set_angles (main 0x7001e6e3a0) starts a turn from _prev_euler_angles (+0x2c) to
// _dest_euler_angles (+0x38) over _rotate_end_frame (+0x4c) + 1 calls, counted in _rotate_current_frame (+0x48); the
// battle's flows call it (BattleManager.PcFlow and pc_action: coroutines, which Unity runs once per drawn frame after
// Update), and so does the reserve list that update_rotate_reserve steps in each logic step. Each call puts the turn
// at t = (count + 1) / (end + 1) and counts one. If the Animator rewrote the bone since the last call (its local euler
// angles differ from _prev_frame_local_euler_angles, +0x20, the last ones written), the turn at t goes on top of the
// new pose; if not, one call's share is added to what is there. Past the end the final turn stays (re-applied when the
// Animator rewrites the bone), or is dropped with _is_requested_end_after_move (+0x45). Modes (+0x50): 0 local euler
// angles, 1 world euler angles, 2 around the world X axis through the bone's position.
// The game calls it once per drawn frame (BattleManager.late_update), so the turns went at the drawing rate (issue
// #5): at 180 FPS Mario's head and upper body (Head, Spine2) turned three times as fast (a 10-count turn in 3 logic
// steps, 56 ms, against 10 and 166 ms at 60), and at 30 half as fast, while the logic steps (60 a second,
// hle/battle_rate.c), the reserve list that chains the turns and the Animator kept their pace. Calling the whole late
// update once per step instead left the bones without their turn on the frames between steps (the Animator rewrites
// them every drawn frame): Mario's head drawn out of place on two frames out of three.
// Here a drawn frame counts as many as the logic steps BattleManager.update took in it (rt_battle_frame_steps):
//  - one or more: the game's code once per step. If the Animator rewrote the bone, the count moves on by the extra
//    steps first and the code runs once: the turn at the last step's t on the new pose, as that step's frame has it at
//    60 FPS (running it k times on one pose would add the later shares to euler angles read back from the bone). A
//    turn that starts on a frame of k steps gets all k even if it started in a later one, or after them (the flows):
//    up to k - 1 counts early, on a frame of 2 or 3 steps (a hitch, or the FPS limit at 30: the head's 5-count turns
//    took 4 logic steps there);
//  - none: the count holds. If the Animator rewrote the bone, the code runs with the count one back (the turn at the
//    same t as on the last step, on this frame's pose; its own increment puts the count back); if not, the bone still
//    has its turn.
// Without the pacing (outside battle, LARECOMP_BATTLE_FIX=0, LARECOMP_BATTLE_FPS=30, LARECOMP_BATTLE_TURNS=0): once
// per frame, as the game.
extern int rt_battle_frame_steps(int frame);
extern void rt_battle_turn_note(uint64_t bone, int before, int after, int end, int held);
void f_70017a7e80(Cpu *c);  // Transform.get_localEulerAngles -> (s0, s1, s2)
void f_70017a7f70(Cpu *c);  // Transform.set_localEulerAngles(s0, s1, s2)
void f_70017a7cb0(Cpu *c);  // Transform.get_eulerAngles
void f_70017a7da0(Cpu *c);  // Transform.set_eulerAngles
void f_70017a7860(Cpu *c);  // Transform.get_position

void f_70017a9720(Cpu *c);  // Transform.RotateAround(point s0-s2, axis s3-s5, angle s6)
typedef struct { float x, y, z; } Vec3;
static Vec3 ldv3(uint64_t a) { return (Vec3){ldf(a), ldf(a + 4), ldf(a + 8)}; }
static Vec3 tf_get(Cpu *c, void (*get)(Cpu *), uint64_t tf) {
    c->x[0] = tf, c->x[1] = 0, c->x[30] = 0x7001e666a4ull;
    get(c);
    return (Vec3){sreg(c, 0), sreg(c, 1), sreg(c, 2)};
}
static void tf_set(Cpu *c, void (*set)(Cpu *), uint64_t tf, Vec3 v) {
    c->x[0] = tf, c->x[1] = 0, c->x[30] = 0x7001e66698ull;
    set_sreg(c, 0, v.x), set_sreg(c, 1, v.y), set_sreg(c, 2, v.z);
    set(c);
}
static void tf_turn_x(Cpu *c, uint64_t tf, float angle) {  // RotateAround(position, Vector3.right, angle)
    Vec3 p = tf_get(c, f_70017a7860, tf);
    c->x[0] = tf, c->x[1] = 0, c->x[30] = 0x7001e66698ull;
    set_sreg(c, 0, p.x), set_sreg(c, 1, p.y), set_sreg(c, 2, p.z);
    set_sreg(c, 3, 1.0f), set_sreg(c, 4, 0.0f), set_sreg(c, 5, 0.0f), set_sreg(c, 6, angle);
    f_70017a9720(c);
}
// One run of the game's code, as it is (the float operations one per statement, in its order: no fused multiply-adds),
// apart from the count: hold = one back first, and nothing at all if the Animator didn't rewrite the bone; ahead = the
// steps it moves on first if the Animator rewrote it (never past end + 1, where the game's count stops). Returns 1 if
// the Animator had rewritten the bone, 0 if not, -1 without a turn (no transform, or not turning).
static int turn_run(Cpu *c, uint64_t self, int hold, int ahead) {
    if (!(LD8(0x7003cb7c6aull) & 1)) {  // (the original's metadata, the first time: Mathf, UnityEngine.Object)
        c->x[0] = LD64(0x7003a4c358ull), c->x[30] = 0x7001e662f8ull;
        f_70000c4150(c);
        c->x[0] = LD64(0x7003a477b8ull), c->x[30] = 0x7001e66304ull;
        f_70000c4150(c);
        ST8(0x7003cb7c6aull, 1);
    }
    uint64_t obj = LD64(LD64(0x7003a477b8ull)), tf = LD64(self + 0x10);
    if (!LD32(obj + 0xe0)) {  // (UnityEngine.Object's static constructor)
        c->x[0] = obj, c->x[30] = 0x7001e66320ull;
        f_70000c4330(c);
    }
    c->x[0] = tf, c->x[1] = 0, c->x[2] = 0, c->x[30] = 0x7001e66330ull;
    f_700179f800(c);  // (_transform == null: also a destroyed one)
    if ((c->x[0] & 1) || !LD8(self + 0x44)) return -1;
    Vec3 e = tf_get(c, f_70017a7e80, tf), w = ldv3(self + 0x20);
    float dx = e.x - w.x, dy = e.y - w.y, dz = e.z - w.z;
    float xx = dx * dx, yy = dy * dy, zz = dz * dz;
    float sq = xx + yy;
    sq = zz + sq;
    float eps = ldf(LD64(LD64(LD64(0x7003a4c358ull)) + 0xb8));  // Mathf.Epsilon (Mathf's statics +0)
    int rewritten = !(sq <= eps);  // (NaN: rewritten, as the game's FCMP + LS)
    if (hold) {
        if (!rewritten) return 0;
        ST32(self + 0x48, LD32(self + 0x48) - 1);
    } else if (ahead > 0 && rewritten) {
        int64_t n = (int32_t)LD32(self + 0x48), stop = (int32_t)(LD32(self + 0x4c) + 1u);
        ST32(self + 0x48, (uint32_t)(n + ahead <= stop ? n + ahead : n > stop ? n : stop));
    }
    int32_t count = (int32_t)LD32(self + 0x48), mode = (int32_t)LD32(self + 0x50);
    int32_t n1 = (int32_t)((uint32_t)count + 1u), e1 = (int32_t)(LD32(self + 0x4c) + 1u);  // (32-bit, as the game)
    Vec3 p = ldv3(self + 0x2c), d = ldv3(self + 0x38);
    if (n1 > e1) {  // past the end
        if (LD8(self + 0x45)) {  // (the turn is dropped: not active, no request, start and destination Vector3.zero)
            ST16(self + 0x44, 0);
            uint64_t flag = LD64(0x7003a4c340ull);
            if (!LD8(flag)) {
                c->x[0] = LD64(0x7003a4c348ull), c->x[30] = 0x7001e663c0ull;
                f_70000c4150(c);
                ST8(flag, 1);
            }
            uint64_t zero = LD64(LD64(LD64(0x7003a4c348ull)) + 0xb8);  // (Vector3's statics: zeroVector at +0)
            memcpy((void *)(uintptr_t)(self + 0x2c), (const void *)(uintptr_t)zero, 12);
            memcpy((void *)(uintptr_t)(self + 0x38), (const void *)(uintptr_t)zero, 12);
            return rewritten;
        }
        if (!rewritten) return 0;
        if (mode == 0 || mode == 1) {
            Vec3 v = tf_get(c, mode == 0 ? f_70017a7e80 : f_70017a7cb0, tf);
            v.x = v.x + d.x, v.y = v.y + d.y, v.z = v.z + d.z;
            tf_set(c, mode == 0 ? f_70017a7f70 : f_70017a7da0, tf, v);
        } else if (mode == 2) tf_turn_x(c, tf, d.x);
        return 1;
    }
    if (count >= 0 && (mode == 0 || mode == 1)) {
        float ox = d.x - p.x, oy = d.y - p.y, oz = d.z - p.z, f;
        if (rewritten) {  // the turn at t on the new pose
            f = (float)n1 / (float)e1;
            ox = f * ox, oy = f * oy, oz = f * oz;
            ox = p.x + ox, oy = p.y + oy, oz = p.z + oz;
        } else {  // one call's share
            f = 1.0f / (float)e1;
            ox = f * ox, oy = f * oy, oz = f * oz;
        }
        Vec3 v = tf_get(c, mode == 0 ? f_70017a7e80 : f_70017a7cb0, tf);
        v.x = v.x + ox, v.y = v.y + oy, v.z = v.z + oz;
        tf_set(c, mode == 0 ? f_70017a7f70 : f_70017a7da0, tf, v);
    } else if (count >= 0 && mode == 2) {
        float a = d.x - p.x, f = rewritten ? (float)n1 / (float)e1 : 1.0f / (float)e1;
        a = f * a;
        if (rewritten) a = p.x + a;
        tf_turn_x(c, tf, a);
    }
    Vec3 now = tf_get(c, f_70017a7e80, tf);
    memcpy((void *)(uintptr_t)(self + 0x20), &now, 12);
    ST32(self + 0x48, LD32(self + 0x48) + 1);
    return rewritten;
}
void f_7001e662c0(Cpu *c) {
    FN_ENTER(0x7001e662c0ull);
    uint64_t self = c->x[0], ret = c->x[30];
    c->x[0] = 0, c->x[30] = 0x7001e662c0ull;
    f_70017a4990(c);  // (Time.frameCount)
    int k = rt_battle_frame_steps((int32_t)c->x[0]);
    int32_t before = (int32_t)LD32(self + 0x48);
    int held = 0;
    if (k < 0) turn_run(c, self, 0, 0);
    else if (k == 0) held = turn_run(c, self, 1, 0) > 0;
    else if (turn_run(c, self, 0, k - 1) == 0)  // (not rewritten: the rest of the steps one by one, as the game)
        for (int i = 1; i < k; i++) turn_run(c, self, 0, 0);
    rt_battle_turn_note(self, before, (int32_t)LD32(self + 0x48), (int32_t)LD32(self + 0x4c), held);
    c->x[30] = ret;
}

// ---- (since 0.57.0) The battle's gates (runtime/hle/battle_rate.c says what and why): the generator wraps the calls to
// BattleMenuManager.update and BattleEvent.is_exec_event (tools/patches.py, SMRPG_PATCHES: one site number each) and the
// entry of BattleMotion.late_update in these. Above 60 Hz, on a frame without a logic step the call doesn't run; on one
// with steps it runs once, the menus with the presses seen since their last update and Unity's frame times covering
// that time. At 60 Hz, not paced or with the gate off (rt_battle_steps_now -1): the call, as the game makes it.
extern int rt_battle_steps_now(int kind, int frame);
extern void rt_battle_gate_note(int kind, int ran);
extern void rt_battle_menu_input(int run, uint64_t *npad, uint64_t *b, uint64_t *p);
void f_70017a4800(Cpu *c);  // UnityEngine.Time.get_unscaledDeltaTime (replaced below)

static float g_frame_time_scale;          // > 0 while a gated menu update runs: Unity's frame times x this
static uint64_t g_menu_npad, g_menu_b, g_menu_p;  // the controller snapshot as it was, to give back after the menus
static int g_menu_wrote;
static uint8_t g_event_last[8];           // per call site: what the events' check answered on its last real run

// the steps of this Unity frame for gate `kind`. The gated call's arguments (x0-x8) and its return address survive the
// call to Time.frameCount.
static int gate_steps(Cpu *c, int kind, uint64_t site) {
    uint64_t sv[9], ret = c->x[30];
    memcpy(sv, c->x, sizeof sv);
    c->x[0] = 0, c->x[30] = site + 4;
    f_70017a4990(c);  // (Time.frameCount)
    int k = rt_battle_steps_now(kind, (int32_t)c->x[0]);
    memcpy(c->x, sv, sizeof sv);
    c->x[30] = ret;
    return k;
}

// site 0-3: the menus' calls; 10-16: the events' check (site - 10 = its slot in g_event_last); 20: BattleMotion's late
// update (at its entry); 30: a battle flow's MoveNext (at its entry). 1 = make the call, 0 = skip it.
int ov_battle_gate(Cpu *c, int site, uint64_t addr) {
    int kind = site < 10 ? 0 : site < 20 ? 1 : site < 30 ? 2 : 3;
    int k = gate_steps(c, kind, addr);
    if (kind == 0 && k >= 0) {  // (the latch looks at every frame, run or not)
        uint64_t b = 0, p = 0;
        rt_battle_menu_input(k > 0, &g_menu_npad, &b, &p);
        if (k > 0 && g_menu_npad) {
            uint64_t ob = LD64(g_menu_npad + 8), op = LD64(g_menu_npad + 0x28);
            ST64(g_menu_npad + 8, b), ST64(g_menu_npad + 0x28, p);
            g_menu_b = ob, g_menu_p = op, g_menu_wrote = 1;
        }
        if (k > 0) {  // (Unity's times for this frame cover the menus' k steps of 1/60 s)
            uint64_t sv[9], ret = c->x[30];
            memcpy(sv, c->x, sizeof sv);
            c->x[30] = addr + 4;
            f_70017a4800(c);
            float dt = sreg(c, 0);
            memcpy(c->x, sv, sizeof sv);
            c->x[30] = ret;
            float s = dt > 0.0005f ? (float)k / 60.0f / dt : 1.0f;
            g_frame_time_scale = s < 0.5f ? 0.5f : s > 8.0f ? 8.0f : s;
        }
    }
    if (k >= 0) rt_battle_gate_note(kind, k > 0);
    return k != 0;
}

// after the gated call (or in its place): the menus' snapshot and times back; the events' check answers on a frame
// without a step what it answered on the last one with a step, so the flow sees what the logic last saw
void ov_battle_gate_done(Cpu *c, int site, int ran) {
    if (site < 10) {
        if (g_menu_wrote) ST64(g_menu_npad + 8, g_menu_b), ST64(g_menu_npad + 0x28, g_menu_p);
        g_menu_wrote = 0, g_frame_time_scale = 0;
    } else if (site < 20) {
        int i = (site - 10) & 7;
        if (ran) g_event_last[i] = (uint8_t)(c->x[0] & 1);
        else c->x[0] = g_event_last[i];
    }
}

// No touch battles (tools/patches.py, the jump into StartBattle(int encounterId); runtime/hle/cheats_smrpg.c): can that
// encounter be escaped? Asks the game, EncounterData.GetData(int) (a static row lookup; null when there is no such row)
// and reads EncounterData._can_escape (+0x30). The patch is at a tail jump: x0 is the id, x30 the ORIGINAL caller's
// return address (StartBattle(int) returns to it), and the other argument registers are live too, so the whole
// register file is saved and put back around the guest call. Returns 1 (can be escaped), 0 (cannot), -1 (no row).
void f_7001c2dc60(Cpu *c);  // EncounterData.GetData(int encounter_id)
int ov_touch_can_escape(Cpu *c, int id) {
    Cpu saved = *c;
    c->x[0] = (uint32_t)id;
    c->x[30] = 0x7001b29c6cull;  // (the tail jump itself)
    f_7001c2dc60(c);
    uint64_t row = c->x[0];
    int r = row >= 0x10000 ? (LD8(row + 0x30) ? 1 : 0) : -1;
    *c = saved;
    return r;
}

// main 0x70017a4780 = UnityEngine.Time.get_deltaTime and main 0x70017a4800 = get_unscaledDeltaTime: as the game's (the
// engine's function, found by name once and kept at 0x7003cb4140 / 0x7003cb4150); 1/60 s inside a paced battle step
// (g_in_step), and times g_frame_time_scale while a gated menu update runs (only the game's code sees it: the engine
// reads its own value).
void f_70000c40f0(Cpu *c);  // (il2cpp: an internal call by name)

// ---------------------------------------------------------------- World Map above 60 FPS (issue #20)
#define WM_N 8
#define WM_STEP 16666667ull
static uint64_t wm_key[WM_N], wm_last[WM_N];   // wm_last: the time of the last whole step

static int wm_slot(uint64_t iter) {
    int i, oldest = 0;
    for (i = 0; i < WM_N; i++) if (wm_key[i] == iter) return i;
    for (i = 1; i < WM_N; i++) if (wm_last[i] < wm_last[oldest]) oldest = i;
    wm_key[oldest] = iter; wm_last[oldest] = 0;
    return oldest;
}

// Advance a world map integer counter by real time.
// Returns the number of whole 60 Hz steps to add to the counter.
// The 100 ms threshold is only for detecting NEW or STALE iterators.
// On first call or stale: set last = now, advance by exactly 1 step.
// Otherwise: advance by the whole 60 Hz steps elapsed and keep the remainder.
uint32_t ov_worldmap_step(uint64_t iter) {      // option on, at the add
    uint64_t now = plat_now_ns(); int i = wm_slot(iter); uint64_t d = now - wm_last[i];
    if (!wm_last[i] || d > 100000000ull) { wm_last[i] = now; return 1; }   // new or stale: one step, as at 60
    uint64_t steps = d / WM_STEP; wm_last[i] += steps * WM_STEP; return (uint32_t)steps;
}

// Fraction for smooth float conversion: leftover after the last whole step / 16.67 ms.
// Stays between 0 and < 1 (capped at 0.999f when a full step elapsed).
float ov_worldmap_frac(uint64_t iter) {         // option on, at the scvtf just after
    for (int i = 0; i < WM_N; i++) if (wm_key[i] == iter && wm_last[i]) {
        uint64_t d = plat_now_ns() - wm_last[i]; return d >= WM_STEP ? 0.999f : (float)d / (float)WM_STEP; }
    return 0.0f;
}

void ov_worldmap_log_timing(const char *phase, const char *event, uint64_t time_ns) {
    // Only log when LARECOMP_LOG_WORLDMAP=1 is set (cached once). Wall-clock ms only: the patched sites must
    // not call into the game for a frame count (that would clobber registers the coroutine still needs).
    static int log_on = -1;
    if (log_on < 0) log_on = getenv("LARECOMP_LOG_WORLDMAP") != NULL;
    if (!log_on) return;
    static uint64_t walk_start_ns = 0;
    static uint64_t cam_start_ns = 0;

    if (strcmp(phase, "walk") == 0) {
        if (strcmp(event, "start") == 0) {
            walk_start_ns = time_ns;
            fprintf(stderr, "[worldmap] walk start: time=%.3f ms\n", time_ns / 1e6);
        } else if (strcmp(event, "end") == 0 && walk_start_ns) {
            double ms = (time_ns - walk_start_ns) / 1e6;
            fprintf(stderr, "[worldmap] walk end: time=%.3f ms\n", ms);
            walk_start_ns = 0;
        }
    } else if (strcmp(phase, "camera") == 0) {
        if (strcmp(event, "start") == 0) {
            cam_start_ns = time_ns;
            fprintf(stderr, "[worldmap] camera start: time=%.3f ms\n", time_ns / 1e6);
        } else if (strcmp(event, "end") == 0 && cam_start_ns) {
            double ms = (time_ns - cam_start_ns) / 1e6;
            fprintf(stderr, "[worldmap] camera end: time=%.3f ms\n", ms);
            cam_start_ns = 0;
        }
    }
}
// LARECOMP_DT_SITES=1 (tests): in a battle, who reads Unity's frame time (the call's return address), how often, inside
// a paced logic step or not, and the average value; a line per site every 10 s.
extern int g_in_step;
static void dt_site_note(uint64_t site, int unscaled, float v) {
    static int on = -1;
    static struct { uint64_t site; int un, step; uint64_t n; double sum; } t[256];
    static int nt;
    static uint64_t t0;
    if (on < 0) on = getenv("LARECOMP_DT_SITES") && atoi(getenv("LARECOMP_DT_SITES")) != 0;
    if (!on) return;
    uint64_t s = rt_battle_statics();
    if (!s || !LD64(s + 0x10)) return;
    int st = g_in_step, i;
    for (i = 0; i < nt; i++)
        if (t[i].site == site && t[i].un == unscaled && t[i].step == st) break;
    if (i == nt && nt < 256) t[nt].site = site, t[nt].un = unscaled, t[nt].step = st, t[nt].n = 0, t[nt].sum = 0, nt++;
    if (i < nt) t[i].n++, t[i].sum += v;
    uint64_t now = plat_now_ns();
    if (!t0) t0 = now;
    if (now - t0 >= 10000000000ull) {
        for (int j = 0; j < nt; j++)
            fprintf(stderr, "[dtsite] %#llx %s %s: %llu calls in %.1f s, %.3f ms average\n",
                    (unsigned long long)t[j].site, t[j].un ? "unscaled" : "deltaTime",
                    t[j].step ? "in a step" : "per frame", (unsigned long long)t[j].n, (now - t0) / 1e9,
                    t[j].n ? t[j].sum * 1000 / t[j].n : 0.0);
        nt = 0, t0 = now;
    }
}
// LARECOMP_STEP_DT=0 (tests): the steps read Unity's frame time as it is (as before), for comparison
static int step_dt_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("LARECOMP_STEP_DT") || atoi(getenv("LARECOMP_STEP_DT")) != 0;
    return on;
}
static void time_icall(Cpu *c, uint64_t cache, uint64_t name, uint64_t ra) {
    uint64_t fn = LD64(cache);
    if (!fn) {
        uint64_t ret = c->x[30];
        c->x[0] = name, c->x[30] = ra;
        f_70000c40f0(c);
        fn = c->x[0];
        ST64(cache, fn);
        c->x[30] = ret;
    }
    uint64_t site = c->x[30];
    c->pc = fn;
    rt_dispatch(c);
    if (g_in_step && step_dt_on()) set_sreg(c, 0, 1.0f / 60.0f);  // (a paced logic step: the console's frame)
    else if (g_frame_time_scale > 0) set_sreg(c, 0, sreg(c, 0) * g_frame_time_scale);
    dt_site_note(site, cache == 0x7003cb4150ull, sreg(c, 0));
}
void f_70017a4780(Cpu *c) { time_icall(c, 0x7003cb4140ull, 0x700299104aull, 0x70017a47b0ull); }
void f_70017a4800(Cpu *c) { time_icall(c, 0x7003cb4150ull, 0x70029fb8b5ull, 0x70017a4830ull); }
