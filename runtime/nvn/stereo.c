// (SMRPG) Stereoscopic 3D: the per-eye camera and the auto-convergence. See stereo.h for how the parts fit together.
#include "stereo.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../rt.h"
#include "../settings.h"

// The separation, as the parallax it gives: how far apart a point lands in the two eyes' images, as a share of the
// screen's width (what is infinitely far away gets the whole of it, 2 |k| / 2).
// "3D depth" (0..100) is the parallax the scene's far part gets behind the screen's plane: 2% of the width at 100.
// With a fixed camera pair that is also what infinity gets. With auto-convergence the pair is also spread to fit the
// scene: this game looks at small scenes from far away through a long lens (a room 40 to 50 units from the camera),
// where a pair that gives infinity 1% gives the room's far wall a tenth of that - flat. The pair is spread until the
// scene's bulk has the asked parallax, up to STEREO_SPREAD times, and never past what infinity may get: a backdrop or
// a sky behind a small scene would otherwise land further apart than the viewer's eyes are (on a 55-inch screen 5% of
// the width is 6 cm), which they cannot follow.
#define STEREO_DEPTH_PARALLAX 0.02f
#define STEREO_SPREAD 6.0f
static float sep_base(int depth) { return STEREO_DEPTH_PARALLAX * (float)(depth < 0 ? 0 : depth > 100 ? 100 : depth) / 100.0f; }
static float sep_limit(int depth) { return 0.05f * (0.5f + (float)(depth < 0 ? 0 : depth > 100 ? 100 : depth) / 100.0f); }
// "Convergence" (auto off), 0..100: the screen's plane from 3 to 300 of the game's world units away, evenly in ratio
// (the field's camera is some 40 to 50 from Mario, a cutscene's 100 to 300 from its scene: the default, 50, puts the
// screen's plane 30 away - the field a little behind the screen)
static float conv_of_setting(int v) { return 3.0f * powf(10.0f, (float)v / 50.0f); }

static struct {
    int mode, eye;
    bool swap, auto_on;
    float sep;          // |k|
    float conv;         // c, the convergence in use
    double target;      // (auto) where the latest depth grid says it should be
    double spread;      // (auto) ... and how many times the base separation fits the scene
    bool have_target;
    double fast;        // (auto) seconds left of catching up fast, after a camera cut
    // (auto) A camera cut: the convergence of the shot before means nothing for this one (a landscape 1000 away,
    // then a room 45 away: the room would jump 20 times the separation out of the screen). From the cut's own frame on
    // there is no separation - both eyes get the same picture - until the depth of the new shot is back (the grid
    // of a frame from the cut on); then the convergence is the new shot's at once and the separation comes back in.
    bool hold;
    uint64_t hold_tag;  // (the frame of the cut)
    double hold_left;   // (seconds before it is given up: a shot that draws no depth)
    double flat;        // the depth of a picture that is all at one depth (a movie on a plane), or 0
    double near3[3], spread3[3];  // (auto) the last three grids' answers: the middle one is used (stereo_depth_grid)
    int n3;
    float zoom;         // how much closer both eyes look, so that neither sees past the game's own picture (stereo_patch)
    uint64_t frame;     // frames ended so far: the tag of the frame being drawn
    bool cam_ok, prev_ok;
    double cam_pos[3], cam_fwd[3], prev_pos[3], prev_fwd[3], cam_lens, prev_lens;
    bool off_nomem;     // (stereo_off_nomem) 3D is off for memory until the player chooses again
    int off_latched;    // the setting's value when it went off (choosing that again does not re-arm it)
    uint64_t allocs;    // (tests) 3D reservations counted for LARECOMP_STEREO_FAIL_ALLOC
} S = {.conv = 10.0f, .spread = 1.0};

// the cameras of the last frames, by frame: a depth grid comes back a few frames after it was taken
static struct { uint64_t tag; double a, b; bool minus_one, ok; } cam_ring[8];

bool stereo_on(void) { return S.mode != STEREO_OFF; }
int stereo_mode(void) { return S.mode; }

// (tests) LARECOMP_STEREO=<mode>: whatever the settings say; -1 without one
static int mode_env(void) {
    static int v = -2;
    if (v == -2) {
        const char *e = getenv("LARECOMP_STEREO");
        int n = e && *e ? atoi(e) : -1;
        v = n >= STEREO_OFF && n <= STEREO_SBS_FULL ? n : -1;
    }
    return v;
}

int stereo_mode_wanted(void) {
    if (S.off_nomem && g_settings.stereo_mode == S.off_latched) return STEREO_OFF;
    return mode_env() >= 0 ? mode_env() : g_settings.stereo_mode;
}
int stereo_eye(void) { return S.eye; }
void stereo_set_eye(int eye) { S.eye = eye; }
bool stereo_swapped(void) { return S.swap; }
float stereo_convergence(void) { return S.conv; }
void stereo_state(float o[STEREO_STATE_N]) {
    const double v[STEREO_STATE_N] = {S.mode, S.sep * 100.0, S.conv, S.zoom * 100.0, S.target, S.spread, S.hold, S.cam_ok,
                                      S.cam_pos[0], S.cam_pos[1], S.cam_pos[2], S.cam_fwd[0], S.cam_fwd[1], S.cam_fwd[2]};
    for (int i = 0; i < STEREO_STATE_N; i++) o[i] = (float)v[i];
}
void stereo_state_text(const float s[STEREO_STATE_N], char *out, size_t size) {
    snprintf(out, size, "mode %.0f sep %.3f%% conv %.3f zoom %.3f%% target %.3f spread %.2f%s; camera%s %.3f %.3f %.3f looking %.4f %.4f %.4f",
             s[0], s[1], s[2], s[3], s[4], s[5], s[6] != 0 ? " HOLD" : "", s[7] != 0 ? "" : " (none this frame)", s[8], s[9], s[10], s[11], s[12], s[13]);
}
uint64_t stereo_depth_tag(void) { return S.frame; }
bool stereo_camera_noted(void) { return S.cam_ok; }

// (memory failure mid-frame) the game goes on in 2D: this frame's right eye is skipped by the caller, and from the
// next frame stereo_frame_end keeps the mode off until the player chooses 3D again (a different setting value than
// the one latched here: another mode, or off and on again). Once, per arming.
void stereo_off_nomem(const char *what) {
    if (S.off_nomem) return;
    S.off_nomem = true;
    S.off_latched = g_settings.stereo_mode;
    LOG("[stereo] off: no memory for %s (3D stays off until you choose it again)\n", what);
}

// (tests) LARECOMP_STEREO_FAIL_ALLOC=<n>: pretend the n-th 3D reservation failed (n from 1; 0 or unset: never).
// Called in place of each reservation of the undo log/bytes and of the forked backends and their table, in call
// order, so a test can fail each site in turn. Off (3D off) nothing calls it: no new code runs in 2D.
bool stereo_fail_alloc(void) {
    static uint64_t fail_at;
    static bool asked;
    if (!asked) {
        asked = true;
        const char *e = getenv("LARECOMP_STEREO_FAIL_ALLOC");
        fail_at = e && *e ? (uint64_t)atoll(e) : 0;
        if (fail_at) LOG("[stereo] test: reservation %llu will fail (LARECOMP_STEREO_FAIL_ALLOC)\n", (unsigned long long)fail_at);
    }
    return fail_at && ++S.allocs == fail_at;
}

void stereo_eye_params(int eye, float *k, float *c) {
    *k = eye ? S.sep : -S.sep;
    *c = S.conv;
}

bool stereo_frame_end(double dt) {
    bool was = S.mode != STEREO_OFF;
    // (tests) LARECOMP_STEREO=<mode> (mode_env), LARECOMP_STEREO_DEPTH=<0..100>, LARECOMP_STEREO_CONV=<world units,
    // fixed>: whatever the settings say
    static int env_read, env_depth = -1;
    static float env_conv = -1;
    if (!env_read) {
        env_read = 1;
        const char *e;
        if ((e = getenv("LARECOMP_STEREO_DEPTH")) && *e) env_depth = atoi(e);
        if ((e = getenv("LARECOMP_STEREO_CONV")) && *e) env_conv = (float)atof(e);
    }
    S.mode = mode_env() >= 0 ? mode_env() : g_settings.stereo_mode;
    if (S.off_nomem) {  // (stereo_off_nomem) off until the player chooses again: a setting value other than the one
        // latched when it went off (another mode, or off and on again); LARECOMP_STEREO alone does not re-arm it
        if (g_settings.stereo_mode != S.off_latched) S.off_nomem = false;
        else S.mode = STEREO_OFF;
    }
    S.swap = g_settings.stereo_swap;
    int depth = env_depth >= 0 ? env_depth : g_settings.stereo_depth;
    float base = sep_base(depth);
    S.auto_on = g_settings.stereo_auto && env_conv <= 0;
    if (dt < 0) dt = 0;
    if (dt > 0.25) dt = 0.25;
    if (!S.auto_on) {
        // (a picture all at one depth - a movie - sits at the screen whatever the fixed distance is)
        S.conv = env_conv > 0 ? env_conv : S.flat > 0 ? (float)S.flat : conv_of_setting(g_settings.stereo_conv);
        S.sep = base;
        S.have_target = false;
        S.hold = false;
    } else if (S.hold) {
        S.sep = 0;
        S.hold_left -= dt;
        if (S.hold_left <= 0) S.hold = false;
    } else if (!S.have_target || !(S.target > 0)) {
        if (!was) S.sep = 0;  // (just turned on: in from flat once the scene's depth is known)
    } else {
        // towards the target, the convergence in ratio (twice as far and half as far are the same step), with a time
        // constant: slow enough that a character walking up to the camera does not make the depth pump; the separation
        // faster while it comes back in after a cut
        double a = 1.0 - exp(-dt / 0.35), as = 1.0 - exp(-dt / (S.fast > 0 ? 0.12 : 0.35));
        S.conv = (float)exp(log((double)S.conv) + a * (log(S.target) - log((double)S.conv)));
        S.fast = S.fast > dt ? S.fast - dt : 0;
        double want = (double)base * S.spread, lim = sep_limit(depth);
        if (want > lim) want = lim;
        if (want < base) want = base;
        S.sep += (float)(as * (want - (double)S.sep));
    }
    if (!(S.conv > 0.01f)) S.conv = 0.01f;
    {   // The eye's camera sees k (1 - c / d) of the half width past one edge of the game's picture, where the game
        // draws what it likes: it leaves out what its own camera does not see (in a battle in Bowser's Keep a
        // statue's base just left of the picture came and went, a dark wedge at the left edge for a frame or two).
        // Both eyes look that much closer instead: quickly when more is needed, slowly back.
        // By the separation alone (what infinity gets), not by how far this picture reaches: that was tried, and one
        // depth grid in ten that came back different (a player's recording of a battle: the far wall jumped for two
        // frames, six times a second) pumped the whole picture in and out.
        double need = (double)S.sep;
        double az = 1.0 - exp(-dt / 0.35);
        S.zoom += (float)(az * (need - (double)S.zoom));
        if (S.mode == STEREO_OFF) S.zoom = 0;
    }
    S.prev_ok = S.cam_ok;
    memcpy(S.prev_pos, S.cam_pos, sizeof S.prev_pos);
    memcpy(S.prev_fwd, S.cam_fwd, sizeof S.prev_fwd);
    S.prev_lens = S.cam_lens;
    S.cam_ok = false;
    S.frame++;
    S.eye = 0;
    if (was != (S.mode != STEREO_OFF))
        LOG("[stereo] 3D %s (mode %d, separation %.2f%% of the width, convergence %s)\n", S.mode ? "on" : "off", S.mode,
            S.sep * 100.0f, S.auto_on ? "automatic" : "fixed");
    return was && S.mode == STEREO_OFF;
}

// ---- matrices (math form: clip = M v, rows 0, 1, 3 = x, y, w)
static bool m4_load(const float *p, int layout, double m[4][4]) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            float v = layout ? p[c * 4 + r] : p[r * 4 + c];
            if (!isfinite(v) || fabsf(v) > 1e7f) return false;
            m[r][c] = v;
        }
    return true;
}
static void m4_store(float *p, int layout, double m[4][4]) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            if (layout) p[c * 4 + r] = (float)m[r][c];
            else p[r * 4 + c] = (float)m[r][c];
        }
}
static double dot3(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// A perspective camera of the screen's shape: its w row (the view depth) has length 1 over x, y, z, and the x and y
// rows, with their part along the view direction taken off (a subpixel jitter, an off-centre frustum), are
// perpendicular and in the screen's proportion. A projection alone (the camera at the origin) and a view-projection
// both pass; an orthographic one (the interface, the sun's shadow map: w does not depend on the position), a
// matrix with another proportion (a spot light's shadow map) and bones do not. 16:9 passes on any screen: the game
// keeps some cameras there when the screen is wider.
// CAM_MIRROR: the camera a water surface's reflection is drawn with - the game's, mirrored in the level of the water,
// its near plane laid on that level (Unity's oblique projection: nothing under the water is in the reflection).
enum { CAM_NONE, CAM_VIEW, CAM_MIRROR };
static int is_camera(double m[4][4], double aspect) {
    double s = sqrt(dot3(m[3], m[3]));
    if (fabs(s - 1) > 0.02) return CAM_NONE;
    double f[3] = {m[3][0] / s, m[3][1] / s, m[3][2] / s}, x[3], y[3];
    // The z row depends on the position through the view depth alone: over x, y, z it is along the w row (or zero).
    // Without this, 16 floats astride an object's two matrices passed for some objects - the last column of
    // object-to-world (x, y, z, 1) then three of world-to-object: a w row of (1, 0, 0, 0) and, turned or scaled the
    // right way, x and y rows in the screen's proportion. Their eye's "camera" then bent the normals of those
    // objects: highlights on some of the hexagonal tiles of the bridge to Bowser's Keep, others in each eye.
    // A w row that is exactly one axis with nothing added (the view depth is one coordinate, as it is) is a projection
    // alone, which reads z and has x and y each from its own coordinate (and z, off-centre). The same 16 floats astride
    // two matrices of something flat (the battle's command labels: the interface's quads, turned about z only) have
    // such a row too - (1, 0, 0, 0), or (0, 0, 1, 0) starting a column earlier - and passed: the labels got a depth of
    // their own, behind the character they are drawn over.
    if (m[3][3] == 0 && ((m[3][0] == 0) + (m[3][1] == 0) + (m[3][2] == 0)) == 2 &&
        (m[3][2] == 0 || m[0][1] != 0 || m[1][0] != 0 || m[0][3] != 0 || m[1][3] != 0))
        return CAM_NONE;
    double zc[3] = {m[2][1] * f[2] - m[2][2] * f[1], m[2][2] * f[0] - m[2][0] * f[2], m[2][0] * f[1] - m[2][1] * f[0]};
    int kind = CAM_VIEW;
    if (dot3(zc, zc) > 0.02 * 0.02 * dot3(m[2], m[2])) {
        // (the one exception: the near plane - clip z = w, the depth is reversed - is a level one)
        double n[3] = {m[2][0] - m[3][0], m[2][1] - m[3][1], m[2][2] - m[3][2]};
        if (fabs(n[1]) < 0.02 || fabs(n[0]) > 0.002 * fabs(n[1]) || fabs(n[2]) > 0.002 * fabs(n[1])) return CAM_NONE;
        kind = CAM_MIRROR;
    }
    double dx = dot3(m[0], f), dy = dot3(m[1], f);
    for (int i = 0; i < 3; i++) x[i] = m[0][i] - dx * f[i], y[i] = m[1][i] - dy * f[i];
    double lx = sqrt(dot3(x, x)), ly = sqrt(dot3(y, y));
    if (lx < 1e-4 || ly < 1e-4 || fabs(dot3(x, y)) / (lx * ly) > 0.02) return CAM_NONE;
    double cot = ly / s;  // (1 / tan of half the vertical field of view: 1.4 to 160 degrees)
    if (cot < 0.17 || cot > 80) return CAM_NONE;
    double pr = ly / lx;
    if (aspect > 0 && fabs(pr / aspect - 1) < 0.04) return kind;
    return fabs(pr / (16.0 / 9.0) - 1) < 0.04 ? kind : CAM_NONE;
}

static bool m4_inverse(double m[4][4], double o[4][4]) {
    const double *a = &m[0][0];
    double inv[16];
    inv[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] + a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
    inv[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] - a[8] * a[7] * a[14] - a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
    inv[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] + a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
    inv[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] - a[8] * a[6] * a[13] - a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
    inv[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] - a[9] * a[3] * a[14] - a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
    inv[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] + a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
    inv[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] - a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
    inv[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] + a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
    inv[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] + a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
    inv[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] - a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
    inv[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] + a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
    inv[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] - a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
    inv[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] - a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
    inv[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] + a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
    inv[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] - a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
    inv[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] + a[8] * a[1] * a[6] - a[8] * a[2] * a[5];
    double det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
    double mag = fabs(a[0] * inv[0]) + fabs(a[1] * inv[4]) + fabs(a[2] * inv[8]) + fabs(a[3] * inv[12]);
    if (!isfinite(det) || mag <= 0 || fabs(det) < 1e-9 * mag) return false;  // (singular, or as good as)
    for (int i = 0; i < 16; i++) {
        double v = inv[i] / det;
        if (!isfinite(v)) return false;
        o[i / 4][i % 4] = v;
    }
    return true;
}

// The 16 floats at p as one of the four things looked for (false: none)
static bool classify(const float *p, float aspect, StereoHit *h) {
    // (most of what is in a uniform buffer: vectors, zeros, affine matrices - bones, object-to-world - in either
    // layout. An affine matrix is neither a camera nor the inverse of one: no need to invert it)
    bool rows_affine = p[12] == 0 && p[13] == 0 && p[14] == 0, cols_affine = p[3] == 0 && p[7] == 0 && p[11] == 0;
    // (affine in one layout is not a camera read the other way either, though it can look like one: the interface's
    // orthographic projection, with a little z moved into its last column, read by rows has a w row of (0, 0, 1, 1)
    // and its x and y scales in the screen's proportion - the battle's command labels got a camera's parallax)
    if (rows_affine || cols_affine) return false;
    double m[4][4];
    for (int layout = 0; layout < 2; layout++) {
        if (!m4_load(p, layout, m)) continue;
        if (is_camera(m, aspect)) { h->kind = 1, h->layout = (uint8_t)layout; return true; }
    }
    double inv[4][4];
    if (!m4_load(p, 0, m) || !m4_inverse(m, inv)) return false;
    if (is_camera(inv, aspect)) { h->kind = 2, h->layout = 0; return true; }
    // (the inverse of the transpose is the transpose of the inverse)
    double t[4][4];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) t[r][c] = inv[c][r];
    if (is_camera(t, aspect)) { h->kind = 2, h->layout = 1; return true; }
    return false;
}

// What the shader does not read is whatever the memory held before: the game fills in only what its shader uses. Old
// camera matrices lie there, and three columns of one followed by an object's ambient light (which is read) passed for a
// camera: the eye's shear made that light negative, and a palm tree's leaves were black for a frame, in one eye.
static bool vec4s_read(const uint32_t *read, uint32_t off) {
    for (uint32_t v = off / 16; v < off / 16 + 4; v++)
        if (v < 256 && !(read[v / 32] & (1u << (v % 32)))) return false;
    return true;
}

int stereo_scan(const float *p, uint32_t size, float aspect, const uint32_t *read, StereoHit *out, int max) {
    int n = 0;
    for (uint32_t off = 0; off + 64 <= size && n < max;) {
        StereoHit h = {.off = (uint16_t)off};
        if (off <= 0xFFFF && vec4s_read(read, off) && classify((const float *)((const uint8_t *)p + off), aspect, &h)) {
            out[n++] = h;
            off += 64;
        } else {
            off += 16;
        }
    }
    return n;
}

void stereo_learn(StereoLearn *l, const StereoHit *hits, int n) {
    for (int i = 0; i < n; i++) {
        int j = 0;
        while (j < l->n && l->h[j].off != hits[i].off) j++;
        if (j < l->n) { l->h[j] = hits[i]; continue; }
        if (l->n < STEREO_MAX_HITS) l->h[l->n++] = hits[i];
    }
    l->sig = 0;
    for (int i = 0; i < l->n; i++) {
        uint32_t v = (uint32_t)l->h[i].off << 8 | (uint32_t)l->h[i].kind << 4 | l->h[i].layout;
        l->sig = (l->sig ^ v) * 0x9E3779B1u + 1;
    }
    if (l->scans < 255) l->scans++;
}

// row 0 += k (row 3 - c e3): the eye's camera (stereo.h)
// ... then both rows of the picture times 1 + zoom (S.zoom: the eyes stay inside the game's own picture)
static void shear(double m[4][4], double k, double c) {
    double z = 1.0 + (double)S.zoom;
    for (int j = 0; j < 4; j++) {
        m[0][j] = z * (m[0][j] + k * (m[3][j] - (j == 3 ? c : 0)));
        m[1][j] *= z;
    }
}

// The same for the camera of a reflection (CAM_MIRROR): the eye's shear is done on clip space, after the mirroring, so
// the mirrored camera sheared is the eye's camera mirrored. The water looks its reflection up at the eye's own place on
// the screen: what is reflected then lies as deep under the surface as it stands above it, as in a real pond.
bool stereo_patch(float *dst, const float *src, const StereoHit *h, float aspect, bool mirror_only, float k, float c) {
    double m[4][4];
    if (!m4_load(src, h->layout, m)) return false;
    if (h->kind == 1) {
        int kind = is_camera(m, aspect);
        if (!kind || (mirror_only && kind != CAM_MIRROR)) return false;
        shear(m, k, c);
        m4_store(dst, h->layout, m);
        return true;
    }
    double f[4][4], b[4][4];
    if (!m4_inverse(m, f)) return false;
    int kind = is_camera(f, aspect);
    if (!kind || (mirror_only && kind != CAM_MIRROR)) return false;
    shear(f, k, c);
    if (!m4_inverse(f, b)) return false;
    m4_store(dst, h->layout, b);
    return true;
}

// ---- auto-convergence
void stereo_note_camera(const float *src, const StereoHit *h, float aspect, bool minus_one) {
    if (S.cam_ok) return;
    double q[4][4], m[4][4];
    if (!m4_load(src, h->layout, q)) return;
    if (h->kind == 1) memcpy(m, q, sizeof m);
    else if (!m4_inverse(q, m)) return;
    if (is_camera(m, aspect) != CAM_VIEW) return;  // (a reflection's is not where the game looks from)
    // the position: where x, y and w are 0 (rows 0, 1 and 3, Cramer's rule)
    const double *a0 = m[0], *a1 = m[1], *a2 = m[3];
    double det = a0[0] * (a1[1] * a2[2] - a1[2] * a2[1]) - a0[1] * (a1[0] * a2[2] - a1[2] * a2[0]) + a0[2] * (a1[0] * a2[1] - a1[1] * a2[0]);
    if (fabs(det) < 1e-12) return;
    double b0 = -a0[3], b1 = -a1[3], b2 = -a2[3], pos[3];
    pos[0] = (b0 * (a1[1] * a2[2] - a1[2] * a2[1]) - a0[1] * (b1 * a2[2] - a1[2] * b2) + a0[2] * (b1 * a2[1] - a1[1] * b2)) / det;
    pos[1] = (a0[0] * (b1 * a2[2] - a1[2] * b2) - b0 * (a1[0] * a2[2] - a1[2] * a2[0]) + a0[2] * (a1[0] * b2 - b1 * a2[0])) / det;
    pos[2] = (a0[0] * (a1[1] * b2 - b1 * a2[1]) - a0[1] * (a1[0] * b2 - b1 * a2[0]) + b0 * (a1[0] * a2[1] - a1[1] * a2[0])) / det;
    double s = sqrt(dot3(m[3], m[3]));
    if (s < 1e-6) return;
    double fwd[3] = {m[3][0] / s, m[3][1] / s, m[3][2] / s};
    // along the view direction, clip depth / w is za / d + zb at the view depth d
    double za = (dot3(m[2], pos) + m[2][3]) / s, zb = dot3(m[2], fwd) / s;
    if (!isfinite(za) || !isfinite(zb) || fabs(za) < 1e-9) return;
    memcpy(S.cam_pos, pos, sizeof pos);
    memcpy(S.cam_fwd, fwd, sizeof fwd);
    S.cam_ok = true;
    int slot = (int)(S.frame % 8);
    cam_ring[slot].tag = S.frame, cam_ring[slot].a = za, cam_ring[slot].b = zb;
    cam_ring[slot].minus_one = minus_one, cam_ring[slot].ok = true;
    // A cut: the camera somewhere else, looking elsewhere or through another lens from one frame to the next, or the
    // first camera after none (a loading screen). Moving along with a character or panning is a small step per frame
    // next to the distance of what it looks at.
    double lens = sqrt(dot3(m[1], m[1]) - dot3(m[1], fwd) * dot3(m[1], fwd)) / s;
    bool cut = !S.prev_ok;
    if (S.prev_ok) {
        double d[3] = {pos[0] - S.prev_pos[0], pos[1] - S.prev_pos[1], pos[2] - S.prev_pos[2]};
        cut = sqrt(dot3(d, d)) > 0.3 * (double)S.conv || dot3(fwd, S.prev_fwd) < 0.94 ||
              (S.prev_lens > 0 && (lens > 1.15 * S.prev_lens || lens < S.prev_lens / 1.15));
    }
    S.cam_lens = lens;
    if (cut && S.auto_on) {
        S.hold = true, S.hold_tag = S.frame, S.hold_left = 0.5;
        S.sep = 0;  // (from this frame on: nothing of it has been drawn with the camera yet)
        if (getenv("LARECOMP_STEREO_LOG")) LOG("[stereo] camera cut at frame %llu (convergence was %.2f)\n", (unsigned long long)S.frame, S.conv);
    }
}

typedef struct { float d, w; } DepthSample;
static int sample_cmp(const void *a, const void *b) {
    float x = ((const DepthSample *)a)->d, y = ((const DepthSample *)b)->d;
    return x < y ? -1 : x > y;
}

// Where the screen's plane should be for this picture: at the near part of what is in it, so that the scene goes into
// the screen from there and almost nothing comes out of it towards the viewer (what does is cut by the screen's edges,
// which is what makes 3D uncomfortable), while the interface, drawn at the screen's depth, stays in front of the
// scene. "The near part" is the depth below which an eighth of the picture lies, counting the middle of the screen
// more than its edges: a few near pixels (a particle, a blade of grass at the bottom edge) do not pull it in.
void stereo_depth_grid(const float *z, int w, int h, uint64_t tag) {
    int slot = (int)(tag % 8);
    if (!cam_ring[slot].ok || cam_ring[slot].tag != tag || w <= 0 || h <= 0 || w * h > 4096) return;
    double za = cam_ring[slot].a, zb = cam_ring[slot].b;
    bool minus_one = cam_ring[slot].minus_one;
    DepthSample sm[4096];
    int n = 0;
    double total = 0, far_w = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float raw = z[y * w + x];
            double v = raw;
            if (minus_one) v = 2 * v - 1;
            double d = za / (v - zb);
            double fx = (x + 0.5) / w * 2 - 1, fy = (y + 0.5) / h * 2 - 1;
            double wt = exp(-1.2 * (fx * fx + fy * fy));
            // (nothing drawn there - the sky, the clear value - or past any scene: not part of "what is in it")
            // The clear value is exactly 0 or 1 (the far plane of a reversed or a plain depth). With an infinite far
            // plane it gives no distance, but the world map's camera has one, 1000 away: there the sea and the map are
            // drawn without depth and only the island has any, so the cleared rest read as a scene 1000 away. The screen's
            // plane went there, and the island, 38 away, came 25 times the separation out of the screen.
            if (raw == 0.0f || raw == 1.0f || !isfinite(d) || d <= 0 || d > 1e5) { far_w += wt; continue; }
            sm[n].d = (float)d, sm[n].w = (float)wt;
            total += wt;
            n++;
        }
    if (n < 16 || total < 0.05 * (total + far_w)) {  // (an empty picture: the convergence stays)
        S.flat = 0;
        return;
    }
    qsort(sm, (size_t)n, sizeof sm[0], sample_cmp);
    S.flat = far_w < 0.05 * total && sm[n - 1].d - sm[0].d < 0.005 * sm[0].d ? sm[n / 2].d : 0;
    // the depths below which 2%, an eighth and 60% of the picture lie (what was not drawn counts as farthest)
    double acc = 0, all = total + far_w, front = sm[0].d, near = sm[0].d, bulk = INFINITY;
    bool got_front = false, got_near = false;
    for (int i = 0; i < n; i++) {
        acc += sm[i].w;
        if (!got_front && acc >= 0.02 * total) front = sm[i].d, got_front = true;
        if (!got_near && acc >= 0.125 * total) near = sm[i].d, got_near = true;
        if (acc >= 0.60 * all) { bulk = sm[i].d; break; }
    }
    if (!(near > 0.01)) near = 0.01;
    // The separation that gives the scene's bulk the asked parallax: k (1 - c / d) = base at d = bulk. A scene that
    // reaches far (a landscape, a sky: the bulk at many times the convergence) needs none; a shallow one, many times
    // the base. And not so wide that the nearest part comes out of the screen by more than the far part goes in.
    double spread = isfinite(bulk) && bulk > near * 1.0001 ? 1.0 / (1.0 - near / bulk) : STEREO_SPREAD;
    if (!isfinite(bulk) || S.flat > 0) spread = 1;
    if (front < near * 0.999) {
        double out = 1.5 / (near / front - 1.0);
        if (spread > out) spread = out;
    }
    spread = spread < 1 ? 1 : spread > STEREO_SPREAD ? STEREO_SPREAD : spread;
    // The middle of the last three grids' answers is what the eyes follow: one grid that is not like its neighbours
    // (taken at another point of a frame that had one pass more) moves nothing. The first grid after a cut, just
    // below, is taken as it is.
    bool first_of_shot = S.auto_on && S.hold && tag >= S.hold_tag;
    if (first_of_shot || !S.have_target) S.n3 = 0;
    S.near3[S.n3 % 3] = near, S.spread3[S.n3 % 3] = spread;
    S.n3++;
    if (S.n3 >= 3) {
        #define MID3(a) ((a)[0] < (a)[1] ? ((a)[1] < (a)[2] ? (a)[1] : (a)[0] < (a)[2] ? (a)[2] : (a)[0]) \
                                         : ((a)[0] < (a)[2] ? (a)[0] : (a)[1] < (a)[2] ? (a)[2] : (a)[1]))
        S.target = MID3(S.near3), S.spread = MID3(S.spread3);
        #undef MID3
    } else {
        S.target = near, S.spread = spread;
    }
    if (S.auto_on) {
        if (!S.have_target && !S.hold) S.conv = (float)near;  // (the first depth there is: nothing to come from)
        if (S.hold && tag >= S.hold_tag) {  // the first depth of the shot after a cut: its convergence, at once
            if (getenv("LARECOMP_STEREO_LOG"))
                LOG("[stereo] the new shot's depth, %llu frames after the cut: convergence %.2f\n",
                    (unsigned long long)(S.frame - S.hold_tag), near);
            S.conv = (float)near;
            S.hold = false;
            S.fast = 0.5;
        } else if (!S.hold && S.have_target && S.n3 >= 3 && S.target < (double)S.conv / 3) {
            // (as a cut that was not seen as one - the camera where it was, the scene another: far out of the screen
            // with the old convergence)
            S.conv = (float)S.target;
            S.sep = 0;
            S.fast = 0.5;
        }
    }
    S.have_target = true;
    if (getenv("LARECOMP_STEREO_LOG")) {
        static int nlog;
        if (nlog++ % 30 == 0)
            LOG("[stereo] depth %dx%d: %d samples, nearest %.2f, an eighth below %.2f, bulk %.2f, farthest %.2f -> convergence "
                "%.2f (now %.2f), separation x%.2f (now %.2f%% of the width), %.2f%% closer\n", w, h, n, sm[0].d, near, bulk,
                sm[n - 1].d, S.target, S.conv, S.spread, S.sep * 100.0f, S.zoom * 100.0f);
    }
}
