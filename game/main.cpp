// JUNGLE CHASE 3D - an original gorillas-vs-monsters survival tag game for PS4 homebrew (OpenOrbis).
// UNTESTED ON A CONSOLE: it was syntax-checked, and its frames were rendered on a computer.
//
// Software-rendered 3D (the CPU draws every pixel, no GPU): z-buffered triangles, flat shading,
// distance fog, third-person camera with lag, sprint zoom and screen shake.
//
// Physics: momentum-based movement (acceleration, friction, air control, knock-back), coyote time
// and variable jump height, pushable crates and barrels, tumbling body-part ragdoll chunks,
// wading through water, bouncing particles.
//
// A match is 3 rounds. Each round:
//   Gorillas run and survive. Monsters hunt them and use special abilities.
//   A monster hit WOUNDS a gorilla (it bleeds, slower). A second hit RIPS it apart and it comes
//   back as a monster. If a gorilla is alive when the timer ends, the gorillas win.
//   If every gorilla is infected first, the monsters win. Blood is stylised and can be turned off.
//
// Controls
//   Select screen : Left/Right character, Up/Down map, Triangle blood on/off, Cross start
//   In game       : Left stick move, right stick camera, Cross jump (hold for higher),
//                   hold R1 or R2 to sprint (gorillas), Square monster ability, Options pause
//   Pause         : Cross resume, Triangle quit to menu
//   Result screens: Cross continue

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sstream>

#include <orbis/libkernel.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>

#include "graphics.h"
#include "log.h"

std::stringstream debugLogStream;

#define FRAME_WIDTH 1920
#define FRAME_HEIGHT 1080
#define FRAME_DEPTH 4

// The 3D scene is drawn at a lower resolution and enlarged. Use 3 for a faster, chunkier look.
#define RENDER_SCALE 2
#define RW (FRAME_WIDTH / RENDER_SCALE)
#define RH (FRAME_HEIGHT / RENDER_SCALE)

static const int W = FRAME_WIDTH;
static const int H = FRAME_HEIGHT;

static float ARENA_W = 5000.0f;
static float ARENA_D = 3500.0f;
static float ROUND_SECONDS = 90.0f;
static int TOTAL_ROUNDS = 3;
#define MAX_ENT 12
#define GRID_MAXW 144
#define GRID_MAXH 80
static int NUM_ENT = 8; // players + bots in the current match (set by the solo setup screen)
static const int NUM_TYPES = 4;
static const float RAD = 40.0f;
static const float STEP = 26.0f;
static const float GRAV = 2300.0f;
static const float JUMP_V = 900.0f;
static const float TAG_DIST = 125.0f;
static const float WALL_H = 320.0f;
static const float CEIL_H = 320.0f;

enum { MAP_JUNGLE = 0, MAP_BACKROOMS = 1, MAP_LOBBY = 2, MAP_FACTORY = 3, NUM_MAPS = 4 };
static const char *MAP_NAMES[NUM_MAPS] = {"JUNGLE", "BACKROOMS", "LEVEL 0 LOBBY", "FACTORY"};
enum { T_GOR_BROWN = 0, T_GOR_BLUE, T_GOR_GREEN, T_RIPPER };
enum GameState { STATE_TITLE, STATE_SELECT, STATE_MULTI, STATE_LAN, STATE_LANHOST, STATE_LANJOIN, STATE_SETTINGS, STATE_PLAY, STATE_RESULT, STATE_FINAL };

static const char *TYPE_NAMES[NUM_TYPES] = {"BROWN GORILLA", "BLACK GORILLA", "SILVERBACK", "RIPPER"};
static const char *TYPE_INFO[NUM_TYPES] = {"RUN JUMP AND SURVIVE", "RUN JUMP AND SURVIVE", "RUN JUMP AND SURVIVE",
                                           "SQUARE: PUNCH   CIRCLE: RIP APART"};
static const float PUNCH_CD = 0.7f, RIP_CD = 5.0f, PUNCH_T = 0.42f, RIP_T = 0.7f;

static float gameTime = 0.0f;
static float lastDt = 0.016f;
static int mapId = MAP_JUNGLE;
static int chosenMap = MAP_JUNGLE;
static bool bloodOn = true;

// ---------------------------------------------------------------------------
// Basics
// ---------------------------------------------------------------------------
struct Vec3 { float x, y, z; };

static unsigned int rngState = 12345u;
static float frand()
{
    rngState = rngState * 1664525u + 1013904223u;
    return (float)((rngState >> 8) & 0xFFFF) / 65535.0f;
}
static int irand(int n) { int v = (int)(frand() * n); return v >= n ? n - 1 : v; }
static float frange(float a, float b) { return a + (b - a) * frand(); }

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static float wrapAngle(float a)
{
    while (a > 3.14159265f) a -= 6.2831853f;
    while (a < -3.14159265f) a += 6.2831853f;
    return a;
}
static float approach(float cur, float target, float rate, float dt)
{
    return cur + (target - cur) * clampf(rate * dt, 0.0f, 1.0f);
}

static uint8_t u8(float v) { return (uint8_t)clampf(v, 0.0f, 255.0f); }
static Color mulC(Color c, float k) { return {u8(c.r * k), u8(c.g * k), u8(c.b * k)}; }
static Color lerpC(Color a, Color b, float t)
{
    return {u8(a.r + (b.r - a.r) * t), u8(a.g + (b.g - a.g) * t), u8(a.b + (b.b - a.b) * t)};
}

static const Color TYPE_COLORS[NUM_TYPES] = {{86, 62, 46}, {44, 46, 52}, {126, 124, 118}, {82, 66, 74}};

static const Color BLOOD = {172, 18, 24};
static const Color BLOOD_DARK = {108, 10, 16};

// ---------------------------------------------------------------------------
// Text: smooth anti-aliased font drawn from a signed-distance-field atlas (font_data.h)
// ---------------------------------------------------------------------------
#include "font_data.h"

// "px" is the old 5x7 grid scale, kept so existing layouts still work: cap height is about 7*px.
static float fontScale(int px) { return (float)px * 7.0f / FONT_CAP; }
static const float TRACKING = 1.6f; // extra letter spacing, in font units

static int textWidth(const char *s, int px)
{
    float sc = fontScale(px), w = 0.0f;
    for (; *s; s++)
    {
        int ci = (unsigned char)*s - FONT_FIRST;
        if (ci < 0 || ci >= FONT_COUNT) ci = '?' - FONT_FIRST;
        w += (FONT_ADV[ci] + TRACKING) * sc;
    }
    return (int)w;
}

static float sdfSample(const uint8_t *g, float u, float v)
{
    int x0 = (int)floorf(u), y0 = (int)floorf(v);
    float fx = u - x0, fy = v - y0;
    if (x0 < 0) { x0 = 0; fx = 0; } if (y0 < 0) { y0 = 0; fy = 0; }
    int x1 = x0 + 1, y1 = y0 + 1;
    if (x1 >= FONT_CELL) { x1 = FONT_CELL - 1; x0 = x1; }
    if (y1 >= FONT_CELL) { y1 = FONT_CELL - 1; y0 = y1; }
    float a = g[y0 * FONT_CELL + x0] * (1 - fx) + g[y0 * FONT_CELL + x1] * fx;
    float b = g[y1 * FONT_CELL + x0] * (1 - fx) + g[y1 * FONT_CELL + x1] * fx;
    return a * (1 - fy) + b * fy;
}

// Renders one glyph into an 8-bit coverage buffer (keeps the larger of old/new value).
// edge = SDF level of the outline (128 = exact glyph edge, lower = grown/bolder), soft = extra blur in SDF units.
static void glyphToBuf(uint8_t *buf, int bw, int bh, const uint8_t *g, float ox, float oy, float scale, float edge, float alphaMul, float soft)
{
    int x0 = (int)floorf(ox), y0 = (int)floorf(oy);
    int n = (int)ceilf(FONT_CELL * scale) + 1;
    float inv = 1.0f / scale;
    float band = fmaxf(soft, 127.0f / FONT_SPREAD * inv);
    for (int y = 0; y < n; y++)
    {
        int by = y0 + y;
        if (by < 0 || by >= bh) continue;
        for (int x = 0; x < n; x++)
        {
            int bx = x0 + x;
            if (bx < 0 || bx >= bw) continue;
            float u = (bx + 0.5f - ox) * inv - 0.5f, v = (by + 0.5f - oy) * inv - 0.5f;
            if (u < -1 || v < -1 || u > FONT_CELL || v > FONT_CELL) continue;
            float a = (sdfSample(g, u, v) - edge) / band + 0.5f;
            if (a <= 0.0f) continue;
            if (a > 1.0f) a = 1.0f;
            uint8_t av = (uint8_t)(a * alphaMul * 255.0f);
            uint8_t &d = buf[by * bw + bx];
            if (av > d) d = av;
        }
    }
}

// Rendered strings are cached: the SDF maths runs once per (text, size), later frames just blend the cached coverage.
struct TextEntry
{
    unsigned int key;
    int px, bw, bh, offX, offY, lastUse;
    uint8_t *shadow, *fill;
    short *rowMin, *rowMax;
};
#define TEXT_CACHE 72
static TextEntry textCache[TEXT_CACHE];
static int textTick = 0;

static unsigned int textKey(const char *s, int px)
{
    unsigned int h = 2166136261u ^ (unsigned int)px;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h ? h : 1u;
}

static TextEntry *textGet(const char *s, int px)
{
    unsigned int key = textKey(s, px);
    TextEntry *free_ = NULL, *lru = &textCache[0];
    for (int i = 0; i < TEXT_CACHE; i++)
    {
        TextEntry &e = textCache[i];
        if (e.key == key && e.px == px) { e.lastUse = ++textTick; return &e; }
        if (!e.key) { if (!free_) free_ = &e; }
        else if (e.lastUse < lru->lastUse) lru = &e;
    }
    TextEntry *e = free_ ? free_ : lru;
    if (e->key) { free(e->shadow); free(e->fill); free(e->rowMin); free(e->rowMax); }

    float sc_ = fontScale(px);
    float so = fmaxf(1.0f, px * 0.45f);
    int total = textWidth(s, px);
    int pad = (int)ceilf(FONT_SPREAD * sc_) + 2;
    e->key = key;
    e->px = px;
    e->offX = -pad;
    e->offY = -(int)ceilf((FONT_ASC - FONT_CAP + FONT_SPREAD) * sc_) - 2;
    e->bw = total + 2 * pad + (int)so + 4;
    e->bh = (int)ceilf(FONT_CELL * sc_) + (int)so + 6;
    e->shadow = (uint8_t *)calloc((size_t)e->bw * e->bh, 1);
    e->fill = (uint8_t *)calloc((size_t)e->bw * e->bh, 1);
    e->rowMin = (short *)malloc(sizeof(short) * e->bh);
    e->rowMax = (short *)malloc(sizeof(short) * e->bh);
    float penX = 0.0f;
    for (const char *p = s; *p; p++)
    {
        int ci = (unsigned char)*p - FONT_FIRST;
        if (ci < 0 || ci >= FONT_COUNT) ci = '?' - FONT_FIRST;
        if (*p != ' ')
        {
            float ox = penX - FONT_SPREAD * sc_ - e->offX, oy = -(FONT_ASC - FONT_CAP) * sc_ - FONT_SPREAD * sc_ - e->offY;
            glyphToBuf(e->shadow, e->bw, e->bh, FONT_SDF[ci], ox + so, oy + so, sc_, 128.0f - 18.0f, 0.55f, 10.0f);
            glyphToBuf(e->shadow, e->bw, e->bh, FONT_SDF[ci], ox, oy, sc_, 128.0f - 7.0f, 0.6f, 0.0f);
            glyphToBuf(e->fill, e->bw, e->bh, FONT_SDF[ci], ox, oy, sc_, 128.0f, 1.0f, 0.0f);
        }
        penX += (FONT_ADV[ci] + TRACKING) * sc_;
    }
    for (int y = 0; y < e->bh; y++)
    {
        int lo = e->bw, hi = -1;
        for (int x = 0; x < e->bw; x++)
            if (e->shadow[y * e->bw + x] | e->fill[y * e->bw + x]) { if (x < lo) lo = x; hi = x; }
        e->rowMin[y] = (short)lo;
        e->rowMax[y] = (short)hi;
    }
    e->lastUse = ++textTick;
    return e;
}

static void drawTextEx(Scene2D *sc, const char *s, int x, int y, int px, Color c, bool shadow)
{
    TextEntry *e = textGet(s, px);
    for (int by = 0; by < e->bh; by++)
    {
        int lo = e->rowMin[by], hi = e->rowMax[by];
        if (hi < lo) continue;
        int sy = y + e->offY + by;
        const uint8_t *sh = e->shadow + by * e->bw, *fl = e->fill + by * e->bw;
        for (int bx = lo; bx <= hi; bx++)
        {
            int sx = x + e->offX + bx;
            if (shadow && sh[bx]) sc->BlendPixel(sx, sy, {0, 0, 0}, sh[bx]);
            if (fl[bx]) sc->BlendPixel(sx, sy, c, fl[bx]);
        }
    }
}
static void drawText(Scene2D *sc, const char *s, int x, int y, int px, Color c) { drawTextEx(sc, s, x, y, px, c, true); }
static void drawTextCentered(Scene2D *sc, const char *s, int cx, int y, int px, Color c)
{
    drawText(sc, s, cx - textWidth(s, px) / 2, y, px, c);
}

// Big numbers (timer, countdown): sz is the digit height in pixels.
static void drawNumber(Scene2D *s, int value, int x, int y, int sz, Color c)
{
    if (value < 0) value = 0;
    if (value > 999) value = 999;
    char buf[8];
    snprintf(buf, sizeof(buf), "%d", value);
    drawText(s, buf, x, y, sz / 7 > 0 ? sz / 7 : 1, c);
}

// ---------------------------------------------------------------------------
// Software 3D renderer: z-buffered flat-shaded triangles
// ---------------------------------------------------------------------------
static uint32_t colorBuf[RW * RH];
static float depthBuf[RW * RH]; // stores 1/z, bigger = nearer

struct Camera { Vec3 pos; float yaw, pitch, focal; };
static Camera cam;
static float cSY = 0, cCY = 1, cSP = 0, cCP = 1;

static const float NEAR_PLANE = 15.0f;
static float FOG_NEAR = 700.0f, FOG_FAR = 3800.0f, FOG_MAX = 0.88f;
static float FOG_NEAR_BASE = 700.0f, FOG_FAR_BASE = 3800.0f; // map look; the live values scale with lodScale
static float lodScale = 1.0f; // adaptive draw distance: shrinks when frames run long
static Color FOG_COLOR = {140, 154, 160};
static Color SKY_TOP = {34, 44, 52};
static float AMBIENT = 0.40f;

static void camCache()
{
    cSY = sinf(cam.yaw); cCY = cosf(cam.yaw);
    cSP = sinf(cam.pitch); cCP = cosf(cam.pitch);
}

static Vec3 toCamera(const Vec3 &p)
{
    float rx = p.x - cam.pos.x, ry = p.y - cam.pos.y, rz = p.z - cam.pos.z;
    float cx = rx * cCY - rz * cSY;
    float cz = rx * cSY + rz * cCY;
    return {cx, ry * cCP + cz * cSP, cz * cCP - ry * cSP};
}

static uint32_t packColor(Color c, float k, float fog)
{
    float r = c.r * k, g = c.g * k, b = c.b * k;
    float lum = r * 0.3f + g * 0.55f + b * 0.15f; // grade: muted, less toy-like colour
    r = (lum + (r - lum) * 0.68f) * 0.94f; g = (lum + (g - lum) * 0.68f) * 0.94f; b = (lum + (b - lum) * 0.68f) * 0.94f;
    r += (FOG_COLOR.r - r) * fog;
    g += (FOG_COLOR.g - g) * fog;
    b += (FOG_COLOR.b - b) * fog;
    return 0x80000000u | ((uint32_t)u8(r) << 16) | ((uint32_t)u8(g) << 8) | (uint32_t)u8(b);
}

static float fogAt(float z) { return clampf((z - FOG_NEAR) / (FOG_FAR - FOG_NEAR), 0.0f, FOG_MAX); }

static void clearFrame(Color top, Color horizon, bool sky)
{
    camCache();
    int horizonRow = (int)(RH * 0.5f - cam.focal * tanf(cam.pitch));
    if (horizonRow < 1) horizonRow = 1;
    for (int y = 0; y < RH; y++)
    {
        Color c;
        if (!sky) c = top;
        else if (y < horizonRow) c = lerpC(top, horizon, (float)y / (float)horizonRow);
        else c = FOG_COLOR;
        uint32_t px = 0x80000000u | ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | c.b;
        uint32_t *row = colorBuf + y * RW;
        for (int x = 0; x < RW; x++) row[x] = px;
    }
    memset(depthBuf, 0, sizeof(depthBuf));
}

static float gR = 200, gG = 200, gB = 200; // graded base colour of the mesh being drawn (see setMeshColor)

static inline uint32_t packG(float A, float B)
{
    float r = gR * A + FOG_COLOR.r * B, g = gG * A + FOG_COLOR.g * B, b = gB * A + FOG_COLOR.b * B;
    r = r > 255.0f ? 255.0f : (r < 0.0f ? 0.0f : r);
    g = g > 255.0f ? 255.0f : (g < 0.0f ? 0.0f : g);
    b = b > 255.0f ? 255.0f : (b < 0.0f ? 0.0f : b);
    return 0x80000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

// Flat colour when va/vb are null, otherwise Gouraud: colour = base * va + fog * vb, interpolated per pixel.
static void rasterTri(const Vec3 &a, const Vec3 &b, const Vec3 &c, uint32_t col, const float *va = nullptr, const float *vb = nullptr)
{
    if (va && fabsf(va[0] - va[1]) < 0.02f && fabsf(va[1] - va[2]) < 0.02f && fabsf(vb[0] - vb[1]) < 0.02f && fabsf(vb[1] - vb[2]) < 0.02f)
    {
        col = packG((va[0] + va[1] + va[2]) * (1.0f / 3.0f), (vb[0] + vb[1] + vb[2]) * (1.0f / 3.0f));
        va = nullptr;
    }
    float x0 = RW * 0.5f + cam.focal * a.x / a.z, y0 = RH * 0.5f - cam.focal * a.y / a.z;
    float x1 = RW * 0.5f + cam.focal * b.x / b.z, y1 = RH * 0.5f - cam.focal * b.y / b.z;
    float x2 = RW * 0.5f + cam.focal * c.x / c.z, y2 = RH * 0.5f - cam.focal * c.y / c.z;
    float iz0 = 1.0f / a.z, iz1 = 1.0f / b.z, iz2 = 1.0f / c.z;

    float det = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2);
    if (fabsf(det) < 1e-5f) return;
    float inv = 1.0f / det;

    float minx = fminf(x0, fminf(x1, x2)), maxx = fmaxf(x0, fmaxf(x1, x2));
    float miny = fminf(y0, fminf(y1, y2)), maxy = fmaxf(y0, fmaxf(y1, y2));
    int ix0 = (int)floorf(minx), ix1 = (int)ceilf(maxx);
    int iy0 = (int)floorf(miny), iy1 = (int)ceilf(maxy);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > RW - 1) ix1 = RW - 1;
    if (iy1 > RH - 1) iy1 = RH - 1;
    if (ix0 > ix1 || iy0 > iy1) return;

    float A0 = (y1 - y2) * inv, B0 = (x2 - x1) * inv, C0 = -(A0 * x2 + B0 * y2);
    float A1 = (y2 - y0) * inv, B1 = (x0 - x2) * inv, C1 = -(A1 * x2 + B1 * y2);
    float A2 = -(A0 + A1), B2 = -(B0 + B1), C2 = 1.0f - C0 - C1;
    float d0 = iz0 - iz2, d1 = iz1 - iz2;
    float diz = A0 * d0 + A1 * d1;
    const float EPS = -0.0005f;
    float sa2 = 0, sb2 = 0, sa0 = 0, sa1 = 0, sb0 = 0, sb1 = 0, dA = 0, dB = 0;
    if (va)
    {
        sa2 = va[2]; sb2 = vb[2];
        sa0 = va[0] - va[2]; sa1 = va[1] - va[2];
        sb0 = vb[0] - vb[2]; sb1 = vb[1] - vb[2];
        dA = A0 * sa0 + A1 * sa1;
        dB = A0 * sb0 + A1 * sb1;
    }

    for (int y = iy0; y <= iy1; y++)
    {
        float py = y + 0.5f;
        float xl = ix0 + 0.5f, xr = ix1 + 0.5f;
        float bs0 = B0 * py + C0, bs1 = B1 * py + C1, bs2 = B2 * py + C2;
        bool skip = false;
        const float As[3] = {A0, A1, A2}, Bs[3] = {bs0, bs1, bs2};
        for (int k = 0; k < 3; k++)
        {
            if (As[k] > 1e-9f) { float t = (EPS - Bs[k]) / As[k]; if (t > xl) xl = t; }
            else if (As[k] < -1e-9f) { float t = (EPS - Bs[k]) / As[k]; if (t < xr) xr = t; }
            else if (Bs[k] < EPS) { skip = true; break; }
        }
        if (skip) continue;
        int xs = (int)ceilf(xl - 0.5f), xe = (int)floorf(xr - 0.5f);
        if (xs < ix0) xs = ix0;
        if (xe > ix1) xe = ix1;
        if (xs > xe) continue;
        float l0 = A0 * (xs + 0.5f) + bs0, l1 = A1 * (xs + 0.5f) + bs1;
        float iz = iz2 + l0 * d0 + l1 * d1;
        uint32_t *crow = colorBuf + y * RW;
        float *drow = depthBuf + y * RW;
        if (!va)
        {
            for (int x = xs; x <= xe; x++, iz += diz)
                if (iz > drow[x]) { drow[x] = iz; crow[x] = col; }
        }
        else
        {
            float sA = sa2 + l0 * sa0 + l1 * sa1, sB = sb2 + l0 * sb0 + l1 * sb1;
            for (int x = xs; x <= xe; x++, iz += diz, sA += dA, sB += dB)
                if (iz > drow[x]) { drow[x] = iz; crow[x] = packG(sA, sB); }
        }
    }
}

static void submitTri(const Vec3 &a, const Vec3 &b, const Vec3 &c, uint32_t col)
{
    Vec3 in[3] = {a, b, c};
    Vec3 poly[4];
    int n = 0;
    for (int i = 0; i < 3; i++)
    {
        const Vec3 &cur = in[i], &nxt = in[(i + 1) % 3];
        bool curIn = cur.z >= NEAR_PLANE, nxtIn = nxt.z >= NEAR_PLANE;
        if (curIn && n < 4) poly[n++] = cur;
        if (curIn != nxtIn && n < 4)
        {
            float t = (NEAR_PLANE - cur.z) / (nxt.z - cur.z);
            poly[n++] = {cur.x + t * (nxt.x - cur.x), cur.y + t * (nxt.y - cur.y), NEAR_PLANE};
        }
    }
    if (n < 3) return;
    rasterTri(poly[0], poly[1], poly[2], col);
    if (n == 4) rasterTri(poly[0], poly[2], poly[3], col);
}

struct SV { float x, y, z, A, B; };

static void submitTriG(const SV &a, const SV &b, const SV &c)
{
    SV in[3] = {a, b, c};
    SV poly[4];
    int n = 0;
    for (int i = 0; i < 3; i++)
    {
        const SV &cur = in[i], &nxt = in[(i + 1) % 3];
        bool curIn = cur.z >= NEAR_PLANE, nxtIn = nxt.z >= NEAR_PLANE;
        if (curIn && n < 4) poly[n++] = cur;
        if (curIn != nxtIn && n < 4)
        {
            float t = (NEAR_PLANE - cur.z) / (nxt.z - cur.z);
            poly[n++] = {cur.x + t * (nxt.x - cur.x), cur.y + t * (nxt.y - cur.y), NEAR_PLANE,
                         cur.A + t * (nxt.A - cur.A), cur.B + t * (nxt.B - cur.B)};
        }
    }
    if (n < 3) return;
    for (int i = 0; i + 2 < n; i++)
    {
        const SV &p0 = poly[0], &p1 = poly[i + 1], &p2 = poly[i + 2];
        float va[3] = {p0.A, p1.A, p2.A}, vb[3] = {p0.B, p1.B, p2.B};
        rasterTri({p0.x, p0.y, p0.z}, {p1.x, p1.y, p1.z}, {p2.x, p2.y, p2.z}, 0, va, vb);
    }
}

static void setMeshColor(Color c)
{
    float r = c.r, g = c.g, b = c.b, lum = r * 0.3f + g * 0.55f + b * 0.15f;
    gR = (lum + (r - lum) * 0.68f) * 0.94f;
    gG = (lum + (g - lum) * 0.68f) * 0.94f;
    gB = (lum + (b - lum) * 0.68f) * 0.94f;
}

// Lighting for one vertex: sun + sky + a little darkening near the ground (cheap contact shadow).
static inline SV shadeVertex(const Vec3 &camP, float nx, float ny, float nz, float wy, float emis)
{
    const float LX = 0.447f, LY = 0.844f, LZ = 0.298f;
    float lit = nx * LX + ny * LY + nz * LZ;
    if (lit < 0.0f) lit = 0.0f;
    float k = AMBIENT + (1.0f - AMBIENT) * lit + 0.06f * ny;
    float ao = 0.76f + 0.24f * clampf(wy / 90.0f, 0.0f, 1.0f);
    k *= ao;
    k = k + (1.0f - k) * emis;
    float fog = fogAt(camP.z) * (1.0f - emis * 0.6f);
    return {camP.x, camP.y, camP.z, k * (1.0f - fog), fog};
}

static void quadWorld(const Vec3 &p0, const Vec3 &p1, const Vec3 &p2, const Vec3 &p3, uint32_t col)
{
    Vec3 a = toCamera(p0), b = toCamera(p1), c = toCamera(p2), d = toCamera(p3);
    submitTri(a, b, c, col);
    submitTri(a, c, d, col);
}

static bool visibleSphere(const Vec3 &cc, float rad, float limit)
{
    if (cc.z + rad < NEAR_PLANE || cc.z - rad > limit) return false;
    if (cc.z > 0)
    {
        float lim = cc.z * (RW * 0.5f / cam.focal) * 1.15f + rad;
        if (fabsf(cc.x) > lim) return false;
    }
    return true;
}

static void flatRect(float cx, float cz, float hx, float hz, float y, Color c, float k)
{
    Vec3 cc = toCamera({cx, y, cz});
    if (!visibleSphere(cc, hx + hz, FOG_FAR)) return;
    uint32_t col = packColor(c, k, fogAt(cc.z));
    quadWorld({cx - hx, y, cz - hz}, {cx + hx, y, cz - hz}, {cx + hx, y, cz + hz}, {cx - hx, y, cz + hz}, col);
}

static void flatDisc(float cx, float cz, float r, float y, Color c, float k, int N = 18)
{
    Vec3 cc = toCamera({cx, y, cz});
    if (!visibleSphere(cc, r, FOG_FAR)) return;
    uint32_t col = packColor(c, k, fogAt(cc.z));
    Vec3 center = toCamera({cx, y, cz});
    Vec3 prev = toCamera({cx + r, y, cz});
    for (int i = 1; i <= N; i++)
    {
        float a = i * 6.2831853f / N;
        Vec3 cur = toCamera({cx + cosf(a) * r, y, cz + sinf(a) * r});
        submitTri(center, prev, cur, col);
        prev = cur;
    }
}

static void fillDisc(Scene2D *s, int cx, int cy, int r, Color c)
{
    for (int y = -r; y <= r; y++)
    {
        int w = (int)sqrtf((float)(r * r - y * y));
        s->BlendRectangle(cx - w, cy + y, w * 2 + 1, 1, c, 150);
    }
}

static void drawBoxR(float cx, float cy, float cz, float hx, float hy, float hz,
                     float yaw, float pitch, Color col, float emis, float limit = 0.0f)
{
    Vec3 cc = toCamera({cx, cy, cz});
    float rad = sqrtf(hx * hx + hy * hy + hz * hz);
    float lim = limit > 0.0f ? limit : FOG_FAR;
    if (!visibleSphere(cc, rad, lim)) return;

    float sy = sinf(yaw), cy2 = cosf(yaw), sp = sinf(pitch), cp = cosf(pitch);
    auto rot = [&](float x, float y, float z) -> Vec3 {
        float y1 = y * cp - z * sp, z1 = y * sp + z * cp;
        return {x * cy2 + z1 * sy, y1, -x * sy + z1 * cy2};
    };

    Vec3 wc[8], kc[8];
    for (int i = 0; i < 8; i++)
    {
        Vec3 r = rot((i & 1) ? hx : -hx, (i & 2) ? hy : -hy, (i & 4) ? hz : -hz);
        wc[i] = {cx + r.x, cy + r.y, cz + r.z};
        kc[i] = toCamera(wc[i]);
    }

    static const int FACES[6][4] = {{1, 3, 7, 5}, {0, 2, 6, 4}, {2, 3, 7, 6}, {0, 1, 5, 4}, {4, 5, 7, 6}, {0, 1, 3, 2}};
    static const Vec3 NORM[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    setMeshColor(col);

    for (int f = 0; f < 6; f++)
    {
        Vec3 n = rot(NORM[f].x, NORM[f].y, NORM[f].z);
        Vec3 fc = {0, 0, 0};
        for (int k = 0; k < 4; k++)
        {
            fc.x += wc[FACES[f][k]].x * 0.25f;
            fc.y += wc[FACES[f][k]].y * 0.25f;
            fc.z += wc[FACES[f][k]].z * 0.25f;
        }
        if (n.x * (cam.pos.x - fc.x) + n.y * (cam.pos.y - fc.y) + n.z * (cam.pos.z - fc.z) <= 0.0f)
            continue;
        SV v[4];
        for (int k = 0; k < 4; k++)
        {
            int i = FACES[f][k];
            // Blend the face normal with the corner normal so light rolls softly over the edges.
            Vec3 cn = rot((i & 1) ? 0.577f : -0.577f, (i & 2) ? 0.577f : -0.577f, (i & 4) ? 0.577f : -0.577f);
            float nx = n.x * 0.62f + cn.x * 0.38f, ny = n.y * 0.62f + cn.y * 0.38f, nz = n.z * 0.62f + cn.z * 0.38f;
            float il = 1.0f / sqrtf(nx * nx + ny * ny + nz * nz);
            v[k] = shadeVertex(kc[i], nx * il, ny * il, nz * il, wc[i].y, emis);
        }
        submitTriG(v[0], v[1], v[2]);
        submitTriG(v[0], v[2], v[3]);
    }
}

// Smooth, round primitives: a tapered cylinder (limbs) and an ellipsoid (bodies, heads, joints).
static void drawCylinder(Vec3 a, Vec3 b, float r0, float r1, Color col, int seg = 8, float emis = 0.0f, float limit = 0.0f, bool caps = false)
{
    Vec3 d = {b.x - a.x, b.y - a.y, b.z - a.z};
    float len = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
    if (len < 1.0f) return;
    d = {d.x / len, d.y / len, d.z / len};
    Vec3 mid = {(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, (a.z + b.z) * 0.5f};
    Vec3 cm = toCamera(mid);
    if (!visibleSphere(cm, len * 0.5f + fmaxf(r0, r1), limit > 0.0f ? limit : FOG_FAR)) return;
    Vec3 h = fabsf(d.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
    Vec3 u = {d.y * h.z - d.z * h.y, d.z * h.x - d.x * h.z, d.x * h.y - d.y * h.x};
    float ul = sqrtf(u.x * u.x + u.y * u.y + u.z * u.z);
    u = {u.x / ul, u.y / ul, u.z / ul};
    Vec3 v = {d.y * u.z - d.z * u.y, d.z * u.x - d.x * u.z, d.x * u.y - d.y * u.x};
    float tilt = (r0 - r1) / len;
    setMeshColor(col);
    SV sa[16], sb[16];
    Vec3 nr[16];
    if (seg > 16) seg = 16;
    for (int i = 0; i < seg; i++)
    {
        float t = 6.2831853f * i / seg, ct = cosf(t), st = sinf(t);
        Vec3 dir = {ct * u.x + st * v.x, ct * u.y + st * v.y, ct * u.z + st * v.z};
        Vec3 n = {dir.x + d.x * tilt, dir.y + d.y * tilt, dir.z + d.z * tilt};
        float il = 1.0f / sqrtf(n.x * n.x + n.y * n.y + n.z * n.z);
        n = {n.x * il, n.y * il, n.z * il};
        nr[i] = n;
        Vec3 pa = {a.x + dir.x * r0, a.y + dir.y * r0, a.z + dir.z * r0};
        Vec3 pb = {b.x + dir.x * r1, b.y + dir.y * r1, b.z + dir.z * r1};
        sa[i] = shadeVertex(toCamera(pa), n.x, n.y, n.z, pa.y, emis);
        sb[i] = shadeVertex(toCamera(pb), n.x, n.y, n.z, pb.y, emis);
    }
    for (int i = 0; i < seg; i++)
    {
        int j = (i + 1) % seg;
        Vec3 fn = {nr[i].x + nr[j].x, nr[i].y + nr[j].y, nr[i].z + nr[j].z};
        if (fn.x * (cam.pos.x - mid.x) + fn.y * (cam.pos.y - mid.y) + fn.z * (cam.pos.z - mid.z) <= -0.0f) continue;
        submitTriG(sa[i], sa[j], sb[j]);
        submitTriG(sa[i], sb[j], sb[i]);
    }
    if (caps)
    {
        for (int e = 0; e < 2; e++)
        {
            Vec3 c0 = e ? b : a, nrm = e ? d : Vec3{-d.x, -d.y, -d.z};
            if (nrm.x * (cam.pos.x - c0.x) + nrm.y * (cam.pos.y - c0.y) + nrm.z * (cam.pos.z - c0.z) <= 0.0f) continue;
            SV cs = shadeVertex(toCamera(c0), nrm.x, nrm.y, nrm.z, c0.y, emis);
            const SV *ring = e ? sb : sa;
            for (int i = 0; i < seg; i++)
            {
                SV p0 = ring[i], p1 = ring[(i + 1) % seg];
                p0.A = cs.A; p0.B = cs.B; p1.A = cs.A; p1.B = cs.B; // cap is flat shaded
                submitTriG(cs, p0, p1);
            }
        }
    }
}

static void drawEllipsoid(float cx, float cy, float cz, float rx, float ry, float rz, float yaw, float pitch, Color col,
                          float emis = 0.0f, int seg = 8, int rings = 5, float limit = 0.0f)
{
    Vec3 cc = toCamera({cx, cy, cz});
    float rad = fmaxf(rx, fmaxf(ry, rz));
    if (!visibleSphere(cc, rad, limit > 0.0f ? limit : FOG_FAR)) return;
    if (seg > 12) seg = 12;
    if (rings > 8) rings = 8;
    float sy = sinf(yaw), cy2 = cosf(yaw), sp = sinf(pitch), cp = cosf(pitch);
    auto rot = [&](float x, float y, float z) -> Vec3 {
        float y1 = y * cp - z * sp, z1 = y * sp + z * cp;
        return {x * cy2 + z1 * sy, y1, -x * sy + z1 * cy2};
    };
    setMeshColor(col);
    SV vs[9 * 12];
    Vec3 ns[9 * 12];
    for (int r = 0; r <= rings; r++)
    {
        float phi = 3.14159265f * r / rings, cph = cosf(phi), sph = sinf(phi);
        for (int k = 0; k < seg; k++)
        {
            float th = 6.2831853f * k / seg;
            float dx = sph * cosf(th), dy = cph, dz = sph * sinf(th);
            Vec3 p = rot(dx * rx, dy * ry, dz * rz);
            float nxl = dx / rx, nyl = dy / ry, nzl = dz / rz;
            float il = 1.0f / sqrtf(nxl * nxl + nyl * nyl + nzl * nzl);
            Vec3 n = rot(nxl * il, nyl * il, nzl * il);
            Vec3 w = {cx + p.x, cy + p.y, cz + p.z};
            vs[r * seg + k] = shadeVertex(toCamera(w), n.x, n.y, n.z, w.y, emis);
            ns[r * seg + k] = n;
        }
    }
    for (int r = 0; r < rings; r++)
        for (int k = 0; k < seg; k++)
        {
            int k2 = (k + 1) % seg;
            int i00 = r * seg + k, i01 = r * seg + k2, i10 = (r + 1) * seg + k, i11 = (r + 1) * seg + k2;
            Vec3 fn = {ns[i00].x + ns[i01].x + ns[i10].x + ns[i11].x, ns[i00].y + ns[i01].y + ns[i10].y + ns[i11].y,
                       ns[i00].z + ns[i01].z + ns[i10].z + ns[i11].z};
            // centre of this patch (use the vertex average in world space via the normal * radius approximation)
            Vec3 pc = {cx + fn.x * rx * 0.25f, cy + fn.y * ry * 0.25f, cz + fn.z * rz * 0.25f};
            if (fn.x * (cam.pos.x - pc.x) + fn.y * (cam.pos.y - pc.y) + fn.z * (cam.pos.z - pc.z) <= 0.0f) continue;
            if (r > 0) submitTriG(vs[i00], vs[i01], vs[i11]);
            if (r < rings - 1) submitTriG(vs[i00], vs[i11], vs[i10]);
        }
}

// ---------------------------------------------------------------------------
// World data
// ---------------------------------------------------------------------------
struct Solid { float cx, cz, hx, hz, top; };
struct Prop { float cx, cy, cz, hx, hy, hz; Color c; float emis; float limit; int shape; float yaw; };
struct Decal { float x, z, half; Color c; bool active; };
struct Particle { float x, y, z, vx, vy, vz, life, size; Color c; bool blood, landed; };
struct Proj { float x, y, z, vx, vz, life; bool active; };
struct Pond { float x, z, r; };
struct Body { float x, y, z, vx, vy, vz, hx, hy, hz, yaw, yawV; Color c; int kind; bool active, onGround; };
struct Gib { float x, y, z, vx, vy, vz, yaw, pitch, yawV, pitchV, hx, hy, hz; Color c; float life; bool active, blood; };

#define MAX_SOLIDS 1800
#define MAX_PROPS 4200
#define MAX_DECALS 700
#define MAX_PARTS 1100
#define MAX_PROJ 8
#define MAX_BODIES 30
#define MAX_GIBS 56
#define MAX_PONDS 3

static Solid solids[MAX_SOLIDS];
static int numSolids = 0;
static Prop props[MAX_PROPS];
static int numProps = 0;
static Decal decals[MAX_DECALS];
static int decalNext = 0;
static Particle parts[MAX_PARTS];
static int partNext = 0;
static Proj projs[MAX_PROJ];
static Body bodies[MAX_BODIES];
static int numBodies = 0;
static Gib gibs[MAX_GIBS];
static int gibNext = 0;
static Pond ponds[MAX_PONDS];
static int numPonds = 0;
static bool lightsOut[GRID_MAXW * GRID_MAXH];

static void addSolid(float cx, float cz, float hx, float hz, float top)
{
    if (numSolids < MAX_SOLIDS) solids[numSolids++] = {cx, cz, hx, hz, top};
}
static void addProp(float cx, float cy, float cz, float hx, float hy, float hz, Color c, float emis = 0.0f, float limit = 0.0f, int shape = 0, float yaw = 0.0f)
{
    if (limit <= 0.0f)
    {
        float rad = sqrtf(hx * hx + hy * hy + hz * hz);
        if (rad < 45.0f) limit = 1500.0f;        // tufts, flowers, mushrooms: only up close
        else if (rad < 110.0f) limit = 2600.0f;  // bushes, small rocks
    }
    if (numProps < MAX_PROPS) props[numProps++] = {cx, cy, cz, hx, hy, hz, c, emis, limit, shape, yaw};
}
static void addDecal(float x, float z, float half, Color c)
{
    decals[decalNext] = {x, z, half, c, true};
    decalNext = (decalNext + 1) % MAX_DECALS;
}
static void addBody(float x, float y, float z, float hx, float hy, float hz, Color c, int kind)
{
    if (numBodies < MAX_BODIES)
        bodies[numBodies++] = {x, y, z, 0, 0, 0, hx, hy, hz, frand() * 6.28f, 0, c, kind, true, false};
}
static void spawnPart(float x, float y, float z, float vx, float vy, float vz, float life, float size, Color c, bool blood)
{
    for (int tries = 0; tries < MAX_PARTS; tries++)
    {
        Particle &p = parts[partNext];
        partNext = (partNext + 1) % MAX_PARTS;
        if (p.life <= 0.0f)
        {
            p = {x, y, z, vx, vy, vz, life, size, c, blood, false};
            return;
        }
    }
}
// Burst of cubes flying out from a point. Blood is stylised red cubes (pale puffs when blood is off).
static void burst(float x, float y, float z, int count, Color c, float speed, float size, bool isBlood)
{
    if (isBlood && !bloodOn)
    {
        c = {215, 210, 200};
        count = count / 2;
    }
    for (int i = 0; i < count; i++)
    {
        float a = frand() * 6.2831853f, up = 0.3f + frand() * 0.9f, sp = speed * (0.35f + frand() * 0.65f);
        spawnPart(x, y, z, cosf(a) * sp, up * speed * 0.8f, sinf(a) * sp, 0.8f + frand() * 0.9f,
                  size * (0.6f + frand() * 0.8f), c, isBlood && bloodOn);
    }
}
static bool hasCeiling() { return mapId == MAP_BACKROOMS || mapId == MAP_LOBBY; }
static bool inPond(float x, float z)
{
    for (int i = 0; i < numPonds; i++)
    {
        float dx = x - ponds[i].x, dz = z - ponds[i].z;
        if (dx * dx + dz * dz < ponds[i].r * ponds[i].r * 0.85f) return true;
    }
    return false;
}

// ---- Maze (Backrooms map) ----
static int mzW = 10, mzH = 7;
static float cellSz = 500.0f;
static bool gridMode = false;              // true for maps read from a floor plan (cells are open or blocked)
static bool gridOpenA[GRID_MAXH][GRID_MAXW];
static char gridCh[GRID_MAXH][GRID_MAXW];
static bool passE[GRID_MAXH][GRID_MAXW];
static bool passS[GRID_MAXH][GRID_MAXW];

static bool cellOpen(int x, int y, int dir) // 0 E, 1 S, 2 W, 3 N
{
    if (gridMode)
    {
        static const int ddx[4] = {1, 0, -1, 0}, ddy[4] = {0, 1, 0, -1};
        int nx = x + ddx[dir], ny = y + ddy[dir];
        return nx >= 0 && ny >= 0 && nx < mzW && ny < mzH && gridOpenA[ny][nx];
    }
    if (dir == 0) return x < mzW - 1 && passE[y][x];
    if (dir == 1) return y < mzH - 1 && passS[y][x];
    if (dir == 2) return x > 0 && passE[y][x - 1];
    return y > 0 && passS[y - 1][x];
}
static const int DX4[4] = {1, 0, -1, 0}, DY4[4] = {0, 1, 0, -1};
static int cellOf(float x, float z)
{
    int cx = (int)clampf(x / cellSz, 0, mzW - 1), cy = (int)clampf(z / cellSz, 0, mzH - 1);
    return cy * mzW + cx;
}
static float cellCX(int c) { return ((c % mzW) + 0.5f) * cellSz; }
static float cellCZ(int c) { return ((c / mzW) + 0.5f) * cellSz; }

static void bfsFrom(int start, int *dist)
{
    for (int i = 0; i < mzW * mzH; i++) dist[i] = 9999;
    static int queue[GRID_MAXW * GRID_MAXH];
    int qh = 0, qt = 0;
    dist[start] = 0;
    queue[qt++] = start;
    while (qh < qt)
    {
        int c = queue[qh++], x = c % mzW, y = c / mzW;
        for (int d = 0; d < 4; d++)
        {
            if (!cellOpen(x, y, d)) continue;
            int n = (y + DY4[d]) * mzW + (x + DX4[d]);
            if (dist[n] > dist[c] + 1) { dist[n] = dist[c] + 1; queue[qt++] = n; }
        }
    }
}

static void buildMaze()
{
    memset(passE, 0, sizeof(passE));
    memset(passS, 0, sizeof(passS));
    static bool visited[GRID_MAXH][GRID_MAXW];
    memset(visited, 0, sizeof(visited));
    static int stack[GRID_MAXW * GRID_MAXH];
    int sp = 0;
    int sx = irand(mzW), sy = irand(mzH);
    visited[sy][sx] = true;
    stack[sp++] = sy * mzW + sx;
    while (sp > 0)
    {
        int c = stack[sp - 1], x = c % mzW, y = c / mzW;
        int opts[4], n = 0;
        for (int d = 0; d < 4; d++)
        {
            int nx = x + DX4[d], ny = y + DY4[d];
            if (nx < 0 || ny < 0 || nx >= mzW || ny >= mzH || visited[ny][nx]) continue;
            opts[n++] = d;
        }
        if (n == 0) { sp--; continue; }
        int d = opts[irand(n)], nx = x + DX4[d], ny = y + DY4[d];
        if (d == 0) passE[y][x] = true;
        else if (d == 1) passS[y][x] = true;
        else if (d == 2) passE[y][x - 1] = true;
        else passS[y - 1][x] = true;
        visited[ny][nx] = true;
        stack[sp++] = ny * mzW + nx;
    }
    for (int y = 0; y < mzH; y++)
        for (int x = 0; x < mzW; x++)
        {
            if (x < mzW - 1 && !passE[y][x] && frand() < 0.30f) passE[y][x] = true;
            if (y < mzH - 1 && !passS[y][x] && frand() < 0.30f) passS[y][x] = true;
        }
}

static const Color WALLPAPER = {198, 178, 96};
static const Color CARPET_A = {150, 128, 66}, CARPET_B = {140, 119, 60};

static void addWall(float cx, float cz, float hx, float hz)
{
    float v = 0.92f + 0.08f * frand();
    addSolid(cx, cz, hx, hz, WALL_H);
    addProp(cx, WALL_H * 0.5f, cz, hx, WALL_H * 0.5f, hz, mulC(WALLPAPER, v));
    addProp(cx, 9.0f, cz, hx + 2.0f, 9.0f, hz + 2.0f, {112, 88, 46});
    addProp(cx, WALL_H - 14.0f, cz, hx + 1.5f, 3.0f, hz + 1.5f, {150, 124, 62}); // trim
}

static bool freeSpot(float &x, float &z, float margin, float minDist, bool avoidCenter)
{
    for (int tries = 0; tries < 80; tries++)
    {
        float px = margin + frand() * (ARENA_W - 2 * margin), pz = margin + frand() * (ARENA_D - 2 * margin);
        if (avoidCenter)
        {
            float dx = px - ARENA_W * 0.5f, dz = pz - ARENA_D * 0.5f;
            if (dx * dx + dz * dz < 650.0f * 650.0f) continue;
        }
        bool ok = true;
        for (int s = 0; s < numSolids && ok; s++)
        {
            float dx = px - solids[s].cx, dz = pz - solids[s].cz;
            float r = minDist + fmaxf(solids[s].hx, solids[s].hz);
            if (dx * dx + dz * dz < r * r) ok = false;
        }
        for (int p = 0; p < numPonds && ok; p++)
        {
            float dx = px - ponds[p].x, dz = pz - ponds[p].z, r = ponds[p].r + minDist;
            if (dx * dx + dz * dz < r * r) ok = false;
        }
        if (ok) { x = px; z = pz; return true; }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Floor-plan maps (Level 0 Lobby and Factory): the layout is read from maps_data.h
// ---------------------------------------------------------------------------
#include "maps_data.h"

static bool isWalkCh(char c) { return c == '.' || c == 'g' || c == 'h' || c == 'r'; }
static char gridAt(int x, int y)
{
    if (x < 0 || y < 0 || x >= mzW || y >= mzH) return '#';
    return gridCh[y][x];
}
static bool gridFree(float x, float z)
{
    int cx = (int)(x / cellSz), cy = (int)(z / cellSz);
    if (cx < 0 || cy < 0 || cx >= mzW || cy >= mzH) return false;
    return gridOpenA[cy][cx];
}

// Greedy rectangle merge of all cells for which pick(x, y) is true.
template <class F> static void mergeRects(F pick, void (*emit)(int x0, int y0, int w, int h, char ch, int tag), int tag)
{
    static bool used[GRID_MAXH][GRID_MAXW];
    memset(used, 0, sizeof(used));
    for (int y = 0; y < mzH; y++)
        for (int x = 0; x < mzW; x++)
        {
            if (used[y][x] || !pick(x, y)) continue;
            char ch = gridAt(x, y);
            int w = 1;
            while (x + w < mzW && !used[y][x + w] && pick(x + w, y) && gridAt(x + w, y) == ch) w++;
            int h = 1;
            for (;;)
            {
                if (y + h >= mzH) break;
                bool ok = true;
                for (int k = 0; k < w && ok; k++) ok = !used[y + h][x + k] && pick(x + k, y + h) && gridAt(x + k, y + h) == ch;
                if (!ok) break;
                h++;
            }
            for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) used[y + j][x + i] = true;
            emit(x, y, w, h, ch, tag);
        }
}

static void emitWallRect(int x0, int y0, int w, int h, char, int tag)
{
    float cx = (x0 + w * 0.5f) * cellSz, cz = (y0 + h * 0.5f) * cellSz, hx = w * cellSz * 0.5f, hz = h * cellSz * 0.5f;
    float v = 0.9f + 0.1f * frand();
    addSolid(cx, cz, hx, hz, WALL_H);
    if (tag == MAP_LOBBY)
    {
        addProp(cx, WALL_H * 0.5f, cz, hx, WALL_H * 0.5f, hz, mulC(WALLPAPER, v));
        addProp(cx, 9.0f, cz, hx + 2.0f, 9.0f, hz + 2.0f, {112, 88, 46});
    }
    else
    {
        addProp(cx, WALL_H * 0.5f, cz, hx, WALL_H * 0.5f, hz, mulC({112, 116, 118}, v));
        addProp(cx, 12.0f, cz, hx + 2.0f, 12.0f, hz + 2.0f, {70, 72, 74});
        addProp(cx, WALL_H - 10.0f, cz, hx + 2.0f, 6.0f, hz + 2.0f, {86, 66, 52});
    }
}

static void emitObjRect(int x0, int y0, int w, int h, char ch, int)
{
    float cx = (x0 + w * 0.5f) * cellSz, cz = (y0 + h * 0.5f) * cellSz, hx = w * cellSz * 0.5f - 3.0f, hz = h * cellSz * 0.5f - 3.0f;
    unsigned int hsh = (unsigned int)(x0 * 73856093u) ^ (unsigned int)(y0 * 19349663u);
    float v = 0.88f + 0.12f * ((hsh % 100) / 100.0f);
    float rr = fminf(hx, hz);
    switch (ch)
    {
    case 'P':
        addSolid(cx, cz, rr, rr, WALL_H);
        addProp(cx, WALL_H * 0.5f, cz, rr, WALL_H * 0.5f, rr, mulC({168, 166, 150}, v), 0.0f, 0.0f, 2);
        break;
    case 'c':
    {
        float ht = (hx > 120.0f || hz > 120.0f) ? 150.0f : (70.0f + (hsh % 3) * 28.0f);
        addSolid(cx, cz, hx, hz, ht);
        addProp(cx, ht * 0.5f, cz, hx, ht * 0.5f, hz, mulC({150, 108, 62}, v));
        addProp(cx, ht * 0.5f, cz, hx + 1.5f, 5.0f, hz + 1.5f, {96, 70, 42});
        addProp(cx, ht + 2.0f, cz, hx * 0.92f, 2.0f, hz * 0.92f, mulC({176, 134, 80}, v));
        break;
    }
    case 'M':
        addSolid(cx, cz, hx, hz, 130.0f);
        addProp(cx, 65.0f, cz, hx, 65.0f, hz, mulC({150, 86, 46}, v));
        addProp(cx, 125.0f, cz, hx * 0.8f, 10.0f, hz * 0.8f, {56, 58, 64});
        addProp(cx + hx * 0.4f, 142.0f, cz, hx * 0.35f, 14.0f, hz * 0.5f, {200, 170, 40}, 0.25f);
        break;
    case 'T':
        addSolid(cx, cz, rr, rr, 210.0f);
        addProp(cx, 105.0f, cz, rr, 105.0f, rr, mulC({120, 128, 132}, v), 0.0f, 0.0f, 2);
        addProp(cx, 214.0f, cz, rr * 0.8f, 16.0f, rr * 0.8f, mulC({150, 156, 160}, v), 0.0f, 0.0f, 1);
        break;
    case 'v':
        addSolid(cx, cz, hx, hz, 44.0f);
        addProp(cx, 22.0f, cz, hx, 22.0f, hz, {62, 66, 76});
        addProp(cx, 45.0f, cz, hx - 6, 2.0f, hz - 6, {30, 30, 34});
        break;
    case 'F':
        addSolid(cx, cz, hx, hz, 60.0f);
        addProp(cx, 30.0f, cz, hx, 30.0f, hz, {70, 56, 50});
        addProp(cx, 62.0f, cz, hx - 8, 2.0f, hz - 8, {255, 110, 40}, 1.0f);
        break;
    case 'G':
    {
        float len = fmaxf(hx, hz), rad = fminf(hx, hz);
        addSolid(cx, cz, hx, hz, 150.0f);
        addProp(cx, 10.0f, cz, hx, 10.0f, hz, {50, 52, 58});
        addProp(cx, rad + 12.0f, cz, len, rad, rad, mulC({120, 128, 134}, v), 0.0f, 0.0f, hx >= hz ? 4 : 5);
        break;
    }
    case 'r':
    {
        addProp(cx, 1.5f, cz, hx, 1.5f, hz, {60, 52, 44});
        for (int k = 0; k < 2; k++)
            addProp(cx, 4.0f, cz + (k ? 1 : -1) * hz * 0.45f, hx, 3.0f, 3.0f, {120, 112, 104});
        for (float t = -hx + 14.0f; t < hx; t += 40.0f)
            addProp(cx + t, 3.0f, cz, 6.0f, 2.5f, hz, {70, 52, 38});
        break;
    }
    case 'h':
    {
        bool alongX = hx > hz;
        float len = alongX ? hx : hz;
        int n = 0;
        for (float t = -len; t < len; t += 36.0f, n++)
        {
            Color c = (n & 1) ? Color{26, 26, 26} : Color{214, 176, 24};
            if (alongX) addProp(cx + t + 18.0f, 1.2f, cz, 18.0f, 1.0f, hz, c);
            else addProp(cx, 1.2f, cz + t + 18.0f, hx, 1.0f, 18.0f, c);
        }
        break;
    }
    default: break;
    }
}

static void buildGridWorld(int map)
{
    bool lobby = (map == MAP_LOBBY);
    gridMode = true;
    mzW = lobby ? LOBBY_W : FACT_W;
    mzH = lobby ? LOBBY_H : FACT_H;
    cellSz = lobby ? 80.0f : 70.0f;
    ARENA_W = mzW * cellSz;
    ARENA_D = mzH * cellSz;
    memset(gridCh, '#', sizeof(gridCh));
    memset(gridOpenA, 0, sizeof(gridOpenA));
    for (int y = 0; y < mzH; y++)
        for (int x = 0; x < mzW; x++) gridCh[y][x] = lobby ? LOBBY_ROWS[y][x] : FACT_ROWS[y][x];
    if (lobby) // the four pillars of the pillar rooms
    {
        int pc[4][2] = {{398, 357}, {440, 357}, {398, 398}, {440, 398}};
        for (int k = 0; k < 4; k++)
        {
            int x = (pc[k][0] - 136) / 8, y = (pc[k][1] - 66) / 8;
            if (gridCh[y][x] == '.') gridCh[y][x] = 'P';
        }
    }
    for (int y = 0; y < mzH; y++)
        for (int x = 0; x < mzW; x++) gridOpenA[y][x] = isWalkCh(gridCh[y][x]);

    // Walls: blocked cells that touch a walkable or object cell.
    auto wallPick = [&](int x, int y) {
        if (gridAt(x, y) != '#') return false;
        for (int j = -1; j <= 1; j++)
            for (int i = -1; i <= 1; i++)
                if (gridAt(x + i, y + j) != '#') return true;
        return false;
    };
    mergeRects(wallPick, emitWallRect, map);
    auto objPick = [&](int x, int y) { char c = gridAt(x, y); return c != '#' && !isWalkCh(c); };
    mergeRects(objPick, emitObjRect, 0);
    auto marks = [&](int x, int y) { char c = gridAt(x, y); return c == 'r' || c == 'h'; };
    mergeRects(marks, emitObjRect, 0);

    for (int i = 0; i < 18; i++)
    {
        float x, z;
        if (freeSpot(x, z, 200, 90, false) && gridFree(x, z))
            addDecal(x, z, frange(50, 130), lobby ? Color{118, 130, 112} : Color{50, 56, 54});
    }
    int boxes = lobby ? 16 : 14;
    for (int i = 0; i < boxes; i++)
    {
        float x, z;
        if (freeSpot(x, z, 200, 90, false) && gridFree(x, z))
            addBody(x, 34, z, 44, 34, 38, lobby ? Color{160, 130, 82} : Color{120, 96, 66}, lobby ? 2 : 0);
    }
    if (lobby)
        for (int y = 0; y < mzH; y++)
            for (int x = 0; x < mzW; x++)
                if (frand() < 0.12f) lightsOut[y * mzW + x] = true;
}

static void clearRagdolls();
static void buildWorld(int map)
{
    clearRagdolls();
    numSolids = 0;
    numProps = 0;
    numBodies = 0;
    numPonds = 0;
    memset(decals, 0, sizeof(decals));
    memset(parts, 0, sizeof(parts));
    memset(projs, 0, sizeof(projs));
    memset(gibs, 0, sizeof(gibs));
    memset(lightsOut, 0, sizeof(lightsOut));
    ARENA_W = 5000.0f;
    ARENA_D = 3500.0f;
    gridMode = false;
    mzW = 10; mzH = 7; cellSz = 500.0f;
    if (map == MAP_LOBBY || map == MAP_FACTORY) { buildGridWorld(map); return; }

    if (map == MAP_BACKROOMS)
    {
        buildMaze();
        const float T = 20.0f;
        for (int y = 0; y < mzH; y++)
            for (int x = 0; x < mzW; x++)
            {
                if (x < mzW - 1 && !passE[y][x]) addWall((x + 1) * cellSz, (y + 0.5f) * cellSz, T, cellSz * 0.5f + T);
                if (y < mzH - 1 && !passS[y][x]) addWall((x + 0.5f) * cellSz, (y + 1) * cellSz, cellSz * 0.5f + T, T);
                // Door frames in the openings.
                if (x < mzW - 1 && passE[y][x])
                {
                    float fx = (x + 1) * cellSz, fz = (y + 0.5f) * cellSz;
                    addProp(fx, CEIL_H - 28.0f, fz, 22, 28, cellSz * 0.5f - 14, mulC(WALLPAPER, 0.86f));
                    addProp(fx, 150, fz - cellSz * 0.5f + 14, 14, 150, 14, {112, 88, 46});
                    addProp(fx, 150, fz + cellSz * 0.5f - 14, 14, 150, 14, {112, 88, 46});
                    if (frand() < 0.12f) addProp(fx, CEIL_H - 62.0f, fz, 3, 8, 26, {80, 255, 120}, 1.0f); // exit sign
                }
                if (y < mzH - 1 && passS[y][x])
                {
                    float fx = (x + 0.5f) * cellSz, fz = (y + 1) * cellSz;
                    addProp(fx, CEIL_H - 28.0f, fz, cellSz * 0.5f - 14, 28, 22, mulC(WALLPAPER, 0.86f));
                    addProp(fx - cellSz * 0.5f + 14, 150, fz, 14, 150, 14, {112, 88, 46});
                    addProp(fx + cellSz * 0.5f - 14, 150, fz, 14, 150, 14, {112, 88, 46});
                }
                if (frand() < 0.2f) lightsOut[y * mzW + x] = true;
            }
        addWall(ARENA_W * 0.5f, -T, ARENA_W * 0.5f + T, T);
        addWall(ARENA_W * 0.5f, ARENA_D + T, ARENA_W * 0.5f + T, T);
        addWall(-T, ARENA_D * 0.5f, T, ARENA_D * 0.5f + T);
        addWall(ARENA_W + T, ARENA_D * 0.5f, T, ARENA_D * 0.5f + T);
        for (int i = 0; i < 9; i++)
        {
            int c = irand(mzW * mzH);
            float px = cellCX(c) + (frand() - 0.5f) * 140.0f, pz = cellCZ(c) + (frand() - 0.5f) * 140.0f;
            addSolid(px, pz, 40, 40, WALL_H);
            addProp(px, WALL_H * 0.5f, pz, 40, WALL_H * 0.5f, 40, mulC(WALLPAPER, 0.92f));
            addProp(px, 9, pz, 43, 9, 43, {112, 88, 46});
        }
        for (int i = 0; i < 16; i++)
        {
            float x, z;
            if (freeSpot(x, z, 150, 70, false))
                addDecal(x, z, frange(60, 150), {118, 130, 112}); // damp patches
        }
        for (int i = 0; i < 12; i++)
        {
            float x, z;
            if (freeSpot(x, z, 200, 80, false))
                addBody(x, 34, z, 44, 34, 38, {160, 130, 82}, 2); // cardboard boxes
        }
        return;
    }

    // ---------------- Jungle: a dark, overgrown forest in the mist ----------------
    float mcx = ARENA_W * 0.5f, mcz = ARENA_D * 0.5f;

    // Boulder: a few rotated slabs, so it reads as broken rock instead of a smooth blob.
    auto boulder = [&](float x, float z, float hx, float hz, float hy, bool solid) {
        if (solid) addSolid(x, z, hx, hz, hy * 2.0f);
        float g = 70 + frand() * 36;
        Color c = {u8(g), u8(g - 2), u8(g - 9)};
        addProp(x, hy, z, hx * 0.92f, hy, hz * 0.92f, c, 0.0f, 0.0f, 0, frand() * 1.5f);
        addProp(x + hx * 0.25f, hy * 1.2f, z - hz * 0.2f, hx * 0.62f, hy * 0.85f, hz * 0.6f, mulC(c, 1.12f), 0.0f, 0.0f, 0, frand() * 1.5f);
        addProp(x - hx * 0.3f, hy * 0.7f, z + hz * 0.3f, hx * 0.5f, hy * 0.7f, hz * 0.5f, mulC(c, 0.86f), 0.0f, 0.0f, 0, frand() * 1.5f);
        if (frand() < 0.6f) addProp(x, hy * 2.0f - 4.0f, z, hx * 0.7f, 9, hz * 0.7f, {32, 50, 28}, 0.0f, 0.0f, 1); // moss
    };

    // Rough rock walls round the arena.
    for (float x = 200; x < ARENA_W; x += 400.0f)
    {
        Color c = lerpC({82, 80, 74}, {106, 100, 90}, frand());
        float h1 = 140 + frand() * 70, h2 = 140 + frand() * 70;
        addProp(x, h1, -60, 220, h1, 70, c, 0.0f, 0.0f, 0, (frand() - 0.5f) * 0.3f);
        addProp(x, h1 * 2 + 3, -60, 216, 5, 66, {30, 46, 28});
        addProp(x, h2, ARENA_D + 60, 220, h2, 70, mulC(c, 1.04f), 0.0f, 0.0f, 0, (frand() - 0.5f) * 0.3f);
        addProp(x, h2 * 2 + 3, ARENA_D + 60, 216, 5, 66, {30, 46, 28});
    }
    for (float z = 200; z < ARENA_D; z += 400.0f)
    {
        Color c = lerpC({82, 80, 74}, {106, 100, 90}, frand());
        float h1 = 140 + frand() * 70, h2 = 140 + frand() * 70;
        addProp(-60, h1, z, 70, h1, 220, c, 0.0f, 0.0f, 0, (frand() - 0.5f) * 0.3f);
        addProp(-60, h1 * 2 + 3, z, 66, 5, 216, {30, 46, 28});
        addProp(ARENA_W + 60, h2, z, 70, h2, 220, mulC(c, 1.04f), 0.0f, 0.0f, 0, (frand() - 0.5f) * 0.3f);
        addProp(ARENA_W + 60, h2 * 2 + 3, z, 66, 5, 216, {30, 46, 28});
    }

    // Murky ponds with a rock rim and dead reeds.
    for (int i = 0; i < 2; i++)
    {
        float x, z;
        if (!freeSpot(x, z, 500, 300, true)) continue;
        float r = i == 0 ? 280.0f : 210.0f;
        ponds[numPonds++] = {x, z, r};
        for (int k = 0; k < 9; k++)
        {
            float a = k * 6.2831853f / 9.0f + frand() * 0.3f;
            float s = frange(26, 46);
            boulder(x + cosf(a) * (r + 24), z + sinf(a) * (r + 24), s, s, s * 0.6f, false);
        }
        for (int k = 0; k < 22; k++)
        {
            float a = frand() * 6.2831853f, rr = r * frange(0.72f, 1.0f), h = frange(40, 100);
            addProp(x + cosf(a) * rr, h, z + sinf(a) * rr, 2.6f, h, 2.6f, {64, 66, 40}, 0.0f, 2200.0f, 3);
        }
    }

    // Trees: broadleaf giants with root flares and hanging vines, tall dark conifers, and a few dead snags.
    for (int i = 0, placed = 0; i < 320 && placed < 64; i++)
    {
        float x, z;
        if (!freeSpot(x, z, 160, 190, true)) continue;
        placed++;
        float kind = frand();
        Color bark = lerpC({78, 62, 48}, {112, 94, 76}, frand());
        if (kind < 0.42f)
        {
            float h = frange(430, 650), tw = frange(26, 38);
            addSolid(x, z, tw + 2, tw + 2, h);
            addProp(x, h * 0.5f, z, tw, h * 0.5f, tw, bark, 0.0f, 0.0f, 2);
            addProp(x, 52, z, tw * 2.1f, 52, tw * 2.1f, mulC(bark, 0.86f), 0.0f, 0.0f, 3); // root flare
            for (int k = 0; k < 6; k++)                                                      // canopy: overlapping dark masses
            {
                float ang = k * 1.05f + frand(), rr = frange(30, 150), rad = frange(120, 210);
                Color g = lerpC({36, 62, 36}, {66, 92, 46}, frand());
                addProp(x + cosf(ang) * rr, h + frange(-30, 140), z + sinf(ang) * rr, rad, rad * 0.6f, rad, g, 0.0f, 0.0f, 1);
            }
            for (int k = 0; k < 4; k++)
            {
                float ang = frand() * 6.2831853f, rr = frange(70, 170);
                addProp(x + cosf(ang) * rr, h - 110, z + sinf(ang) * rr, 3.0f, frange(70, 120), 3.0f, {36, 50, 28}, 0.0f, 2600.0f, 2); // vines
            }
        }
        else if (kind < 0.86f)
        {
            float h = frange(560, 760), tw = frange(22, 30);
            addSolid(x, z, tw + 2, tw + 2, h);
            addProp(x, h * 0.5f, z, tw, h * 0.5f, tw, mulC(bark, 0.8f), 0.0f, 0.0f, 2);
            for (int k = 0; k < 7; k++)
            {
                float rad = 200.0f * (1.0f - k / 7.6f) + 18.0f;
                Color g = lerpC({28, 52, 38}, {48, 78, 50}, frand() * 0.6f + k * 0.06f);
                addProp(x, 170 + k * h * 0.088f, z, rad, 72, rad, g, 0.0f, 0.0f, 3);
            }
        }
        else
        {
            float h = frange(380, 560), tw = frange(20, 28);
            Color dead = lerpC({84, 80, 72}, {104, 98, 88}, frand());
            addSolid(x, z, tw + 2, tw + 2, h);
            addProp(x, h * 0.5f, z, tw, h * 0.5f, tw * 0.8f, dead, 0.0f, 0.0f, 2);
            addProp(x, 40, z, tw * 1.7f, 40, tw * 1.7f, mulC(dead, 0.85f), 0.0f, 0.0f, 3);
            for (int k = 0; k < 4; k++)
            {
                float len = frange(70, 150), sd = (k & 1) ? 1.0f : -1.0f, hh = h * (0.45f + 0.14f * k);
                if (k < 2) addProp(x + sd * (tw + len * 0.5f), hh, z, len * 0.5f, 6.0f, 6.0f, dead, 0.0f, 3200.0f, 4);
                else addProp(x, hh, z + sd * (tw + len * 0.5f), 6.0f, 6.0f, len * 0.5f, dead, 0.0f, 3200.0f, 5);
            }
        }
    }
    // Boulders.
    for (int i = 0, placed = 0; i < 200 && placed < 30; i++)
    {
        float x, z;
        if (!freeSpot(x, z, 160, 120, true)) continue;
        boulder(x, z, frange(55, 125), frange(55, 125), frange(28, 74), true);
        placed++;
    }
    // Fallen, rotting logs (jump over them).
    for (int i = 0, placed = 0; i < 80 && placed < 8; i++)
    {
        float x, z;
        if (!freeSpot(x, z, 220, 160, true)) continue;
        bool along = frand() < 0.5f;
        float hx = along ? 150 : 30, hz = along ? 30 : 150;
        addSolid(x, z, hx, hz, 60);
        addProp(x, 30, z, hx, 30, hz, lerpC({56, 44, 34}, {78, 64, 50}, frand()), 0.0f, 0.0f, along ? 4 : 5);
        addProp(x, 55, z, hx * 0.8f, 6, hz * 0.8f, {32, 48, 28}, 0.0f, 0.0f, 1); // moss along the top
        placed++;
    }
    // Stumps.
    for (int i = 0, placed = 0; i < 60 && placed < 9; i++)
    {
        float x, z;
        if (!freeSpot(x, z, 160, 90, true)) continue;
        float r = frange(26, 40), h = frange(34, 70);
        addSolid(x, z, r, r, h);
        addProp(x, h * 0.5f, z, r, h * 0.5f, r, lerpC({60, 48, 38}, {82, 68, 54}, frand()), 0.0f, 0.0f, 2);
        addProp(x, h + 1.0f, z, r * 0.92f, 2.0f, r * 0.92f, {108, 88, 62}, 0.0f, 0.0f, 2);
        placed++;
    }
    // Stone ruins: weathered pillars with lintels, moss at the feet.
    {
        float rx = ARENA_W * 0.26f, rz = ARENA_D * 0.80f;
        for (int k = 0; k < 4; k++)
        {
            float px = rx + k * 250.0f;
            float h = (k == 2) ? 190.0f : 310.0f;
            addSolid(px, rz, 38, 38, h);
            addProp(px, h * 0.5f, rz, 38, h * 0.5f, 38, {92, 92, 84}, 0.0f, 0.0f, 2);
            addProp(px, 8, rz, 46, 8, 46, {74, 74, 68});
            addProp(px, 14, rz, 54, 12, 54, {32, 50, 28}, 0.0f, 0.0f, 1);
            if (k < 3 && k != 1) addProp(px + 125, 330, rz, 140, 22, 36, {98, 98, 90});
        }
    }
    // A raised wooden platform with a staircase (25 per step, so you can run up it).
    float px = ARENA_W * 0.72f, pz = ARENA_D * 0.22f;
    addSolid(px, pz, 300, 240, 125);
    addProp(px, 62, pz, 300, 62, 240, {84, 64, 44});
    addProp(px, 122, pz, 304, 4, 244, {106, 84, 58});
    for (int s2 = 0; s2 < 5; s2++)
    {
        float top = 25.0f * (s2 + 1), sx = px - 300 - 60 - (4 - s2) * 80.0f + 40.0f;
        addSolid(sx, pz, 40, 110, top);
        addProp(sx, top * 0.5f, pz, 40, top * 0.5f, 110, {96, 74, 50});
    }
    for (int k = -1; k <= 1; k += 2)
    {
        addProp(px + k * 296, 160, pz, 5, 36, 236, {70, 54, 38}); // railings
        addProp(px, 160, pz + k * 236, 296, 36, 5, {70, 54, 38});
    }
    addBody(px - 120, 125 + 52, pz, 52, 52, 52, {104, 80, 54}, 0);
    addBody(px + 150, 125 + 50, pz + 60, 34, 50, 34, {100, 46, 38}, 1);

    // Dynamic crates and drums scattered around.
    for (int i = 0; i < 8; i++)
    {
        float x, z;
        if (freeSpot(x, z, 220, 90, true)) addBody(x, 52, z, 52, 52, 52, {104, 80, 54}, 0);
    }
    for (int i = 0; i < 8; i++)
    {
        float x, z;
        if (freeSpot(x, z, 220, 90, true)) addBody(x, 50, z, 34, 50, 34, frand() < 0.5f ? Color{100, 46, 38} : Color{46, 62, 78}, 1);
    }

    // Undergrowth (not solid): bushes, ferns, grass, fallen branches.
    for (int i = 0; i < 60; i++)
    {
        float x, z;
        if (!freeSpot(x, z, 140, 60, false)) continue;
        Color g = lerpC({24, 40, 24}, {50, 66, 34}, frand());
        addProp(x, 26, z, frange(44, 70), 32, frange(44, 70), g, 0.0f, 2600.0f, 1);
        addProp(x + frange(-26, 26), 52, z + frange(-26, 26), frange(28, 44), 24, frange(28, 44), mulC(g, 1.15f), 0.0f, 2600.0f, 1);
        addProp(x + frange(-30, 30), 20, z + frange(-30, 30), frange(26, 40), 20, frange(26, 40), mulC(g, 0.85f), 0.0f, 2600.0f, 1);
    }
    for (int i = 0; i < 44; i++) // ferns
    {
        float x, z;
        if (!freeSpot(x, z, 120, 40, false)) continue;
        Color g = lerpC({30, 58, 32}, {56, 84, 44}, frand());
        for (int k = 0; k < 4; k++)
            addProp(x + frange(-20, 20), 12 + k * 3.0f, z + frange(-20, 20), frange(34, 54), 7, frange(14, 24), mulC(g, 0.9f + 0.08f * k), 0.0f, 1700.0f, 1, frand() * 3.0f);
    }
    for (int i = 0; i < 170; i++) // grass clumps
    {
        float x, z;
        if (!freeSpot(x, z, 100, 20, false)) continue;
        for (int k = 0; k < 6; k++)
        {
            float h = frange(14, 34);
            Color g = lerpC({38, 54, 28}, {82, 92, 46}, frand());
            addProp(x + frange(-26, 26), h, z + frange(-26, 26), 3.4f, h, 3.4f, g, 0.0f, 1400.0f, 3);
        }
    }
    for (int i = 0; i < 46; i++) // fallen branches
    {
        float x, z;
        if (!freeSpot(x, z, 100, 20, false)) continue;
        float len = frange(50, 130);
        Color c = lerpC({52, 42, 32}, {76, 62, 48}, frand());
        if (frand() < 0.5f) addProp(x, 5, z, len, 5, 5, c, 0.0f, 1700.0f, 4);
        else addProp(x, 5, z, 5, 5, len, c, 0.0f, 1700.0f, 5);
    }
}


// ---------------------------------------------------------------------------
// Entities
// ---------------------------------------------------------------------------
struct Monster
{
    float x, y, z, vx, vy, vz;
    float face;
    int type;
    bool isMonster, player, onGround, wounded;
    float freeze, hurtCd, goo, bleed, abilCd, cloak, dashT, dashX, dashZ;
    float bob, amp, prevSin;
    float wanderX, wanderZ, wanderT;
    float stuckT, bleedAcc;
    float survived;
    int kills;
    float flash, coyote, jumpBuf, landT, hideT, lean, wadeT;
    float atkT, punchCd, gore;
    float navT, navX, navZ;
    int navKind;
    int atkKind;
    bool atkDone;
    bool wasGround;
};

static Monster ents[MAX_ENT];
static int selectedType = 0;
static GameState state = STATE_TITLE;
static float timeLeft = ROUND_SECONDS;
static float stamina = 1.0f;
static int frameID = 0;
static float camYaw = 0.0f, camPitch = 0.38f, menuSpin = 0.0f;
static Vec3 camSmooth = {0, 0, 0};
static bool camInit = false;
static float camShake = 0.0f, focalMul = 1.0f;
static bool monstersWon = false;
static float countdown = 0.0f, goT = 0.0f;
static bool paused = false;
static float screenBlood = 0.0f;
static bool firstPerson = true;   // L1 toggles first / third person
static float lookVX = 0.0f, lookVY = 0.0f; // smoothed look velocity
static int roundNo = 1;
static int roundScore[MAX_ENT], totalScore[MAX_ENT];

static bool isGorillaType(int t) { return t < 3; }

// Settings and match options (menus)
static int cfgGorillas = 7, cfgMonsters = 1;
static float lookSens = 1.0f, botSpeedMul = 1.0f, lodMax = 1.0f;
static bool invertY = false;

static int countGorillas()
{
    int n = 0;
    for (int i = 0; i < NUM_ENT; i++) if (!ents[i].isMonster) n++;
    return n;
}
static float distXZ(const Monster &a, const Monster &b)
{
    float dx = a.x - b.x, dz = a.z - b.z;
    return sqrtf(dx * dx + dz * dz);
}
static void shake(float a) { camShake = fmaxf(camShake, a); }
static float distToPlayer(float x, float z)
{
    float dx = x - ents[0].x, dz = z - ents[0].z;
    return sqrtf(dx * dx + dz * dz);
}

static void resolveSpawn(Monster &m)
{
    for (int pass = 0; pass < 6; pass++)
        for (int i = 0; i < numSolids; i++)
        {
            const Solid &s = solids[i];
            float ex = s.hx + RAD + 6, ez = s.hz + RAD + 6, dx = m.x - s.cx, dz = m.z - s.cz;
            if (fabsf(dx) >= ex || fabsf(dz) >= ez) continue;
            float px = ex - fabsf(dx), pz = ez - fabsf(dz);
            if (px < pz) m.x += dx >= 0 ? px : -px; else m.z += dz >= 0 ? pz : -pz;
        }
    for (int i = 0; i < numBodies; i++)
    {
        const Body &b = bodies[i];
        float ex = b.hx + RAD + 6, ez = b.hz + RAD + 6, dx = m.x - b.x, dz = m.z - b.z;
        if (fabsf(dx) >= ex || fabsf(dz) >= ez) continue;
        float px = ex - fabsf(dx), pz = ez - fabsf(dz);
        if (px < pz) m.x += dx >= 0 ? px : -px; else m.z += dz >= 0 ? pz : -pz;
    }
}

static void applyLod()
{
    FOG_NEAR = FOG_NEAR_BASE * lodScale;
    FOG_FAR = FOG_FAR_BASE * lodScale;
}

static void setupMapLook(int map)
{
    if (map == MAP_FACTORY)
    {
        FOG_COLOR = {58, 64, 70};
        SKY_TOP = {38, 44, 52};
        FOG_NEAR_BASE = 450.0f; FOG_FAR_BASE = 2800.0f; FOG_MAX = 0.94f; AMBIENT = 0.55f;
    }
    else if (map == MAP_BACKROOMS || map == MAP_LOBBY)
    {
        FOG_COLOR = {92, 82, 44};
        FOG_NEAR_BASE = 500.0f; FOG_FAR_BASE = 2400.0f; FOG_MAX = 0.92f; AMBIENT = 0.62f;
    }
    else
    {
        FOG_COLOR = {74, 90, 88};
        SKY_TOP = {30, 40, 48};
        FOG_NEAR_BASE = 360.0f; FOG_FAR_BASE = 2800.0f; FOG_MAX = 0.95f; AMBIENT = 0.58f;
    }
    applyLod();
}

static bool findSpawn(Monster &m)
{
    if (gridMode)
    {
        for (int tries = 0; tries < 400; tries++)
        {
            int cx = irand(mzW), cy = irand(mzH);
            if (!gridOpenA[cy][cx]) continue;
            m.x = (cx + 0.5f) * cellSz + (frand() - 0.5f) * cellSz * 0.5f;
            m.z = (cy + 0.5f) * cellSz + (frand() - 0.5f) * cellSz * 0.5f;
            break;
        }
    }
    else if (mapId == MAP_BACKROOMS)
    {
        int c = irand(mzW * mzH);
        m.x = cellCX(c) + (frand() - 0.5f) * 200.0f;
        m.z = cellCZ(c) + (frand() - 0.5f) * 200.0f;
    }
    else
    {
        m.x = 600 + frand() * (ARENA_W - 1200);
        m.z = 600 + frand() * (ARENA_D - 1200);
        if (inPond(m.x, m.z)) return false;
    }
    resolveSpawn(m);
    return true;
}

static void startRound()
{
    buildWorld(mapId);
    setupMapLook(mapId);

    bool playerIsMonster = !isGorillaType(selectedType);
    NUM_ENT = (int)clampf((float)(cfgGorillas + cfgMonsters), 2.0f, (float)MAX_ENT);
    bool isM[MAX_ENT];
    memset(isM, 0, sizeof(isM));
    int need = cfgMonsters;
    if (playerIsMonster) { isM[0] = true; need--; }
    while (need > 0)
    {
        int k = 1 + irand(NUM_ENT - 1);
        if (!isM[k]) { isM[k] = true; need--; }
    }
    int gor = 0;
    for (int i = 0; i < NUM_ENT; i++)
    {
        Monster &m = ents[i];
        memset(&m, 0, sizeof(m));
        m.player = (i == 0);
        m.isMonster = isM[i];
        if (m.player) m.type = selectedType;
        else if (m.isMonster) m.type = T_RIPPER;
        else m.type = (gor++) % 3;
        m.onGround = m.wasGround = true;
        m.abilCd = m.isMonster ? 2.0f : 0.0f;
        m.face = frand() * 6.28f;
        m.survived = ROUND_SECONDS;
        m.freeze = m.isMonster ? 3.0f : 0.0f; // the monsters start a little late

        for (int tries = 0; tries < 80; tries++)
        {
            if (!findSpawn(m)) continue;
            bool ok = true;
            for (int j = 0; j < i; j++)
                if (distXZ(m, ents[j]) < 650.0f) ok = false;
            if (ok) break;
        }
    }
    // Make sure the monsters start far from the gorilla player.
    if (!playerIsMonster)
        for (int k = 0; k < NUM_ENT; k++)
            if (ents[k].isMonster)
                for (int tries = 0; tries < 60 && distXZ(ents[k], ents[0]) < 1500.0f; tries++)
                    findSpawn(ents[k]);

    camYaw = 0.0f;
    camPitch = firstPerson ? 0.0f : (hasCeiling() ? 0.26f : 0.38f);
    lookVX = lookVY = 0.0f;
    timeLeft = ROUND_SECONDS;
    stamina = 1.0f;
    gameTime = 0.0f;
    countdown = 3.0f;
    goT = 0.0f;
    camInit = false;
    camShake = 0.0f;
    focalMul = 1.0f;
    paused = false;
}

// ---------------------------------------------------------------------------
// Physics helpers
// ---------------------------------------------------------------------------
static float groundAt(float x, float z, float prevBottom, float rad, int skipBody)
{
    float g = 0.0f;
    for (int i = 0; i < numSolids; i++)
    {
        const Solid &s = solids[i];
        if (s.top <= prevBottom + STEP && s.top > g && fabsf(x - s.cx) < s.hx + rad && fabsf(z - s.cz) < s.hz + rad)
            g = s.top;
    }
    for (int i = 0; i < numBodies; i++)
    {
        if (i == skipBody) continue;
        const Body &b = bodies[i];
        float top = b.y + b.hy;
        if (top <= prevBottom + STEP && top > g && fabsf(x - b.x) < b.hx + rad && fabsf(z - b.z) < b.hz + rad)
            g = top;
    }
    return g;
}

static bool bodyHitsSolid(const Body &b)
{
    float bottom = b.y - b.hy;
    for (int i = 0; i < numSolids; i++)
    {
        const Solid &s = solids[i];
        if (s.top <= bottom + STEP) continue;
        if (fabsf(b.x - s.cx) < s.hx + b.hx && fabsf(b.z - s.cz) < s.hz + b.hz) return true;
    }
    return false;
}

static void physics(Monster &m, float dt, bool jumpPressed, bool jumpHeld)
{
    // Solid walls and trunks: slide along them (velocity into the wall is removed).
    for (int i = 0; i < numSolids; i++)
    {
        const Solid &s = solids[i];
        if (s.top <= m.y + STEP) continue;
        float ex = s.hx + RAD, ez = s.hz + RAD, dx = m.x - s.cx, dz = m.z - s.cz;
        if (fabsf(dx) >= ex || fabsf(dz) >= ez) continue;
        float px = ex - fabsf(dx), pz = ez - fabsf(dz);
        if (px < pz)
        {
            m.x += dx >= 0 ? px : -px;
            if ((dx >= 0) == (m.vx < 0)) m.vx = 0.0f;
        }
        else
        {
            m.z += dz >= 0 ? pz : -pz;
            if ((dz >= 0) == (m.vz < 0)) m.vz = 0.0f;
        }
    }
    // Pushable bodies: the entity shoves them along; if they are jammed against a wall the entity stops.
    for (int i = 0; i < numBodies; i++)
    {
        Body &b = bodies[i];
        float top = b.y + b.hy, bottom = b.y - b.hy;
        if (top <= m.y + STEP || bottom > m.y + 175.0f) continue;
        float ex = b.hx + RAD, ez = b.hz + RAD, dx = m.x - b.x, dz = m.z - b.z;
        if (fabsf(dx) >= ex || fabsf(dz) >= ez) continue;
        float px = ex - fabsf(dx), pz = ez - fabsf(dz);
        float ox = b.x, oz = b.z;
        if (px < pz)
        {
            float sgn = dx >= 0 ? 1.0f : -1.0f;
            b.x -= sgn * px;
            b.vx = approach(b.vx, m.vx * 0.9f, 12.0f, dt);
            if (bodyHitsSolid(b)) { b.x = ox; m.x += sgn * px; m.vx = 0; b.vx = 0; }
            else m.vx *= 0.82f;
        }
        else
        {
            float sgn = dz >= 0 ? 1.0f : -1.0f;
            b.z -= sgn * pz;
            b.vz = approach(b.vz, m.vz * 0.9f, 12.0f, dt);
            if (bodyHitsSolid(b)) { b.z = oz; m.z += sgn * pz; m.vz = 0; b.vz = 0; }
            else m.vz *= 0.82f;
        }
        b.yawV += (frand() - 0.5f) * 0.4f;
    }
    m.x = clampf(m.x, 60.0f, ARENA_W - 60.0f);
    m.z = clampf(m.z, 60.0f, ARENA_D - 60.0f);

    // Jumping: input buffer + coyote time + variable height.
    if (jumpPressed) m.jumpBuf = 0.12f;
    if (m.onGround) m.coyote = 0.10f; else m.coyote -= dt;
    if (m.jumpBuf > 0.0f) m.jumpBuf -= dt;
    if (m.jumpBuf > 0.0f && m.coyote > 0.0f && m.freeze <= 0.0f)
    {
        m.vy = JUMP_V;
        m.onGround = false;
        m.coyote = 0.0f;
        m.jumpBuf = 0.0f;
    }
    if (!jumpHeld && m.vy > 300.0f) m.vy -= GRAV * 1.6f * dt; // let go early = shorter hop

    float prevY = m.y, prevVy = m.vy;
    m.vy -= GRAV * dt;
    m.y += m.vy * dt;

    float ground = groundAt(m.x, m.z, prevY, RAD * 0.55f, -1);
    bool wasAir = !m.onGround;
    if (m.y <= ground + 0.5f && m.vy <= 0.0f)
    {
        m.y = ground;
        m.vy = 0.0f;
        m.onGround = true;
        if (wasAir && prevVy < -450.0f)
        {
            m.landT = 0.28f;
            burst(m.x, m.y + 6, m.z, 8, hasCeiling() ? Color{170, 150, 100} : Color{150, 130, 90}, 220.0f, 6.0f, false);
            if (m.player) shake(clampf(-prevVy / 3000.0f, 0.0f, 0.5f));
        }
    }
    else
    {
        m.onGround = false;
    }
}

static void updateBodies(float dt)
{
    for (int i = 0; i < numBodies; i++)
    {
        Body &b = bodies[i];
        float prevBottom = b.y - b.hy;
        b.vy -= GRAV * dt;
        b.y += b.vy * dt;
        float ground = groundAt(b.x, b.z, prevBottom, b.hx * 0.6f, i);
        b.onGround = false;
        if (b.y - b.hy <= ground + 0.5f && b.vy <= 0.0f)
        {
            if (b.vy < -350.0f) b.vy = -b.vy * 0.22f; else b.vy = 0.0f;
            b.y = ground + b.hy;
            b.onGround = (b.vy == 0.0f);
        }
        b.x += b.vx * dt;
        b.z += b.vz * dt;
        float fr = expf(-(b.onGround ? 3.4f : 0.15f) * dt);
        b.vx *= fr;
        b.vz *= fr;
        b.yaw += b.yawV * dt;
        b.yawV *= expf(-2.5f * dt);

        // Walls and trunks.
        float bottom = b.y - b.hy;
        for (int s = 0; s < numSolids; s++)
        {
            const Solid &so = solids[s];
            if (so.top <= bottom + STEP) continue;
            float ex = so.hx + b.hx, ez = so.hz + b.hz, dx = b.x - so.cx, dz = b.z - so.cz;
            if (fabsf(dx) >= ex || fabsf(dz) >= ez) continue;
            float px = ex - fabsf(dx), pz = ez - fabsf(dz);
            if (px < pz) { b.x += dx >= 0 ? px : -px; b.vx *= -0.3f; }
            else { b.z += dz >= 0 ? pz : -pz; b.vz *= -0.3f; }
        }
        if (b.x < b.hx + 40) { b.x = b.hx + 40; b.vx *= -0.3f; }
        if (b.x > ARENA_W - b.hx - 40) { b.x = ARENA_W - b.hx - 40; b.vx *= -0.3f; }
        if (b.z < b.hz + 40) { b.z = b.hz + 40; b.vz *= -0.3f; }
        if (b.z > ARENA_D - b.hz - 40) { b.z = ARENA_D - b.hz - 40; b.vz *= -0.3f; }

        // Crates bump into each other.
        for (int j = i + 1; j < numBodies; j++)
        {
            Body &o = bodies[j];
            if (fabsf(b.y - o.y) >= b.hy + o.hy - 4.0f) continue;
            float ex = b.hx + o.hx, ez = b.hz + o.hz, dx = b.x - o.x, dz = b.z - o.z;
            if (fabsf(dx) >= ex || fabsf(dz) >= ez) continue;
            float px = ex - fabsf(dx), pz = ez - fabsf(dz);
            if (px < pz)
            {
                float s = dx >= 0 ? 1.0f : -1.0f;
                b.x += s * px * 0.5f; o.x -= s * px * 0.5f;
                float t = b.vx; b.vx = o.vx * 0.6f + t * 0.1f; o.vx = t * 0.6f + o.vx * 0.1f;
            }
            else
            {
                float s = dz >= 0 ? 1.0f : -1.0f;
                b.z += s * pz * 0.5f; o.z -= s * pz * 0.5f;
                float t = b.vz; b.vz = o.vz * 0.6f + t * 0.1f; o.vz = t * 0.6f + o.vz * 0.1f;
            }
        }
    }
}

static void spawnGibs(const Monster &m, float fromX, float fromZ)
{
    Color fur = TYPE_COLORS[m.type], dark = mulC(fur, 0.6f);
    struct Piece { float lx, ly, lz, hx, hy, hz; bool d; };
    static const Piece PC[] = {
        {0, 164, 18, 26, 23, 23, false}, {0, 110, 0, 46, 30, 30, false}, {0, 70, 0, 38, 14, 26, true},
        {-64, 86, 0, 13, 50, 13, false}, {64, 86, 0, 13, 50, 13, false},
        {-24, 26, 0, 14, 26, 15, true}, {24, 26, 0, 14, 26, 15, true}, {0, 134, 0, 56, 12, 30, false}};
    float dx = m.x - fromX, dz = m.z - fromZ, d = sqrtf(dx * dx + dz * dz) + 0.001f;
    dx /= d; dz /= d;
    for (const Piece &p : PC)
    {
        Gib &g = gibs[gibNext];
        gibNext = (gibNext + 1) % MAX_GIBS;
        float sy = sinf(m.face), cy = cosf(m.face);
        g.x = m.x + p.lx * cy + p.lz * sy;
        g.z = m.z - p.lx * sy + p.lz * cy;
        g.y = m.y + p.ly;
        float sp = frange(300, 700);
        g.vx = dx * sp + (frand() - 0.5f) * 500.0f;
        g.vz = dz * sp + (frand() - 0.5f) * 500.0f;
        g.vy = frange(500, 1100);
        g.yaw = m.face; g.pitch = 0;
        g.yawV = (frand() - 0.5f) * 14.0f;
        g.pitchV = (frand() - 0.5f) * 14.0f;
        g.hx = p.hx; g.hy = p.hy; g.hz = p.hz;
        g.c = p.d ? dark : fur;
        g.life = 14.0f;
        g.active = true;
        g.blood = bloodOn;
    }
}

static void updateGibs(float dt)
{
    for (int i = 0; i < MAX_GIBS; i++)
    {
        Gib &g = gibs[i];
        if (!g.active) continue;
        g.life -= dt;
        if (g.life <= 0.0f) { g.active = false; continue; }
        float r = fmaxf(g.hx, fmaxf(g.hy, g.hz)) * 0.7f;
        float prevBottom = g.y - r;
        g.vy -= GRAV * dt;
        g.x += g.vx * dt; g.y += g.vy * dt; g.z += g.vz * dt;
        g.yaw += g.yawV * dt; g.pitch += g.pitchV * dt;

        float ground = groundAt(g.x, g.z, prevBottom, 10.0f, -1);
        if (g.y - r <= ground)
        {
            g.y = ground + r;
            if (g.vy < -260.0f) g.vy = -g.vy * 0.38f; else g.vy = 0.0f;
            g.vx *= 0.72f; g.vz *= 0.72f;
            g.yawV *= 0.6f; g.pitchV *= 0.5f;
            if (g.vy == 0.0f) g.pitch = approach(g.pitch, 0.0f, 6.0f, dt);
            if (g.blood && frand() < 0.35f && (fabsf(g.vx) + fabsf(g.vz)) > 120.0f) addDecal(g.x, g.z, 22.0f, BLOOD_DARK);
        }
        else if (g.blood && frand() < 0.5f)
        {
            spawnPart(g.x, g.y, g.z, 0, 0, 0, 0.6f, 5.0f, BLOOD, true);
        }
        for (int s = 0; s < numSolids; s++)
        {
            const Solid &so = solids[s];
            if (so.top <= g.y - r + 6.0f) continue;
            float ex = so.hx + r, ez = so.hz + r, dx = g.x - so.cx, dz = g.z - so.cz;
            if (fabsf(dx) >= ex || fabsf(dz) >= ez) continue;
            float px = ex - fabsf(dx), pz = ez - fabsf(dz);
            if (px < pz) { g.x += dx >= 0 ? px : -px; g.vx *= -0.4f; }
            else { g.z += dz >= 0 ? pz : -pz; g.vz *= -0.4f; }
        }
        g.x = clampf(g.x, 40.0f, ARENA_W - 40.0f);
        g.z = clampf(g.z, 40.0f, ARENA_D - 40.0f);
    }
}

// ---------------------------------------------------------------------------
// Skeleton (shared by the living pose and the ragdoll)
// ---------------------------------------------------------------------------
enum { J_HEAD, J_NECK, J_CHEST, J_PELVIS, J_SHL, J_SHR, J_ELL, J_ELR, J_HAL, J_HAR,
       J_HIPL, J_HIPR, J_KNL, J_KNR, J_ANL, J_ANR, J_TOL, J_TOR, NJ };
struct Skel { Vec3 p[NJ]; };
struct Dims { float thigh, shin, foot, upper, fore, abd, up, shW, hipW, headUp, armBase; };

static Dims dimsFor(int type)
{
    if (type == T_RIPPER) return {58, 56, 34, 76, 72, 52, 42, 40, 20, 26, 0.12f};
    return {44, 42, 30, 64, 60, 44, 36, 52, 24, 22, 0.30f};
}

static inline Vec3 vadd(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static inline Vec3 vsub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static inline Vec3 vmul(Vec3 a, float k) { return {a.x * k, a.y * k, a.z * k}; }
static inline float vdot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline Vec3 vcross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static inline Vec3 vnorm(Vec3 a)
{
    float l = sqrtf(vdot(a, a));
    return l < 1e-4f ? Vec3{0, 1, 0} : vmul(a, 1.0f / l);
}
static inline Vec3 vlerp(Vec3 a, Vec3 b, float t) { return vadd(a, vmul(vsub(b, a), t)); }

// Pose from the animation state: stride, knees, ankles, elbows, lean, landing squat and the attack animations.
static void computeSkel(const Monster &m, float t, Skel &S)
{
    const Dims D = dimsFor(m.type);
    float amp = m.amp;
    bool air = !m.onGround;
    float lean = m.lean + (m.wounded ? 0.16f : 0.0f);
    float dip = sinf(clampf(m.landT / 0.28f, 0.0f, 1.0f) * 3.14159f);
    float idle = sinf(t * 2.2f) * (1.0f - amp);

    float aTh[2], fl[2];
    for (int s = 0; s < 2; s++)
    {
        float ph = m.bob + s * 3.14159f;
        aTh[s] = sinf(ph) * amp * 0.85f;
        fl[s] = 0.12f + amp * 0.95f * fmaxf(0.0f, cosf(ph)) + dip * 0.9f;
        if (air) { aTh[s] = (s == 0) ? 0.5f : 0.1f; fl[s] = (m.vy > 0.0f) ? 1.1f : 0.4f; }
    }
    const float ANK = 8.0f;
    float hh0 = D.thigh * cosf(aTh[0]) + D.shin * cosf(aTh[0] - fl[0]) + ANK;
    float hh1 = D.thigh * cosf(aTh[1]) + D.shin * cosf(aTh[1] - fl[1]) + ANK;
    float pelvisY = fmaxf(hh0, hh1);

    float sy = sinf(m.face), cy = cosf(m.face);
    auto W = [&](float lx, float ly, float lz) -> Vec3 { return {m.x + lx * cy + lz * sy, m.y + ly, m.z - lx * sy + lz * cy}; };
    float cl = cosf(lean), sl = sinf(lean);
    auto UP = [&](float lx, float dy, float dz) -> Vec3 {
        float y = dy * cl - dz * sl, z = dy * sl + dz * cl;
        return W(lx, pelvisY + y, z);
    };
    float breathe = idle * 1.5f;
    S.p[J_PELVIS] = W(0, pelvisY, 0);
    S.p[J_CHEST] = UP(0, D.abd, 2);
    S.p[J_NECK] = UP(0, D.abd + D.up + breathe, 8);
    S.p[J_HEAD] = UP(0, D.abd + D.up + D.headUp + 6 + breathe, 20);
    float shy = D.abd + D.up - 8;
    S.p[J_SHL] = UP(-D.shW, shy, 4);
    S.p[J_SHR] = UP(D.shW, shy, 4);

    bool atk1 = m.atkT > 0.0f && m.atkKind == 1, atk2 = m.atkT > 0.0f && m.atkKind == 2;
    float u = m.atkT > 0.0f ? 1.0f - m.atkT / (m.atkKind == 2 ? RIP_T : PUNCH_T) : 0.0f;
    float fx = sy, fz = cy, rx = cy, rz = -sy;
    for (int s = 0; s < 2; s++)
    {
        float side = s ? 1.0f : -1.0f;
        float al = D.armBase - aTh[s] * 0.9f + idle * 0.03f;
        float eb = 0.2f + 0.7f * clampf((al - D.armBase) / 0.8f, 0.0f, 1.0f);
        float splay = 0.12f;
        if (air) { al = 0.7f + (m.vy > 0.0f ? 0.5f : 0.0f); eb = 0.9f; splay = 0.35f; }
        if (atk1)
        {
            if (s == 1)
            {
                if (u < 0.35f) { float k = u / 0.35f; al += (-0.9f - al) * k; eb += (1.0f - eb) * k; }
                else if (u < 0.6f) { float k = (u - 0.35f) / 0.25f; al = -0.9f + 2.35f * k; eb = 1.0f - 0.85f * k; }
                else { float k = (u - 0.6f) / 0.4f; al = 1.45f + (al - 1.45f) * k; eb = 0.15f + (eb - 0.15f) * k; }
            }
            else { al = 0.9f; eb = 1.2f; }
        }
        else if (atk2)
        {
            if (u < 0.45f) { float k = u / 0.45f; al += (1.3f - al) * k; eb += (0.5f - eb) * k; splay = 0.12f - 0.08f * k; }
            else if (u < 0.75f) { float k = (u - 0.45f) / 0.3f; al = 1.3f - 1.1f * k; eb = 0.5f + 0.6f * k; splay = 0.04f + 0.9f * k; }
            else { float k = (u - 0.75f) / 0.25f; al = 0.2f + (al - 0.2f) * k; eb = 1.1f + (eb - 1.1f) * k; splay = 0.94f + (0.12f - 0.94f) * k; }
        }
        auto seg = [&](Vec3 from, float len, float ang, float sp) -> Vec3 {
            float fw = sinf(ang) * len, dn = cosf(ang) * len, lat = side * len * sp;
            return {from.x + fx * fw + rx * lat, from.y - dn, from.z + fz * fw + rz * lat};
        };
        Vec3 sh = S.p[s ? J_SHR : J_SHL];
        Vec3 el = seg(sh, D.upper, al, splay);
        Vec3 ha = seg(el, D.fore, al + eb, splay * 0.6f);
        S.p[s ? J_ELR : J_ELL] = el;
        S.p[s ? J_HAR : J_HAL] = ha;
    }

    for (int s = 0; s < 2; s++)
    {
        float hx = (s ? 1.0f : -1.0f) * D.hipW;
        float a = aTh[s], b2 = aTh[s] - fl[s];
        S.p[s ? J_HIPR : J_HIPL] = W(hx, pelvisY, 0);
        S.p[s ? J_KNR : J_KNL] = W(hx, pelvisY - D.thigh * cosf(a), D.thigh * sinf(a));
        Vec3 an = W(hx, pelvisY - D.thigh * cosf(a) - D.shin * cosf(b2), D.thigh * sinf(a) + D.shin * sinf(b2));
        S.p[s ? J_ANR : J_ANL] = an;
        float tilt = clampf(-b2 * 0.6f, -0.7f, 0.35f);
        S.p[s ? J_TOR : J_TOL] = {an.x + sy * cosf(tilt) * D.foot, an.y - sinf(tilt) * D.foot, an.z + cy * cosf(tilt) * D.foot};
    }
}

// A box stretched between two joints.
static void bone(Vec3 a, Vec3 b, float hx, float hy, Color c, float yawFix, float emis = 0.0f)
{
    float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    float len = sqrtf(dx * dx + dy * dy + dz * dz);
    if (len < 1.0f) return;
    float hl = sqrtf(dx * dx + dz * dz);
    float yaw = (hl < 0.25f * len) ? yawFix : atan2f(dx, dz);
    float pitch = -asinf(clampf(dy / len, -1.0f, 1.0f));
    drawBoxR((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, (a.z + b.z) * 0.5f, hx, hy, len * 0.5f, yaw, pitch, c, emis);
}

struct Frame { Vec3 R, U, F; float yaw, pitch; };
static Frame torsoFrame(const Skel &S)
{
    Frame fr;
    fr.U = vnorm(vsub(S.p[J_NECK], S.p[J_PELVIS]));
    Vec3 r = vsub(S.p[J_SHR], S.p[J_SHL]);
    fr.F = vnorm(vcross(r, fr.U));
    fr.R = vnorm(vcross(fr.U, fr.F));
    fr.yaw = atan2f(fr.F.x, fr.F.z);
    fr.pitch = atan2f(vdot(fr.U, fr.F), fr.U.y);
    return fr;
}

static void drawSkel(const Skel &S, int type, bool stunned, float gore, float mouth, bool wounded, bool detail)
{
    Frame fr = torsoFrame(S);
    bool rip = (type == T_RIPPER);
    if (!bloodOn) { gore = 0.0f; wounded = false; }
    Color base = TYPE_COLORS[type];
    if (stunned) base = lerpC(base, {205, 220, 255}, 0.45f);
    Color fur = base, dark = mulC(base, 0.55f), light = lerpC(base, {214, 204, 188}, 0.16f);
    Color skin = rip ? Color{112, 100, 108} : Color{40, 35, 33};
    Color boneC = {232, 226, 206};
    Color foreC = gore > 0.0f ? lerpC(fur, BLOOD, clampf(gore * 0.7f, 0.0f, 0.7f)) : fur;
    Color handC = gore > 0.0f ? lerpC(skin, BLOOD, clampf(gore, 0.0f, 0.9f)) : skin;

    auto at = [&](Vec3 c, float x, float y, float z) -> Vec3 {
        return {c.x + fr.R.x * x + fr.U.x * y + fr.F.x * z, c.y + fr.R.y * x + fr.U.y * y + fr.F.y * z,
                c.z + fr.R.z * x + fr.U.z * y + fr.F.z * z};
    };
    auto box = [&](Vec3 c, float hx, float hy, float hz, Color col, float emis = 0.0f) {
        drawBoxR(c.x, c.y, c.z, hx, hy, hz, fr.yaw, fr.pitch, col, emis);
    };
    const int SG = detail ? 9 : 6, RG = detail ? 6 : 4;
    auto bn = [&](Vec3 a, Vec3 b, float r0, float r1, Color col, float emis = 0.0f) { drawCylinder(a, b, r0, r1, col, SG, emis); };
    auto cube = [&](Vec3 c, float r, Color col) { drawEllipsoid(c.x, c.y, c.z, r, r, r, 0.0f, 0.0f, col, 0.0f, SG, RG); };
    auto el = [&](Vec3 c, float rx, float ry, float rz, Color col, float emis = 0.0f) {
        drawEllipsoid(c.x, c.y, c.z, rx, ry, rz, fr.yaw, fr.pitch, col, emis, SG, RG);
    };

    const Vec3 pel = S.p[J_PELVIS], chest = S.p[J_CHEST], neck = S.p[J_NECK], head = S.p[J_HEAD];
    Vec3 spine = vsub(chest, pel);

    // ---- torso ----
    if (!rip)
    {
        el(vlerp(pel, chest, 0.12f), 40, 32, 32, dark);                                    // hips
        el(vlerp(pel, chest, 0.5f), 46, 50, 38, fur);                                      // belly
        el(vlerp(chest, neck, 0.3f), 66, 48, 40, fur);                                     // chest and shoulder mass
        el(at(vlerp(chest, neck, 0.5f), 0, 12, -14), 56, 26, 30, dark);                    // silverback saddle
        if (detail)
        {
            el(at(vlerp(pel, chest, 0.55f), 0, 0, 29), 26, 20, 8, light);                  // belly patch
            el(at(vlerp(chest, neck, 0.4f), 0, -2, 34), 38, 25, 8, light);                 // chest patch
        }
    }
    else
    {
        el(vlerp(pel, chest, 0.1f), 28, 24, 22, dark);
        el(vlerp(pel, chest, 0.55f), 30, 38, 24, fur);
        el(vlerp(chest, neck, 0.3f), 46, 36, 28, fur);
        if (detail)
        {
            for (int k = 0; k < 4; k++) // exposed ribs
                box(at(vlerp(chest, neck, 0.1f), 0, -10.0f + k * 9.0f, 24), 30 - k * 2, 1.8f, 2.4f, boneC);
            for (int k = 0; k < 5; k++) // spine spikes
            {
                Vec3 b0 = at(vlerp(pel, neck, 0.15f + k * 0.17f), 0, 0, -20);
                bn(b0, at(b0, 0, 8, -16), 3.0f, 0.8f, boneC);
            }
        }
    }

    // ---- head ----
    bn(neck, head, rip ? 15 : 24, rip ? 14 : 22, dark);
    if (!rip)
    {
        el(head, 27, 25, 27, dark);
        el(at(head, 0, 11, 20), 23, 7, 9, dark);                                           // brow
        el(at(head, 0, -2, 20), 20, 18, 9, skin);                                          // face
        el(at(head, 0, -9 - mouth * 4, 24), 15, 10, 10, lerpC(skin, {120, 100, 90}, 0.4f));// muzzle
        el(at(head, 0, -17 - mouth * 8, 22), 13, 5, 11, dark);                             // jaw
        if (detail)
        {
            el(at(head, 0, 23, -6), 7, 9, 22, dark);                                       // crest
            el(at(head, -9, 4, 25.5f), 3.2f, 2.4f, 1.6f, {78, 52, 36});   // small deep-set eyes
            el(at(head, 9, 4, 25.5f), 3.2f, 2.4f, 1.6f, {78, 52, 36});
            el(at(head, -9, 4, 26.6f), 1.5f, 1.6f, 0.8f, {8, 6, 6});
            el(at(head, 9, 4, 26.6f), 1.5f, 1.6f, 0.8f, {8, 6, 6});
            el(at(head, -28, 0, -2), 4, 8, 6, dark);                                       // ears
            el(at(head, 28, 0, -2), 4, 8, 6, dark);
        }
    }
    else
    {
        el(at(head, 0, 4, 10), 17, 22, 28, skin);
        el(at(head, 0, -15 - mouth * 14, 20), 12, 6, 18, dark);                          // lower jaw
        el(at(head, -9, 8, 33), 4.5f, 3.8f, 3, {255, 40, 30}, 1.0f);                      // glowing eyes
        el(at(head, 9, 8, 33), 4.5f, 3.8f, 3, {255, 40, 30}, 1.0f);
        if (detail)
        {
            for (int k = -3; k <= 3; k++)
            {
                bn(at(head, k * 3.6f, -8, 37), at(head, k * 3.6f, -13, 37), 1.5f, 0.2f, {240, 236, 220});
                bn(at(head, k * 3.6f, -11 - mouth * 14, 33), at(head, k * 3.6f, -6 - mouth * 14, 33), 1.5f, 0.2f, {240, 236, 220});
            }
            bn(at(head, -12, 18, -2), at(head, -22, 46, -18), 5.0f, 1.0f, boneC);        // horns
            bn(at(head, 12, 18, -2), at(head, 22, 46, -18), 5.0f, 1.0f, boneC);
        }
    }

    // ---- arms ----
    for (int s = 0; s < 2; s++)
    {
        Vec3 sh = S.p[J_SHL + s], el = S.p[J_ELL + s], ha = S.p[J_HAL + s];
        Vec3 dirF = vnorm(vsub(ha, el));
        cube(sh, rip ? 17.0f : 25.0f, fur);
        bn(sh, el, rip ? 12.0f : 19.0f, rip ? 10.0f : 16.0f, fur);
        cube(el, rip ? 10.5f : 16.0f, dark);
        bn(el, ha, rip ? 10.0f : 16.0f, rip ? 8.0f : 13.0f, foreC);
        cube(ha, rip ? 8.0f : 13.0f, handC);
        Vec3 tip = vadd(ha, vmul(dirF, rip ? 22.0f : 24.0f));
        bn(ha, tip, rip ? 8.0f : 14.0f, rip ? 5.0f : 10.0f, handC);
        if (detail)
        {
            if (!rip)
            {
                for (int k = -2; k <= 1; k++) cube(at(tip, k * 7.0f + 3.5f, 0, 0), 5.2f, handC);
            }
            else
            {
                for (int k = -1; k <= 1; k++)
                {
                    Vec3 b0 = at(tip, k * 6.0f, 0, 0);
                    bn(b0, vadd(b0, vmul(dirF, 30.0f)), 2.4f, 0.4f, gore > 0.2f ? lerpC(boneC, BLOOD, gore * 0.8f) : boneC);
                }
                bn(vadd(el, vmul(dirF, 18.0f)), vadd(ha, vmul(dirF, 8.0f)), 1.5f, 4.5f, boneC);
                bn(at(sh, 0, 8, 0), at(sh, (s ? 16.0f : -16.0f), 30, -4), 5.0f, 0.8f, boneC);  // shoulder spike
            }
        }
    }

    // ---- legs ----
    for (int s = 0; s < 2; s++)
    {
        Vec3 hp = S.p[J_HIPL + s], kn = S.p[J_KNL + s], an = S.p[J_ANL + s], to = S.p[J_TOL + s];
        cube(hp, rip ? 15.0f : 23.0f, dark);
        bn(hp, kn, rip ? 14.0f : 22.0f, rip ? 11.0f : 17.0f, fur);
        cube(kn, rip ? 11.0f : 17.0f, dark);
        bn(kn, an, rip ? 11.0f : 17.0f, rip ? 8.0f : 12.0f, fur);
        cube(an, rip ? 8.0f : 12.0f, dark);
        bn(an, to, rip ? 8.0f : 12.0f, 7.0f, dark);
        if (detail)
        {
            if (!rip) cube(to, 8.0f, dark);
            else
                for (int k = -1; k <= 1; k++)
                {
                    Vec3 b0 = at(to, k * 5.0f, 0, 0);
                    bn(b0, at(b0, 0, -1, 18), 2.4f, 0.4f, boneC);
                }
        }
    }

    // ---- wounds ----
    if (wounded)
    {
        el(at(chest, 12, 0, 36), 13, 11, 4, BLOOD);
        el(at(chest, 14, -16, 34), 3.5f, 14, 3, BLOOD_DARK);
        cube(S.p[J_ELL], 15.0f, BLOOD_DARK);
    }
}

// ---------------------------------------------------------------------------
// Ragdoll (verlet points joined by distance constraints; limbs can be torn off)
// ---------------------------------------------------------------------------
#define MAX_RAG 6
static const int8_t CON[][2] = {
    {J_HEAD, J_NECK}, {J_NECK, J_CHEST}, {J_CHEST, J_PELVIS}, {J_NECK, J_SHL}, {J_NECK, J_SHR},
    {J_SHL, J_ELL}, {J_SHR, J_ELR}, {J_ELL, J_HAL}, {J_ELR, J_HAR},
    {J_PELVIS, J_HIPL}, {J_PELVIS, J_HIPR}, {J_HIPL, J_KNL}, {J_HIPR, J_KNR}, {J_KNL, J_ANL}, {J_KNR, J_ANR},
    {J_ANL, J_TOL}, {J_ANR, J_TOR},
    {J_CHEST, J_SHL}, {J_CHEST, J_SHR}, {J_SHL, J_SHR}, {J_HIPL, J_HIPR}, {J_CHEST, J_HIPL}, {J_CHEST, J_HIPR},
    {J_PELVIS, J_SHL}, {J_PELVIS, J_SHR}, {J_NECK, J_PELVIS}, {J_HEAD, J_CHEST}, {J_HEAD, J_SHL}, {J_HEAD, J_SHR},
    {J_NECK, J_HIPL}, {J_NECK, J_HIPR}};
static const int NCON = (int)(sizeof(CON) / sizeof(CON[0]));

struct Ragdoll
{
    bool active;
    Skel S, Q;
    float len[32];
    bool broken[32];
    bool spurt[NJ];
    float life, age, bleedT, poolT;
    int type;
    float gore;
};
static Ragdoll rags[MAX_RAG];
static int ragNext = 0;

static void clearRagdolls() { memset(rags, 0, sizeof(rags)); }

static void tearLimb(Ragdoll &r, int g)
{
    static const int ROOT[5] = {J_SHL, J_SHR, J_HIPL, J_HIPR, J_HEAD};
    static const int ANCH[5] = {J_CHEST, J_CHEST, J_PELVIS, J_PELVIS, J_NECK};
    int pt = ROOT[g];
    for (int c = 0; c < NCON; c++)
    {
        int a = CON[c][0], b = CON[c][1];
        int o = (a == pt) ? b : (b == pt ? a : -1);
        if (o < 0) continue;
        bool torso = (o == J_NECK || o == J_CHEST || o == J_PELVIS || o == J_SHL || o == J_SHR || o == J_HIPL || o == J_HIPR || o == J_HEAD);
        if (torso) r.broken[c] = true;
    }
    r.spurt[pt] = true;
    r.spurt[ANCH[g]] = true;
}

static void spawnRagdoll(const Monster &m, float fromX, float fromZ, float gore)
{
    Ragdoll &r = rags[ragNext];
    ragNext = (ragNext + 1) % MAX_RAG;
    memset(&r, 0, sizeof(r));
    computeSkel(m, gameTime, r.S);
    r.Q = r.S;
    for (int c = 0; c < NCON; c++)
    {
        Vec3 d = vsub(r.S.p[CON[c][0]], r.S.p[CON[c][1]]);
        r.len[c] = sqrtf(vdot(d, d));
    }
    float dx = m.x - fromX, dz = m.z - fromZ, dl = sqrtf(dx * dx + dz * dz) + 0.001f;
    dx /= dl; dz /= dl;
    const float h = 1.0f / 60.0f;
    for (int j = 0; j < NJ; j++)
    {
        float k = 0.7f + frand() * 0.6f;
        float vx = (dx * 620.0f + (frand() - 0.5f) * 260.0f) * k;
        float vz = (dz * 620.0f + (frand() - 0.5f) * 260.0f) * k;
        float vy = (330.0f + frand() * 330.0f) * (j == J_HEAD ? 1.3f : 1.0f);
        r.Q.p[j] = {r.S.p[j].x - vx * h, r.S.p[j].y - vy * h, r.S.p[j].z - vz * h};
    }
    // Tear two or three pieces off.
    int pieces = 2 + irand(2);
    bool used[5] = {false, false, false, false, false};
    for (int i = 0; i < pieces; i++)
    {
        int g;
        do { g = irand(5); } while (used[g]);
        used[g] = true;
        tearLimb(r, g);
    }
    r.active = true;
    r.life = 40.0f;
    r.bleedT = 3.0f;
    r.poolT = 9.0f;
    r.type = m.type;
    r.gore = gore;
}

static void updateRagdolls(float dt)
{
    const int SUB = 2;
    float h = dt / SUB;
    for (int i = 0; i < MAX_RAG; i++)
    {
        Ragdoll &r = rags[i];
        if (!r.active) continue;
        r.life -= dt;
        r.age += dt;
        if (r.life <= 0.0f) { r.active = false; continue; }
        for (int sub = 0; sub < SUB; sub++)
        {
            for (int j = 0; j < NJ; j++)
            {
                Vec3 &p = r.S.p[j], &q = r.Q.p[j];
                Vec3 v = {(p.x - q.x) * 0.996f, (p.y - q.y) * 0.996f, (p.z - q.z) * 0.996f};
                q = p;
                p.x += v.x; p.y += v.y - GRAV * h * h; p.z += v.z;
            }
            for (int it = 0; it < 6; it++)
                for (int c = 0; c < NCON; c++)
                {
                    if (r.broken[c]) continue;
                    Vec3 &a = r.S.p[CON[c][0]], &b = r.S.p[CON[c][1]];
                    Vec3 d = vsub(b, a);
                    float l = sqrtf(vdot(d, d)) + 1e-5f;
                    float f = (l - r.len[c]) / l * 0.5f;
                    a.x += d.x * f; a.y += d.y * f; a.z += d.z * f;
                    b.x -= d.x * f; b.y -= d.y * f; b.z -= d.z * f;
                }
            for (int j = 0; j < NJ; j++)
            {
                Vec3 &p = r.S.p[j], &q = r.Q.p[j];
                const float R = 9.0f;
                float gnd = groundAt(p.x, p.z, p.y, 8.0f, -1);
                if (p.y < gnd + R)
                {
                    float vy = p.y - q.y;
                    p.y = gnd + R;
                    q.y = p.y + (vy < -20.0f * h ? vy * 0.22f : 0.0f);
                    q.x = p.x - (p.x - q.x) * 0.72f;
                    q.z = p.z - (p.z - q.z) * 0.72f;
                }
                for (int s = 0; s < numSolids; s++)
                {
                    const Solid &so = solids[s];
                    if (so.top <= p.y - R + 6.0f) continue;
                    float ex = so.hx + R, ez = so.hz + R, dx = p.x - so.cx, dz = p.z - so.cz;
                    if (fabsf(dx) >= ex || fabsf(dz) >= ez) continue;
                    float px = ex - fabsf(dx), pz = ez - fabsf(dz);
                    if (px < pz) { p.x += dx >= 0 ? px : -px; q.x = p.x; }
                    else { p.z += dz >= 0 ? pz : -pz; q.z = p.z; }
                }
                p.x = clampf(p.x, 40.0f, ARENA_W - 40.0f);
                p.z = clampf(p.z, 40.0f, ARENA_D - 40.0f);
            }
        }
        // Blood: arterial spray from the torn ends, then a spreading pool under the body.
        if (r.bleedT > 0.0f)
        {
            r.bleedT -= dt;
            float press = clampf(r.bleedT / 3.0f, 0.15f, 1.0f);
            for (int j = 0; j < NJ; j++)
            {
                if (!r.spurt[j]) continue;
                const Vec3 &p = r.S.p[j];
                float sp = 260.0f + 520.0f * press;
                for (int k = 0; k < 2; k++)
                    spawnPart(p.x, p.y, p.z, (frand() - 0.5f) * sp, sp * (0.3f + frand() * 0.8f), (frand() - 0.5f) * sp,
                              0.7f + frand() * 0.9f, 6.0f + frand() * 6.0f, frand() < 0.3f ? BLOOD_DARK : BLOOD, bloodOn);
            }
        }
        r.poolT -= dt;
        if (r.poolT > 0.0f && bloodOn)
        {
            const Vec3 &pv = r.S.p[J_PELVIS];
            if (pv.y < 60.0f && frand() < dt * 4.0f)
            {
                float grow = clampf(r.age / 6.0f, 0.0f, 1.0f);
                addDecal(pv.x + (frand() - 0.5f) * 50.0f, pv.z + (frand() - 0.5f) * 50.0f, 40.0f + 70.0f * grow, frand() < 0.5f ? BLOOD_DARK : BLOOD);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Ripper attacks and hits
// ---------------------------------------------------------------------------
static void bloodSpray(float x, float y, float z, float dx, float dz, int n, float speed, float size)
{
    if (!bloodOn) { burst(x, y, z, n / 3, {215, 210, 200}, speed * 0.6f, size, false); return; }
    for (int i = 0; i < n; i++)
        spawnPart(x, y, z, dx * speed * (0.4f + frand() * 0.8f) + (frand() - 0.5f) * speed * 0.5f, speed * (0.2f + frand() * 0.7f),
                  dz * speed * (0.4f + frand() * 0.8f) + (frand() - 0.5f) * speed * 0.5f, 0.7f + frand() * 0.9f,
                  size * (0.5f + frand()), frand() < 0.3f ? BLOOD_DARK : BLOOD, true);
}

// kind 1 = punch (Square), kind 2 = grab and rip (Circle)
static void startAttack(int idx, int kind)
{
    Monster &m = ents[idx];
    if (!m.isMonster || m.hideT > 0.0f || m.freeze > 0.0f || m.atkT > 0.0f) return;
    float fx = sinf(m.face), fz = cosf(m.face);
    if (kind == 1)
    {
        if (m.punchCd > 0.0f) return;
        m.punchCd = PUNCH_CD;
        m.atkT = PUNCH_T;
        m.vx += fx * 380.0f; m.vz += fz * 380.0f;
    }
    else
    {
        if (m.abilCd > 0.0f) return;
        m.abilCd = RIP_CD;
        m.atkT = RIP_T;
        m.vx += fx * 650.0f; m.vz += fz * 650.0f;
    }
    m.atkKind = kind;
    m.atkDone = false;
}

static void onHit(int gi, int mi, bool rip)
{
    Monster &g = ents[gi], &m = ents[mi];
    float dx = g.x - m.x, dz = g.z - m.z, d = sqrtf(dx * dx + dz * dz) + 0.001f;
    dx /= d; dz /= d;
    bool nearP = distToPlayer(g.x, g.z) < 900.0f;
    if (!rip)
    {
        bool was = g.wounded;
        g.wounded = true;
        g.bleed = 14.0f;
        g.hurtCd = 0.6f;
        g.vx = dx * (was ? 900.0f : 760.0f);
        g.vz = dz * (was ? 900.0f : 760.0f);
        g.vy = 320.0f;
        g.onGround = false;
        if (was) g.freeze = fmaxf(g.freeze, 0.8f);
        bloodSpray(g.x, g.y + 110, g.z, dx, dz, 46, 640.0f, 10.0f);
        burst(g.x, g.y + 100, g.z, 18, BLOOD, 420.0f, 9.0f, true);
        if (bloodOn)
        {
            addDecal(g.x, g.z, 50.0f, BLOOD_DARK);
            addDecal(g.x + dx * 90, g.z + dz * 90, 38.0f, BLOOD);
        }
        g.flash = 0.5f;
        m.gore = fminf(1.0f, m.gore + 0.35f);
        if (g.player) { shake(0.8f); screenBlood = 1.0f; }
        else if (m.player) screenBlood = fmaxf(screenBlood, 0.55f);
        return;
    }
    // Ripped apart: the body becomes a ragdoll, limbs can tear off.
    spawnRagdoll(g, m.x, m.z, 1.0f);
    bloodSpray(g.x, g.y + 120, g.z, dx, dz, 120, 900.0f, 13.0f);
    burst(g.x, g.y + 110, g.z, 90, BLOOD, 780.0f, 13.0f, true);
    if (bloodOn)
    {
        addDecal(g.x, g.z, 130.0f, BLOOD_DARK);
        for (int k = 0; k < 6; k++)
            addDecal(g.x + (frand() - 0.5f) * 320.0f + dx * 120.0f, g.z + (frand() - 0.5f) * 320.0f + dz * 120.0f, 30.0f + frand() * 60.0f,
                     frand() < 0.5f ? BLOOD : BLOOD_DARK);
    }
    g.survived = ROUND_SECONDS - timeLeft;
    g.isMonster = true;
    g.type = T_RIPPER;
    g.wounded = false;
    g.bleed = 0.0f;
    g.hideT = 1.7f;
    g.freeze = 2.4f;
    g.abilCd = 3.0f;
    g.punchCd = 1.0f;
    g.atkT = 0.0f;
    g.atkKind = 0;
    g.hurtCd = 1.0f;
    g.flash = 0.8f;
    g.vx = g.vz = 0.0f;
    m.kills++;
    m.gore = 1.0f;
    if (g.player || m.player) screenBlood = 1.0f;
    else if (nearP) screenBlood = fmaxf(screenBlood, 0.7f);
    if (distToPlayer(g.x, g.z) < 1400.0f) shake(1.0f);
}

static void resolveAttack(int mi)
{
    Monster &m = ents[mi];
    bool rip = (m.atkKind == 2);
    float reach = rip ? 185.0f : 215.0f, cone = rip ? 0.75f : 1.0f;
    int best = -1;
    float bd = 1e9f;
    for (int gi = 0; gi < NUM_ENT; gi++)
    {
        Monster &g = ents[gi];
        if (g.isMonster || g.hideT > 0.0f || (!rip && g.hurtCd > 0.0f)) continue;
        float dx = g.x - m.x, dz = g.z - m.z, d = sqrtf(dx * dx + dz * dz);
        if (d > reach || fabsf(g.y - m.y) > 130.0f) continue;
        if (d > 40.0f && fabsf(wrapAngle(atan2f(dx, dz) - m.face)) > cone) continue;
        if (d < bd) { bd = d; best = gi; }
    }
    if (best >= 0) onHit(best, mi, rip);
    else burst(m.x + sinf(m.face) * 120, m.y + 10, m.z + cosf(m.face) * 120, 6, {150, 140, 120}, 260.0f, 8.0f, false);
}

// ---------------------------------------------------------------------------
// AI
// ---------------------------------------------------------------------------
static int nearestOf(int idx, bool wantMonster)
{
    int best = -1;
    float bd = 1e9f;
    for (int i = 0; i < NUM_ENT; i++)
    {
        if (i == idx || ents[i].isMonster != wantMonster || ents[i].hideT > 0.0f) continue;
        float d = distXZ(ents[idx], ents[i]);
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

static void navStep(Monster &m, int kind, float tx, float tz, bool away)
{
    if (m.navKind != kind) { m.navKind = kind; m.navT = 0.0f; }
    m.navT -= lastDt;
    if (m.navT > 0.0f) return;
    m.navT = 0.12f + frand() * 0.08f;
    int from = cellOf(m.x, m.z), to = cellOf(tx, tz);
    m.navX = tx;
    m.navZ = tz;
    if (from == to && !away) return;
    static int dist[GRID_MAXW * GRID_MAXH];
    bfsFrom(to, dist);
    int x = from % mzW, y = from / mzW, best = from;
    for (int d = 0; d < 4; d++)
    {
        if (!cellOpen(x, y, d)) continue;
        int n = (y + DY4[d]) * mzW + (x + DX4[d]);
        if (away ? dist[n] > dist[best] : dist[n] < dist[best]) best = n;
    }
    if (best != from || away) { m.navX = cellCX(best); m.navZ = cellCZ(best); }
}

static void pathToward(Monster &m, float tx, float tz, float &dx, float &dz)
{
    dx = tx - m.x;
    dz = tz - m.z;
    if (mapId == MAP_JUNGLE) return;
    navStep(m, 1, tx, tz, false);
    dx = m.navX - m.x;
    dz = m.navZ - m.z;
}

static void pathAway(Monster &m, const Monster &threat, float &dx, float &dz)
{
    if (mapId == MAP_JUNGLE)
    {
        dx = m.x - threat.x;
        dz = m.z - threat.z;
        float len = sqrtf(dx * dx + dz * dz) + 0.001f;
        dx /= len;
        dz /= len;
        float cx = ARENA_W * 0.5f - m.x, cz = ARENA_D * 0.5f - m.z, cl = sqrtf(cx * cx + cz * cz) + 0.001f;
        if (m.x < 380 || m.x > ARENA_W - 380 || m.z < 380 || m.z > ARENA_D - 380)
        {
            dx += 1.3f * cx / cl;
            dz += 1.3f * cz / cl;
        }
        return;
    }
    navStep(m, 2, threat.x, threat.z, true);
    dx = m.navX - m.x;
    dz = m.navZ - m.z;
}

static void steerAI(int idx, float dt, float &dx, float &dz, float &speedMul, bool &jump)
{
    Monster &m = ents[idx];
    dx = dz = 0.0f;
    speedMul = 1.0f;
    jump = false;

    if (m.isMonster)
    {
        int t = nearestOf(idx, false);
        if (t < 0) return;
        Monster &g = ents[t];
        float d = distXZ(m, g);
        pathToward(m, g.x, g.z, dx, dz);

        float aim = atan2f(g.x - m.x, g.z - m.z);
        bool facing = fabsf(wrapAngle(aim - m.face)) < 0.5f;
        if (m.atkT <= 0.0f && m.freeze <= 0.0f && d < 230.0f && facing)
        {
            if (m.abilCd <= 0.0f && d < 190.0f && frand() < dt * 5.0f) startAttack(idx, 2);
            else if (m.punchCd <= 0.0f && frand() < dt * 4.0f) startAttack(idx, 1);
        }
        if (g.y > m.y + 60.0f && d < 300.0f) jump = true;
        return;
    }

    int t = nearestOf(idx, true);
    if (t >= 0 && distXZ(m, ents[t]) < 1200.0f && ents[t].freeze < 1.0f)
    {
        pathAway(m, ents[t], dx, dz);
        speedMul = distXZ(m, ents[t]) < 650.0f ? 1.2f : 1.0f;
        return;
    }
    m.wanderT -= dt;
    float ddx = m.wanderX - m.x, ddz = m.wanderZ - m.z;
    if (m.wanderT <= 0.0f || ddx * ddx + ddz * ddz < 140.0f * 140.0f)
    {
        if (gridMode)
        {
            for (int tries = 0; tries < 60; tries++)
            {
                int cx = irand(mzW), cy = irand(mzH);
                if (!gridOpenA[cy][cx]) continue;
                m.wanderX = (cx + 0.5f) * cellSz;
                m.wanderZ = (cy + 0.5f) * cellSz;
                float ddx2 = m.wanderX - m.x, ddz2 = m.wanderZ - m.z;
                if (ddx2 * ddx2 + ddz2 * ddz2 > 700.0f * 700.0f) break;
            }
        }
        else if (mapId == MAP_BACKROOMS)
        {
            int c = cellOf(m.x, m.z), x = c % mzW, y = c / mzW;
            int opts[4], n = 0;
            for (int d = 0; d < 4; d++) if (cellOpen(x, y, d)) opts[n++] = d;
            int d = n ? opts[irand(n)] : 0;
            int nc = (y + DY4[d]) * mzW + (x + DX4[d]);
            m.wanderX = cellCX(nc);
            m.wanderZ = cellCZ(nc);
        }
        else
        {
            m.wanderX = 250 + frand() * (ARENA_W - 500);
            m.wanderZ = 250 + frand() * (ARENA_D - 500);
        }
        m.wanderT = (gridMode ? 7.0f : 2.0f) + frand() * 2.0f;
    }
    if (gridMode) pathToward(m, m.wanderX, m.wanderZ, dx, dz);
    else { dx = m.wanderX - m.x; dz = m.wanderZ - m.z; }
    speedMul = 0.6f;
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------
struct Input
{
    float moveX, moveY, lookX, lookY;
    bool sprint, cross, crossHeld, square, triangle, options, left, right, up, down, view, circle;
};

static int padHandle = -1;
static uint32_t prevButtons = 0;
static bool pL = false, pR = false, pU = false, pD = false;

static bool initPad()
{
    if (scePadInit() != 0) return false;
    OrbisUserServiceInitializeParams param;
    param.priority = ORBIS_KERNEL_PRIO_FIFO_LOWEST;
    sceUserServiceInitialize(&param);
    int32_t userId = 0;
    sceUserServiceGetInitialUser(&userId);
    padHandle = scePadOpen(userId, 0, 0, NULL);
    return padHandle >= 0;
}

static float stickAxis(uint8_t v)
{
    float f = ((int)v - 128) / 128.0f;
    return fabsf(f) < 0.18f ? 0.0f : f;
}

static Input readInput()
{
    Input in;
    memset(&in, 0, sizeof(in));
    OrbisPadData d;
    memset(&d, 0, sizeof(d));
    if (padHandle < 0 || scePadReadState(padHandle, &d) != 0) return in;

    in.moveX = stickAxis(d.leftStick.x);
    in.moveY = stickAxis(d.leftStick.y);
    in.lookX = stickAxis(d.rightStick.x);
    in.lookY = stickAxis(d.rightStick.y);
    if (d.buttons & ORBIS_PAD_BUTTON_LEFT)  in.moveX = -1.0f;
    if (d.buttons & ORBIS_PAD_BUTTON_RIGHT) in.moveX = 1.0f;
    if (d.buttons & ORBIS_PAD_BUTTON_UP)    in.moveY = -1.0f;
    if (d.buttons & ORBIS_PAD_BUTTON_DOWN)  in.moveY = 1.0f;
    in.sprint = (d.buttons & (ORBIS_PAD_BUTTON_R1 | ORBIS_PAD_BUTTON_R2)) != 0;
    in.crossHeld = (d.buttons & ORBIS_PAD_BUTTON_CROSS) != 0;

    uint32_t pressed = d.buttons & ~prevButtons;
    in.cross = (pressed & ORBIS_PAD_BUTTON_CROSS) != 0;
    in.square = (pressed & ORBIS_PAD_BUTTON_SQUARE) != 0;
    in.triangle = (pressed & ORBIS_PAD_BUTTON_TRIANGLE) != 0;
    in.options = (pressed & ORBIS_PAD_BUTTON_OPTIONS) != 0;
    in.view = (pressed & ORBIS_PAD_BUTTON_L1) != 0;
    in.circle = (pressed & ORBIS_PAD_BUTTON_CIRCLE) != 0;

    bool l = in.moveX < -0.5f, r = in.moveX > 0.5f, u = in.moveY < -0.5f, dn = in.moveY > 0.5f;
    in.left = l && !pL; in.right = r && !pR; in.up = u && !pU; in.down = dn && !pD;
    pL = l; pR = r; pU = u; pD = dn;
    prevButtons = d.buttons;
    return in;
}

// ---------------------------------------------------------------------------
// Round flow and per-frame update
// ---------------------------------------------------------------------------
static void endRound(bool monstersWin)
{
    monstersWon = monstersWin;
    for (int i = 0; i < NUM_ENT; i++)
    {
        Monster &m = ents[i];
        if (!m.isMonster) m.survived = ROUND_SECONDS - timeLeft;
        int pts;
        if (m.isMonster) pts = 30 * m.kills + (monstersWin ? 20 : 0);
        else pts = (int)m.survived + ((!monstersWin) ? 40 : 0);
        roundScore[i] = pts;
        totalScore[i] += pts;
    }
    state = STATE_RESULT;
}

static void toggleView()
{
    firstPerson = !firstPerson;
    camPitch = firstPerson ? 0.0f : (hasCeiling() ? 0.26f : 0.38f);
    camInit = false;
}

static void updatePlay(const Input &in, float dt)
{
    lastDt = dt;
    if (in.view) toggleView();
    if (firstPerson)
    {
        // Console-FPS style look: response curve for fine aim at small deflection, smoothed turning.
        auto curve = [](float v) { return v * fabsf(v) * 0.55f + v * 0.45f; };
        lookVX = approach(lookVX, curve(in.lookX) * 3.1f * lookSens, 16.0f, dt);
        lookVY = approach(lookVY, curve(in.lookY) * 2.0f * lookSens * (invertY ? -1.0f : 1.0f), 16.0f, dt);
        camYaw += lookVX * dt;
        camPitch = clampf(camPitch + lookVY * dt, -1.35f, 1.35f);
    }
    else
    {
        camYaw += in.lookX * 2.4f * lookSens * dt;
        camPitch = clampf(camPitch + in.lookY * 1.2f * lookSens * (invertY ? -1.0f : 1.0f) * dt, 0.10f, 0.95f);
    }
    camShake *= expf(-5.0f * dt);

    // Everyone stands ready during the countdown.
    if (countdown > 0.0f)
    {
        countdown -= dt;
        if (countdown <= 0.0f) goT = 0.9f;
        for (int i = 0; i < NUM_ENT; i++)
        {
            Monster &m = ents[i];
            m.amp = approach(m.amp, 0.0f, 8.0f, dt);
            m.bob += dt * 2.0f;
            physics(m, dt, false, false);
        }
        updateBodies(dt);
        return;
    }
    if (goT > 0.0f) goT -= dt;

    gameTime += dt;
    timeLeft -= dt;
    float sy = sinf(camYaw), cy = cosf(camYaw);

    if (ents[0].isMonster)
    {
        if (in.square) startAttack(0, 1);
        if (in.circle) startAttack(0, 2);
    }
    screenBlood = fmaxf(0.0f, screenBlood - dt * 0.2f);

    for (int i = 0; i < NUM_ENT; i++)
    {
        Monster &m = ents[i];
        if (m.freeze > 0.0f) m.freeze -= dt;
        if (m.hurtCd > 0.0f) m.hurtCd -= dt;
        if (m.goo > 0.0f) m.goo -= dt;
        if (m.abilCd > 0.0f) m.abilCd -= dt;
        if (m.punchCd > 0.0f) m.punchCd -= dt;
        if (m.gore > 0.0f) m.gore = fmaxf(0.0f, m.gore - dt * 0.03f);
        if (m.atkT > 0.0f)
        {
            m.atkT -= dt;
            float dur = (m.atkKind == 2) ? RIP_T : PUNCH_T;
            if (!m.atkDone && 1.0f - m.atkT / dur >= 0.5f) { m.atkDone = true; resolveAttack(i); }
            if (m.atkT <= 0.0f) m.atkKind = 0;
        }
        if (m.flash > 0.0f) m.flash -= dt;
        if (m.landT > 0.0f) m.landT -= dt;
        if (m.hideT > 0.0f)
        {
            m.hideT -= dt;
            if (m.hideT <= 0.0f)
                burst(m.x, m.y + 70, m.z, 40, {160, 120, 190}, 520.0f, 12.0f, false); // emerges as a monster
        }
        if (m.wounded)
        {
            m.bleed -= dt;
            if (m.bleed <= 0.0f) m.wounded = false;
            m.bleedAcc += dt;
            if (m.bleedAcc > 0.06f)
            {
                m.bleedAcc = 0.0f;
                for (int k = 0; k < 2; k++)
                    spawnPart(m.x, m.y + 70, m.z, (frand() - 0.5f) * 110, 80, (frand() - 0.5f) * 110, 0.9f, 7.0f,
                              bloodOn ? BLOOD : Color{215, 210, 200}, bloodOn);
                if (bloodOn && m.onGround && frand() < 0.5f) addDecal(m.x - m.vx * 0.03f, m.z - m.vz * 0.03f, 14.0f + frand() * 12.0f, BLOOD_DARK);
            }
        }

        float dx = 0.0f, dz = 0.0f, mul = 1.0f;
        bool jump = false, jumpHeld = true;

        if (m.player)
        {
            float fwd = -in.moveY, side = in.moveX;
            dx = sy * fwd + cy * side;
            dz = cy * fwd - sy * side;
            jump = in.cross;
            jumpHeld = in.crossHeld;
            if (!m.isMonster)
            {
                if (in.sprint && stamina > 0.0f && (fwd != 0.0f || side != 0.0f))
                {
                    mul = 1.3f;
                    stamina -= 0.4f * dt;
                }
                else stamina += 0.2f * dt;
                stamina = clampf(stamina, 0.0f, 1.0f);
            }
        }
        else
        {
            steerAI(i, dt, dx, dz, mul, jump);
        }

        float baseSpeed = m.isMonster ? 650.0f : 570.0f;
        if (!m.player) baseSpeed *= botSpeedMul;
        float speed = baseSpeed * mul;
        if (m.wounded) speed *= 0.82f;
        if (m.goo > 0.0f) speed *= 0.45f;
        if (m.atkT > 0.0f) speed *= 0.5f;
        bool wading = m.onGround && inPond(m.x, m.z);
        if (wading) speed *= 0.62f;
        if (m.freeze > 0.0f) dx = dz = 0.0f;

        float len = sqrtf(dx * dx + dz * dz);
        if (len > 1.0f || (!m.player && len > 0.001f)) { dx /= len; dz /= len; len = 1.0f; }

        // Momentum: velocity eases toward the wanted velocity (less control in the air).
        float rate = m.onGround ? (len > 0.05f ? 10.0f : 7.0f) : 2.2f;
        if (m.freeze > 0.0f) rate = m.onGround ? 4.5f : 1.0f;
        if (wading) rate *= 0.7f;
        m.vx = approach(m.vx, dx * speed, rate, dt);
        m.vz = approach(m.vz, dz * speed, rate, dt);
        if (m.dashT > 0.0f)
        {
            m.dashT -= dt;
            m.vx = m.dashX * 2300.0f;
            m.vz = m.dashZ * 2300.0f;
        }
        float px = m.x, pz = m.z;
        m.x += m.vx * dt;
        m.z += m.vz * dt;

        float spd = sqrtf(m.vx * m.vx + m.vz * m.vz);
        if (len > 0.05f && m.freeze <= 0.0f)
        {
            float target = atan2f(dx, dz);
            m.face += wrapAngle(target - m.face) * clampf(dt * 14.0f, 0.0f, 1.0f);
        }
        if (m.player && firstPerson) m.face = camYaw; // your body points where you look
        if (!m.player && len > 0.05f && m.freeze <= 0.0f)
        {
            float moved = sqrtf((m.x - px) * (m.x - px) + (m.z - pz) * (m.z - pz));
            if (moved < speed * dt * 0.25f) m.stuckT += dt; else m.stuckT = 0.0f;
            if (m.stuckT > 0.4f) { jump = true; m.stuckT = 0.0f; }
        }

        // Animation drivers.
        float sf = clampf(spd / (baseSpeed * 1.3f), 0.0f, 1.0f);
        m.amp = approach(m.amp, sf > 0.08f ? clampf(sf * 1.4f, 0.3f, 1.0f) : 0.0f, 10.0f, dt);
        m.bob += dt * (m.onGround ? 4.0f + 8.0f * sf : 3.0f);
        m.lean = approach(m.lean, m.onGround ? 0.34f * sf * sf + 0.06f * sf : 0.12f, 8.0f, dt);
        float sb = sinf(m.bob);
        if (m.onGround && spd > 260.0f && sb * m.prevSin < 0.0f)
        {
            if (wading)
                burst(m.x, m.y + 6, m.z, 6, {190, 225, 255}, 260.0f, 5.0f, false);
            else
                burst(m.x, m.y + 4, m.z, 3, hasCeiling() ? Color{170, 150, 100} : Color{150, 130, 90}, 150.0f, 5.0f, false);
        }
        m.prevSin = sb;

        physics(m, dt, jump, jumpHeld);
    }

    // Gentle crowd separation between teammates.
    for (int i = 0; i < NUM_ENT; i++)
        for (int j = i + 1; j < NUM_ENT; j++)
        {
            Monster &a = ents[i], &b = ents[j];
            if (a.isMonster != b.isMonster || a.hideT > 0.0f || b.hideT > 0.0f) continue;
            float dx = a.x - b.x, dz = a.z - b.z, d = sqrtf(dx * dx + dz * dz);
            if (d < 80.0f && d > 0.01f)
            {
                float k = (80.0f - d) * 0.5f / d;
                a.x += dx * k; a.z += dz * k;
                b.x -= dx * k; b.z -= dz * k;
            }
        }

    updateBodies(dt);
    updateGibs(dt);
    updateRagdolls(dt);

    // Goo projectiles.
    for (int i = 0; i < MAX_PROJ; i++)
    {
        Proj &p = projs[i];
        if (!p.active) continue;
        p.x += p.vx * dt;
        p.z += p.vz * dt;
        p.life -= dt;
        bool hit = p.life <= 0.0f;
        for (int s = 0; s < numSolids && !hit; s++)
            if (p.y < solids[s].top && fabsf(p.x - solids[s].cx) < solids[s].hx && fabsf(p.z - solids[s].cz) < solids[s].hz)
                hit = true;
        for (int b = 0; b < numBodies && !hit; b++)
            if (fabsf(p.x - bodies[b].x) < bodies[b].hx && fabsf(p.z - bodies[b].z) < bodies[b].hz && p.y < bodies[b].y + bodies[b].hy)
            {
                hit = true;
                bodies[b].vx += p.vx * 0.12f;
                bodies[b].vz += p.vz * 0.12f;
            }
        for (int g = 0; g < NUM_ENT && !hit; g++)
        {
            if (ents[g].isMonster) continue;
            float dx = ents[g].x - p.x, dz = ents[g].z - p.z;
            if (dx * dx + dz * dz < 90.0f * 90.0f && fabsf(ents[g].y + 90 - p.y) < 140.0f)
            {
                ents[g].goo = 3.5f;
                hit = true;
            }
        }
        if (hit)
        {
            p.active = false;
            burst(p.x, p.y, p.z, 14, {110, 230, 110}, 360.0f, 12.0f, false);
            addDecal(p.x, p.z, 55.0f, {70, 170, 80});
        }
    }

    // Particles (they bounce a little).
    for (int i = 0; i < MAX_PARTS; i++)
    {
        Particle &p = parts[i];
        if (p.life <= 0.0f) continue;
        p.life -= dt;
        p.vy -= 1600.0f * dt;
        p.x += p.vx * dt;
        p.y += p.vy * dt;
        p.z += p.vz * dt;
        if (p.y <= p.size)
        {
            p.y = p.size;
            if (p.vy < -240.0f) p.vy = -p.vy * 0.3f; else p.vy = 0.0f;
            p.vx *= 0.4f;
            p.vz *= 0.4f;
            if (!p.landed)
            {
                p.landed = true;
                if (p.blood && frand() < 0.3f) addDecal(p.x, p.z, p.size * 1.4f, BLOOD_DARK);
            }
        }
    }

    if (countGorillas() == 0) { endRound(true); return; }
    if (timeLeft <= 0.0f) { timeLeft = 0.0f; endRound(false); }
}

// ---------------------------------------------------------------------------
// Characters
// ---------------------------------------------------------------------------
static void drawCharacter(const Monster &m, float yawExtra, float t)
{
    if (m.hideT > 0.0f) return; // ripped apart: only the ragdoll remains
    Monster mm = m;
    mm.face += yawExtra;
    Skel S;
    computeSkel(mm, t, S);
    float dx = m.x - cam.pos.x, dz = m.z - cam.pos.z;
    bool detail = dx * dx + dz * dz < 1500.0f * 1500.0f;
    float mouth = (m.type == T_RIPPER) ? (m.atkT > 0.0f ? 1.0f : 0.15f + 0.1f * sinf(t * 3.0f)) : 0.0f;
    drawSkel(S, m.type, m.freeze > 0.0f, m.gore, mouth, m.wounded, detail);
}

// ---------------------------------------------------------------------------
// Scene drawing
// ---------------------------------------------------------------------------
static float hash2(int x, int z)
{
    unsigned int h = (unsigned int)(x * 73856093u) ^ (unsigned int)(z * 19349663u);
    h = (h ^ (h >> 13)) * 1274126177u;
    return (float)((h ^ (h >> 16)) & 0xFFFF) / 65535.0f;
}
static float vnoise(float x, float z, float scale)
{
    x /= scale; z /= scale;
    int xi = (int)floorf(x), zi = (int)floorf(z);
    float fx = x - xi, fz = z - zi;
    fx = fx * fx * (3 - 2 * fx); fz = fz * fz * (3 - 2 * fz);
    float a = hash2(xi, zi), b = hash2(xi + 1, zi), c = hash2(xi, zi + 1), d = hash2(xi + 1, zi + 1);
    return (a + (b - a) * fx) * (1 - fz) + (c + (d - c) * fx) * fz;
}

// ---------------------------------------------------------------------------
// Procedural ground textures (generated once) and a row-by-row textured floor renderer
// ---------------------------------------------------------------------------
#define TEX_N 256
static uint8_t texForest[TEX_N * TEX_N * 3], texConcrete[TEX_N * TEX_N * 3], texGravel[TEX_N * TEX_N * 3], texCarpet[TEX_N * TEX_N * 3];
static uint8_t texDetail[128 * 128], texMacro[64 * 64];
static bool texReady = false;

static inline unsigned int hash2i(int x, int y, int seed)
{
    unsigned int h = (unsigned int)x * 374761393u + (unsigned int)y * 668265263u + (unsigned int)seed * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}
static float lattice(int x, int y, int per, int seed)
{
    x = ((x % per) + per) % per;
    y = ((y % per) + per) % per;
    return (hash2i(x, y, seed) & 0xffff) / 65535.0f;
}
static float tnoise(float x, float y, int per, int seed)
{
    int xi = (int)floorf(x), yi = (int)floorf(y);
    float fx = x - xi, fy = y - yi;
    fx = fx * fx * (3.0f - 2.0f * fx);
    fy = fy * fy * (3.0f - 2.0f * fy);
    float a = lattice(xi, yi, per, seed), b = lattice(xi + 1, yi, per, seed), c = lattice(xi, yi + 1, per, seed), d = lattice(xi + 1, yi + 1, per, seed);
    return (a + (b - a) * fx) * (1 - fy) + (c + (d - c) * fx) * fy;
}
static float tfbm(float u, float v, int basePer, int oct, int seed) // u, v in 0..1, tileable
{
    float sum = 0, amp = 0.5f, norm = 0;
    for (int o = 0; o < oct; o++)
    {
        int per = basePer << o;
        sum += amp * tnoise(u * per, v * per, per, seed + o * 7);
        norm += amp;
        amp *= 0.5f;
    }
    return sum / norm;
}
static inline float sstep(float t) { t = clampf(t, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }
static void putTex(uint8_t *tex, int x, int y, float r, float g, float b)
{
    // same muted grade as setMeshColor so ground matches the rest of the world
    float lum = r * 0.3f + g * 0.55f + b * 0.15f;
    r = (lum + (r - lum) * 0.68f) * 0.94f;
    g = (lum + (g - lum) * 0.68f) * 0.94f;
    b = (lum + (b - lum) * 0.68f) * 0.94f;
    uint8_t *p = tex + (y * TEX_N + x) * 3;
    p[0] = (uint8_t)clampf(r, 0.0f, 255.0f);
    p[1] = (uint8_t)clampf(g, 0.0f, 255.0f);
    p[2] = (uint8_t)clampf(b, 0.0f, 255.0f);
}
static void genTextures()
{
    if (texReady) return;
    texReady = true;
    for (int y = 0; y < TEX_N; y++)
        for (int x = 0; x < TEX_N; x++)
        {
            float u = (float)x / TEX_N, v = (float)y / TEX_N;
            // --- forest floor: dark earth, moss, leaf litter, pebbles, grass blades
            {
                float m = tfbm(u, v, 4, 4, 11);
                float mm = sstep((m - 0.42f) / 0.2f);
                float r = 58 + (44 - 58) * mm, g = 48 + (58 - 48) * mm, b = 36 + (32 - 36) * mm;
                float br = 0.72f + 0.55f * tfbm(u, v, 16, 3, 23);
                r *= br; g *= br; b *= br;
                unsigned int lh = hash2i(x / 2, y / 2, 5);
                if ((lh % 100) < 17)
                {
                    static const float LC[5][3] = {{98, 64, 30}, {78, 54, 28}, {64, 62, 26}, {112, 84, 38}, {52, 40, 26}};
                    int k = (lh >> 8) % 5;
                    float lv = 0.62f + ((lh >> 16) % 40) / 100.0f;
                    r = r * 0.45f + LC[k][0] * lv * 0.55f; g = g * 0.45f + LC[k][1] * lv * 0.55f; b = b * 0.45f + LC[k][2] * lv * 0.55f;
                }
                { unsigned int ph = hash2i(x / 4, y / 4, 9); float cxp = (x % 4) - 1.5f, cyp = (y % 4) - 1.5f; if ((ph % 100) < 2 && cxp * cxp + cyp * cyp < 2.6f) { r = 82; g = 78; b = 70; } }
                float bl = tnoise(x * 0.9f, y * 0.33f, 512, 3);
                if (mm > 0.45f && bl > 0.7f) { r = r * 0.5f + 34; g = g * 0.5f + 42; b = b * 0.5f + 20; }
                putTex(texForest, x, y, r, g, b);
            }
            // --- concrete: grain, cracks, stains, slab joints
            {
                float n = tfbm(u, v, 8, 5, 31);
                float k = 0.78f + 0.4f * n + (((int)(hash2i(x, y, 2) % 100) - 50) / 800.0f);
                float r = 98 * k, g = 102 * k, b = 104 * k;
                float cr = tfbm(u, v, 6, 3, 41);
                if (fabsf(cr - 0.5f) < 0.011f) { r *= 0.42f; g *= 0.42f; b *= 0.42f; }
                float st = tfbm(u, v, 3, 3, 51);
                if (st > 0.56f) { float t = clampf((st - 0.56f) * 3.2f, 0.0f, 0.7f); r += (62 - r) * t; g += (56 - g) * t; b += (48 - b) * t; }
                if ((x & 127) < 2 || (y & 127) < 2) { r *= 0.55f; g *= 0.55f; b *= 0.55f; }
                putTex(texConcrete, x, y, r, g, b);
            }
            // --- gravel and rail ballast
            {
                unsigned int h = hash2i(x, y, 77), h2 = hash2i(x / 2, y / 2, 78);
                float k = 0.55f + ((h % 100) / 100.0f) * 0.55f;
                float tone = (h2 % 100) / 100.0f;
                float r = (92 + tone * 30) * k, g = (82 + tone * 22) * k, b = (66 + tone * 14) * k;
                float dk = tfbm(u, v, 5, 3, 83);
                float t = 0.75f + 0.5f * dk;
                putTex(texGravel, x, y, r * t, g * t, b * t);
            }
            // --- damp office carpet
            {
                unsigned int h = hash2i(x, y, 91);
                float k = 0.9f + ((h % 100) / 100.0f) * 0.2f;
                if (((x / 16) + (y / 16)) & 1) k *= 0.965f;
                float st = tfbm(u, v, 4, 4, 97);
                if (st > 0.55f) k *= 1.0f - clampf((st - 0.55f) * 1.7f, 0.0f, 0.3f);
                putTex(texCarpet, x, y, 150 * k, 128 * k, 66 * k);
            }
        }
    for (int y = 0; y < 128; y++)
        for (int x = 0; x < 128; x++)
        {
            float n = 0.5f * tnoise(x * 0.25f, y * 0.25f, 32, 3) + 0.5f * (hash2i(x, y, 4) % 100) / 100.0f;
            texDetail[y * 128 + x] = (uint8_t)(n * 255.0f);
        }
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) texMacro[y * 64 + x] = (uint8_t)(tfbm(x / 64.0f, y / 64.0f, 3, 4, 61) * 255.0f);
}

static inline void texFetch(const uint8_t *tex, float u, float v, bool bilinear, float &r, float &g, float &b)
{
    int x0 = (int)floorf(u), y0 = (int)floorf(v);
    if (!bilinear)
    {
        const uint8_t *p = tex + (((y0 & (TEX_N - 1)) * TEX_N) + (x0 & (TEX_N - 1))) * 3;
        r = p[0]; g = p[1]; b = p[2];
        return;
    }
    float fx = u - x0, fy = v - y0;
    int x1 = (x0 + 1) & (TEX_N - 1), y1 = (y0 + 1) & (TEX_N - 1);
    x0 &= (TEX_N - 1); y0 &= (TEX_N - 1);
    const uint8_t *p00 = tex + (y0 * TEX_N + x0) * 3, *p10 = tex + (y0 * TEX_N + x1) * 3, *p01 = tex + (y1 * TEX_N + x0) * 3, *p11 = tex + (y1 * TEX_N + x1) * 3;
    float w00 = (1 - fx) * (1 - fy), w10 = fx * (1 - fy), w01 = (1 - fx) * fy, w11 = fx * fy;
    r = p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11;
    g = p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11;
    b = p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11;
}

// Every row below the horizon sees the floor at one fixed distance, so the world position just steps along the row.
static void drawFloorTextured()
{
    genTextures();
    camCache();
    const float TEXEL = 6.0f, invTexel = 1.0f / TEXEL;
    float f = cam.focal;
    const uint8_t *mainTex = mapId == MAP_FACTORY ? texConcrete : (hasCeiling() ? texCarpet : texForest);
    for (int py = 0; py < RH; py++)
    {
        float dy = -(py + 0.5f - RH * 0.5f) / f;
        float ry = dy * cCP - cSP;
        if (ry > -0.0025f) continue;
        float t = cam.pos.y / -ry;
        if (t > FOG_FAR * 1.04f || t < 1.0f) continue;
        SV lit = shadeVertex({0.0f, 0.0f, t}, 0.0f, 1.0f, 0.0f, 200.0f, 0.0f);
        float czp = dy * cSP + cCP;
        float dx0 = (0.5f - RW * 0.5f) / f;
        float X = cam.pos.x + t * (dx0 * cCY + czp * cSY), Z = cam.pos.z + t * (-dx0 * cSY + czp * cCY);
        float sx = t * cCY / f, sz = -t * cSY / f;
        float invz = 1.0f / t;
        bool bil = t < 1200.0f;
        float detFade = clampf((900.0f - t) / 400.0f, 0.0f, 1.0f);
        float fr = FOG_COLOR.r * lit.B, fg = FOG_COLOR.g * lit.B, fb = FOG_COLOR.b * lit.B;
        uint32_t *row = colorBuf + py * RW;
        float *drow = depthBuf + py * RW;
        for (int px = 0; px < RW; px++, X += sx, Z += sz)
        {
            if (X < 0.0f || Z < 0.0f || X > ARENA_W || Z > ARENA_D) continue;
            const uint8_t *tx = mainTex;
            if (mapId == MAP_FACTORY && gridAt((int)(X / cellSz), (int)(Z / cellSz)) == 'g') tx = texGravel;
            float r, g, b;
            texFetch(tx, X * invTexel, Z * invTexel, bil, r, g, b);
            float mac = 0.80f + 0.40f * (texMacro[(((int)(Z * (1.0f / 1500.0f * 64.0f))) & 63) * 64 + (((int)(X * (1.0f / 1500.0f * 64.0f))) & 63)] * (1.0f / 255.0f));
            float k = mac;
            if (detFade > 0.0f)
            {
                int dxi = (int)(X * 0.6f) & 127, dzi = (int)(Z * 0.6f) & 127;
                k *= 1.0f + detFade * ((texDetail[dzi * 128 + dxi] - 128) * (1.0f / 520.0f));
            }
            k *= lit.A;
            float rr = r * k + fr, gg = g * k + fg, bb = b * k + fb;
            if (rr > 255.0f) rr = 255.0f;
            if (gg > 255.0f) gg = 255.0f;
            if (bb > 255.0f) bb = 255.0f;
            row[px] = 0x80000000u | ((uint32_t)rr << 16) | ((uint32_t)gg << 8) | (uint32_t)bb;
            drow[px] = invz;
        }
    }
}

static void drawFloor()
{
    const float TILE = 250.0f;
    bool maze = hasCeiling();
    int nx = (int)(ARENA_W / TILE), nz = (int)(ARENA_D / TILE);
    drawFloorTextured();
    if (maze)
    {
        for (int tz = 0; tz < nz; tz++)
            for (int tx = 0; tx < nx; tx++)
            {
                float cx = (tx + 0.5f) * TILE, cz = (tz + 0.5f) * TILE;
                int cell = cellOf(cx, cz);
                bool out = lightsOut[cell];
                flatRect(cx, cz, TILE * 0.5f, TILE * 0.5f, CEIL_H, mulC(((tx + tz) & 1) ? Color{206, 200, 170} : Color{198, 192, 162}, out ? 0.55f : 1.0f), 0.8f);
                if ((tx & 1) == 0 && (tz & 1) == 0)
                {
                    unsigned int h = (unsigned int)(tx * 131u + tz * 977u);
                    bool dim = out || ((int)(gameTime * 7.0f + h) % 23 == 0);
                    flatRect(cx, cz, 70, 120, CEIL_H - 2.0f, dim ? Color{95, 95, 80} : Color{255, 255, 232}, 1.0f);
                }
            }
    }
}

// shape: 0 box, 1 ellipsoid, 2 round column, 3 cone, 4 log along x, 5 log along z
static void drawProp(const Prop &p)
{
    float lim = (p.limit > 0.0f && p.limit < 10000.0f) ? p.limit * lodScale : p.limit;
    if (p.shape == 0) { drawBoxR(p.cx, p.cy, p.cz, p.hx, p.hy, p.hz, p.yaw, 0.0f, p.c, p.emis, lim); return; }
    Vec3 cc = toCamera({p.cx, p.cy, p.cz});
    bool big = fmaxf(p.hx, p.hy) > 70.0f;
    int seg = cc.z < 1500.0f ? (big ? 12 : 9) : (cc.z < 3000.0f ? (big ? 9 : 6) : 6);
    int rings = cc.z < 1500.0f ? (big ? 7 : 5) : 4;
    switch (p.shape)
    {
    case 1: drawEllipsoid(p.cx, p.cy, p.cz, p.hx, p.hy, p.hz, 0.0f, 0.0f, p.c, p.emis, seg, rings, lim); break;
    case 2: drawCylinder({p.cx, p.cy - p.hy, p.cz}, {p.cx, p.cy + p.hy, p.cz}, p.hx, p.hx * 0.8f, p.c, seg, p.emis, lim, true); break;
    case 3: drawCylinder({p.cx, p.cy - p.hy, p.cz}, {p.cx, p.cy + p.hy, p.cz}, p.hx, p.hx * 0.08f, p.c, seg, p.emis, lim, true); break;
    case 4: drawCylinder({p.cx - p.hx, p.cy, p.cz}, {p.cx + p.hx, p.cy, p.cz}, p.hy, p.hy, p.c, seg, p.emis, lim, true); break;
    default: drawCylinder({p.cx, p.cy, p.cz - p.hz}, {p.cx, p.cy, p.cz + p.hz}, p.hy, p.hy, p.c, seg, p.emis, lim, true); break;
    }
}

static void drawWorldCommon(bool withChars, float menuT)
{
    drawFloor();
    for (int i = 0; i < numPonds; i++)
    {
        flatDisc(ponds[i].x, ponds[i].z, ponds[i].r, 3.0f, {26, 44, 46}, 0.96f);
        float rr = ponds[i].r * (0.45f + 0.18f * sinf(menuT * 1.6f + i));
        flatDisc(ponds[i].x, ponds[i].z, rr, 3.6f, {44, 68, 68}, 0.5f);
    }
    for (int i = 0; i < numProps; i++)
    {
        const Prop &p = props[i];
        drawProp(p);
    }
    for (int i = 0; i < MAX_DECALS; i++)
        if (decals[i].active)
            flatDisc(decals[i].x, decals[i].z, decals[i].half * 0.95f, 0.6f, decals[i].c, 0.85f, 9);
    if (!withChars) return;

    for (int i = 0; i < numBodies; i++)
    {
        const Body &b = bodies[i];
        flatDisc(b.x, b.z, fmaxf(b.hx, b.hz) * 1.25f, b.onGround ? 1.0f : 0.8f, {30, 34, 28}, 0.55f, 12);
        drawBoxR(b.x, b.y, b.z, b.hx, b.hy, b.hz, b.yaw, 0.0f, b.c, 0.0f);
        if (b.kind == 0) // crate: darker frame bands
        {
            drawBoxR(b.x, b.y + b.hy - 5, b.z, b.hx + 1, 5, b.hz + 1, b.yaw, 0.0f, mulC(b.c, 0.7f), 0.0f);
            drawBoxR(b.x, b.y - b.hy + 5, b.z, b.hx + 1, 5, b.hz + 1, b.yaw, 0.0f, mulC(b.c, 0.7f), 0.0f);
        }
        else if (b.kind == 1) // barrel: metal bands
        {
            drawBoxR(b.x, b.y + b.hy * 0.5f, b.z, b.hx + 1.5f, 5, b.hz + 1.5f, b.yaw, 0.0f, {60, 60, 66}, 0.0f);
            drawBoxR(b.x, b.y - b.hy * 0.5f, b.z, b.hx + 1.5f, 5, b.hz + 1.5f, b.yaw, 0.0f, {60, 60, 66}, 0.0f);
        }
        else // cardboard box: tape
        {
            drawBoxR(b.x, b.y + b.hy - 1, b.z, 8, 2, b.hz + 1, b.yaw, 0.0f, {200, 180, 120}, 0.0f);
        }
    }
    for (int i = 0; i < NUM_ENT; i++)
    {
        if (i == 0 && firstPerson && state == STATE_PLAY) continue;
        flatDisc(ents[i].x, ents[i].z, 66, ents[i].y > 1.0f ? 1.0f : 1.2f, {30, 34, 28}, 0.5f, 14);
    }
    for (int i = 0; i < NUM_ENT; i++)
    {
        if (i == 0 && firstPerson && state == STATE_PLAY) continue; // you are the camera
        drawCharacter(ents[i], 0.0f, menuT);
    }
    for (int i = 0; i < MAX_RAG; i++)
        if (rags[i].active)
        {
            float dx = rags[i].S.p[J_PELVIS].x - cam.pos.x, dz = rags[i].S.p[J_PELVIS].z - cam.pos.z;
            drawSkel(rags[i].S, rags[i].type, false, rags[i].gore, 0.6f, false, dx * dx + dz * dz < 1500.0f * 1500.0f);
        }
    for (int i = 0; i < MAX_GIBS; i++)
        if (gibs[i].active)
            drawBoxR(gibs[i].x, gibs[i].y, gibs[i].z, gibs[i].hx, gibs[i].hy, gibs[i].hz, gibs[i].yaw, gibs[i].pitch, gibs[i].c, 0.0f);
    for (int i = 0; i < MAX_PROJ; i++)
        if (projs[i].active)
            drawBoxR(projs[i].x, projs[i].y, projs[i].z, 24, 24, 24, gameTime * 4.0f, 0.0f, {96, 236, 110}, 0.5f);
    for (int i = 0; i < MAX_PARTS; i++)
        if (parts[i].life > 0.0f)
            drawEllipsoid(parts[i].x, parts[i].y, parts[i].z, parts[i].size * 0.8f, parts[i].size * 0.8f, parts[i].size * 0.8f, 0.0f, 0.0f,
                          parts[i].c, parts[i].blood ? 0.1f : 0.0f, 6, 3, 2400.0f);

    const Monster &p = ents[0];
    if (p.hideT <= 0.0f && !firstPerson)
    {
        float top = (p.type == T_RIPPER) ? 330.0f : 250.0f;
        (void)top;
    }
}

static float eyeHeight(const Monster &m)
{
    return (m.type == T_RIPPER) ? 232.0f : 182.0f;
}

static void placeCameraFP()
{
    const Monster &p = ents[0];
    float spd = sqrtf(p.vx * p.vx + p.vz * p.vz);
    float sf = clampf(spd / 700.0f, 0.0f, 1.0f);
    float amp = p.onGround ? p.amp : 0.0f;
    float bobY = fabsf(sinf(p.bob)) * 9.0f * amp;
    float sway = sinf(p.bob) * 6.0f * amp;
    float dip = sinf(clampf(p.landT / 0.28f, 0.0f, 1.0f) * 3.14159f) * 30.0f;
    float sy = sinf(camYaw), cy = cosf(camYaw);
    cam.pos = {p.x + sy * 14.0f + cy * sway, p.y + eyeHeight(p) + bobY - dip, p.z + cy * 14.0f - sy * sway};
    float maxY = hasCeiling() ? CEIL_H - 25.0f : 4000.0f;
    cam.pos.y = fminf(cam.pos.y, maxY);
    if (camShake > 0.01f)
    {
        float a = camShake * 14.0f;
        cam.pos.x += sinf(gameTime * 71.0f) * a;
        cam.pos.y += cosf(gameTime * 83.0f) * a;
        cam.pos.z += sinf(gameTime * 59.0f) * a;
    }
    focalMul = approach(focalMul, 1.0f - 0.14f * sf * sf, 4.0f, lastDt);
    cam.yaw = camYaw;
    cam.pitch = camPitch + p.lean * 0.12f + (camShake > 0.01f ? sinf(gameTime * 67.0f) * camShake * 0.02f : 0.0f);
    cam.focal = 960.0f * focalMul / RENDER_SCALE;
}

// Your own arms, drawn on top of the world like a first-person game's view-model.
static void drawFPArms()
{
    const Monster &p = ents[0];
    if (p.hideT > 0.0f) return;
    memset(depthBuf, 0, sizeof(depthBuf)); // always in front, never clipped by walls

    float sy = sinf(camYaw), cy = cosf(camYaw), sp = sinf(camPitch), cp = cosf(camPitch);
    Vec3 fwd = {sy * cp, -sp, cy * cp}, right = {cy, 0.0f, -sy}, up = {sy * sp, cp, cy * sp};

    bool gor = p.type <= T_GOR_GREEN;
    Color base = TYPE_COLORS[p.type];
    if (p.freeze > 0.0f) base = lerpC(base, {205, 220, 255}, 0.45f);
    if (p.goo > 0.0f) base = lerpC(base, {110, 220, 90}, 0.5f);
    Color hand = gor ? Color{52, 45, 42} : Color{112, 100, 108};
    Color claw = {238, 232, 214};

    float spd = sqrtf(p.vx * p.vx + p.vz * p.vz);
    float sf = clampf(spd / 700.0f, 0.0f, 1.0f);
    float amp = p.onGround ? p.amp : 0.2f;
    float swing = sinf(p.bob) * amp;
    float au = p.atkT > 0.0f ? 1.0f - p.atkT / (p.atkKind == 2 ? RIP_T : PUNCH_T) : 0.0f;
    float aex = p.atkT > 0.0f ? sinf(au * 3.14159f) : 0.0f;
    float gk = bloodOn ? clampf(p.gore, 0.0f, 0.9f) : 0.0f;
    base = lerpC(base, BLOOD, gk * 0.7f);
    hand = lerpC(hand, BLOOD, gk);
    float rise = p.onGround ? 0.0f : clampf(p.vy / 900.0f, -0.6f, 1.0f) * 14.0f;

    for (int side = -1; side <= 1; side += 2)
    {
        float ph = swing * (float)side;
        float thrust = (p.atkKind == 1) ? (side == 1 ? aex : 0.0f) : aex;
        float x = side * 78.0f - side * 10.0f * sf - (p.atkKind == 2 ? side * 45.0f * aex : 0.0f);
        float y = -74.0f + fabsf(ph) * 6.0f + rise + thrust * 22.0f;
        float d = 150.0f + ph * 26.0f * (0.5f + sf) + thrust * 90.0f;
        auto at = [&](float xx, float yy, float dd) -> Vec3 {
            return {cam.pos.x + right.x * xx + up.x * yy + fwd.x * dd, cam.pos.y + right.y * xx + up.y * yy + fwd.y * dd,
                    cam.pos.z + right.z * xx + up.z * yy + fwd.z * dd};
        };
        // forearm (fur, tapering to the wrist), wrist tuft, then a closed fist with knuckles and a thumb
        Color fur = mulC(base, 0.92f), furDark = mulC(base, 0.6f);
        Vec3 elb = at(x + side * 30.0f, y - 46.0f, d - 135.0f);
        Vec3 wr = at(x + side * 1.0f, y - 1.0f, d + 4.0f);
        drawCylinder(elb, wr, 24.0f, 15.0f, fur, 10, 0.0f, 99999.0f);
        Vec3 tuft = at(x + side * 3.0f, y - 2.0f, d - 6.0f);
        drawEllipsoid(tuft.x, tuft.y, tuft.z, 17.0f, 15.0f, 13.0f, camYaw, camPitch, furDark, 0.0f, 10, 6, 99999.0f);
        Vec3 palm = at(x, y + 1.0f, d + 26.0f);
        drawEllipsoid(palm.x, palm.y, palm.z, 18.0f, 13.0f, 21.0f, camYaw, camPitch, hand, 0.0f, 10, 6, 99999.0f);
        for (int f = 0; f < 4; f++)
        {
            float fx = x + (f - 1.5f) * 9.0f;
            Vec3 k = at(fx, y + 5.0f, d + 43.0f - fabsf(f - 1.5f) * 2.0f);          // knuckle
            drawEllipsoid(k.x, k.y, k.z, 5.6f, 5.4f, 7.0f, camYaw, camPitch, mulC(hand, 1.06f), 0.0f, 8, 5, 99999.0f);
            Vec3 tip = at(fx, y - 4.0f, d + 49.0f - fabsf(f - 1.5f) * 2.0f);        // curled finger segment
            drawEllipsoid(tip.x, tip.y, tip.z, 5.0f, 5.0f, 6.0f, camYaw, camPitch, hand, 0.0f, 8, 5, 99999.0f);
        }
        Vec3 th = at(x - side * 16.0f, y + 2.0f, d + 34.0f);
        drawEllipsoid(th.x, th.y, th.z, 5.2f, 5.2f, 11.0f, camYaw, camPitch, hand, 0.0f, 8, 5, 99999.0f);
        if (!gor)
            for (int c = -1; c <= 2; c++)
            {
                Vec3 k0 = at(x + (c - 0.5f) * 9.0f, y - 5.0f, d + 52.0f), k1 = at(x + (c - 0.5f) * 9.0f, y - 8.0f, d + 82.0f);
                drawCylinder(k0, k1, 3.2f, 0.4f, gk > 0.2f ? lerpC(claw, BLOOD, gk) : claw, 6, 0.0f, 99999.0f);
            }
    }
}

static void placeCamera()
{
    if (firstPerson) { placeCameraFP(); return; }
    const Monster &p = ents[0];
    Vec3 target = {p.x, p.y + 110.0f, p.z};
    float dist = (mapId != MAP_JUNGLE) ? 400.0f : 560.0f;
    float cp = cosf(camPitch), sp = sinf(camPitch);
    Vec3 want = {target.x - sinf(camYaw) * cp * dist, target.y + sp * dist, target.z - cosf(camYaw) * cp * dist};

    Vec3 pos = want;
    for (int step = 1; step <= 16; step++)
    {
        float t = step / 16.0f;
        Vec3 q = {target.x + (want.x - target.x) * t, target.y + (want.y - target.y) * t, target.z + (want.z - target.z) * t};
        bool inside = false;
        for (int i = 0; i < numSolids; i++)
            if (q.y < solids[i].top + 20.0f && fabsf(q.x - solids[i].cx) < solids[i].hx + 22.0f && fabsf(q.z - solids[i].cz) < solids[i].hz + 22.0f)
            {
                inside = true;
                break;
            }
        if (inside)
        {
            float tb = (step - 1) / 16.0f;
            if (tb * dist < 190.0f) tb = fminf(1.0f, 190.0f / dist);
            pos = {target.x + (want.x - target.x) * tb, target.y + (want.y - target.y) * tb, target.z + (want.z - target.z) * tb};
            break;
        }
    }
    float maxY = hasCeiling() ? CEIL_H - 25.0f : 2000.0f;
    pos.y = clampf(pos.y, 30.0f, maxY);

    // Smooth follow (the camera trails a little), but never lag through a wall.
    if (!camInit) { camSmooth = pos; camInit = true; }
    float dsm = sqrtf((camSmooth.x - target.x) * (camSmooth.x - target.x) + (camSmooth.y - target.y) * (camSmooth.y - target.y) + (camSmooth.z - target.z) * (camSmooth.z - target.z));
    float dps = sqrtf((pos.x - target.x) * (pos.x - target.x) + (pos.y - target.y) * (pos.y - target.y) + (pos.z - target.z) * (pos.z - target.z));
    if (dps < dsm - 1.0f) camSmooth = pos;
    else
    {
        float k = 1.0f - expf(-14.0f * lastDt);
        camSmooth = {camSmooth.x + (pos.x - camSmooth.x) * k, camSmooth.y + (pos.y - camSmooth.y) * k, camSmooth.z + (pos.z - camSmooth.z) * k};
    }
    cam.pos = camSmooth;

    // Screen shake.
    if (camShake > 0.01f)
    {
        float a = camShake * 14.0f;
        cam.pos.x += sinf(gameTime * 71.0f) * a;
        cam.pos.y += cosf(gameTime * 83.0f) * a;
        cam.pos.z += sinf(gameTime * 59.0f) * a;
    }

    // Field of view widens when sprinting.
    float spd = sqrtf(p.vx * p.vx + p.vz * p.vz);
    float sf = clampf(spd / 700.0f, 0.0f, 1.0f);
    focalMul = approach(focalMul, 1.0f - 0.11f * sf * sf, 4.0f, lastDt);
    cam.yaw = camYaw;
    cam.pitch = camPitch + (camShake > 0.01f ? sinf(gameTime * 67.0f) * camShake * 0.02f : 0.0f);
    cam.focal = 1100.0f * focalMul / RENDER_SCALE;
}

static void renderPlay(Scene2D *sc)
{
    placeCamera();
    if (hasCeiling()) clearFrame({70, 62, 34}, {70, 62, 34}, false);
    else if (mapId == MAP_FACTORY) clearFrame(SKY_TOP, FOG_COLOR, true);
    else clearFrame(SKY_TOP, FOG_COLOR, true);
    drawWorldCommon(true, gameTime);
    if (firstPerson) drawFPArms();
    sc->BlitSmooth(colorBuf, RW, RH, RENDER_SCALE);
}

static void drawBar(Scene2D *s, int x, int y, int w, int h, float frac, Color fill)
{
    s->DrawRectangle(x - 2, y - 2, w + 4, h + 4, {14, 14, 20});
    s->DrawRectangle(x, y, w, h, {60, 60, 75});
    s->DrawRectangle(x, y, (int)(w * clampf(frac, 0.0f, 1.0f)), h, fill);
}

static void drawHud(Scene2D *s)
{
    const Monster &p = ents[0];
    Color white = {240, 240, 240};

    drawNumber(s, (int)ceilf(timeLeft), W / 2 - 60, 30, 64, white);
    drawBar(s, W / 2 - 300, 128, 600, 6, timeLeft / ROUND_SECONDS, {214, 218, 214});

    drawText(s, p.isMonster ? "MONSTER" : "GORILLA", 60, 36, 4, p.isMonster ? Color{200, 60, 56} : Color{214, 218, 214});
    char buf[64];
    snprintf(buf, sizeof(buf), "ROUND %d/%d", roundNo, TOTAL_ROUNDS);
    drawText(s, buf, 60, 92, 3, {226, 226, 222});
    drawText(s, "GORILLAS LEFT:", 60, 126, 4, white);
    drawNumber(s, countGorillas(), 400, 120, 40, {214, 218, 214});

    if (p.isMonster)
    {
        if (p.hideT <= 0.0f)
        {
            float f1 = 1.0f - clampf(p.punchCd / PUNCH_CD, 0.0f, 1.0f);
            float f2 = 1.0f - clampf(p.abilCd / RIP_CD, 0.0f, 1.0f);
            drawBar(s, W / 2 - 330, H - 62, 300, 20, f1, f1 >= 1.0f ? Color{226, 226, 222} : Color{120, 100, 80});
            drawText(s, "SQUARE: PUNCH", W / 2 - 330, H - 36, 3, white);
            drawBar(s, W / 2 + 30, H - 62, 300, 20, f2, f2 >= 1.0f ? Color{200, 60, 56} : Color{120, 60, 56});
            drawText(s, "CIRCLE: RIP APART", W / 2 + 30, H - 36, 3, white);
        }
    }
    else
    {
        drawBar(s, 60, H - 56, 400, 20, stamina, {226, 226, 222});
        drawText(s, "SPRINT", 60, H - 90, 3, white);
        if (p.wounded)
            drawText(s, "BLEEDING! RUN!", W / 2 - textWidth("BLEEDING! RUN!", 6) / 2, 170, 6, {235, 50, 50});
    }
    if (p.hideT > 0.0f)
        drawTextCentered(s, "RIPPED APART! COMING BACK AS A MONSTER", W / 2, H / 2 - 40, 6, {235, 50, 50});

    if (p.flash > 0.0f || (p.wounded && ((int)(gameTime * 3.0f) & 1)))
    {
        Color red = {150, 10, 16};
        int t = p.flash > 0.0f ? 36 : 14;
        s->DrawRectangle(0, 0, W, t, red);
        s->DrawRectangle(0, H - t, W, t, red);
        s->DrawRectangle(0, 0, t, H, red);
        s->DrawRectangle(W - t, 0, t, H, red);
    }

    if (firstPerson && p.hideT <= 0.0f)
    {
        s->DrawRectangle(W / 2 - 3, H / 2 - 3, 6, 6, {255, 255, 255});
        s->DrawRectangle(W / 2 - 1, H / 2 - 1, 2, 2, {20, 20, 20});
    }

    if (screenBlood > 0.02f && bloodOn)
    {
        int n = (int)(18.0f * clampf(screenBlood * 1.2f, 0.0f, 1.0f));
        for (int i = 0; i < n; i++)
        {
            unsigned int h = ((unsigned int)(i + 1) * 2654435761u) ^ 0x9E3779B9u;
            int bx = (int)((h >> 3) % W), by = (int)((h >> 11) % (H - 300));
            int sz = 30 + (int)((h >> 19) % 90);
            int drip = (int)((1.0f - screenBlood) * 140.0f) + (int)(h % 40);
            Color c = (i & 1) ? Color{128, 14, 16} : Color{86, 8, 10};
            sz = sz * 2 / 3;
            // round splat from overlapping discs, then a drip with a rounded tip
            int cxs = bx + sz / 2, cys = by + sz / 2;
            fillDisc(s, cxs, cys, sz / 2, c);
            fillDisc(s, cxs - sz / 3, cys + sz / 6, sz / 4, c);
            fillDisc(s, cxs + sz / 2 + 2, cys - sz / 8, sz / 5, c);
            fillDisc(s, cxs + sz / 5, cys + sz / 2, sz / 5, c);
            s->BlendRectangle(cxs - 3, cys + sz / 3, 6, drip, c, 150);
            fillDisc(s, cxs, cys + sz / 3 + drip, 6, c);
        }
    }

    // Minimap.
    int mw = gridMode ? 320 : 240;
    int mx = W - mw - 60, mh = (int)(mw * ARENA_D / ARENA_W);
    int my = H - 50 - mh;
    s->DrawRectangle(mx - 4, my - 4, mw + 8, mh + 8, {14, 14, 20});
    s->DrawRectangle(mx, my, mw, mh, gridMode ? Color{16, 16, 20} : (mapId == MAP_BACKROOMS ? Color{110, 98, 52} : Color{26, 36, 30}));
    if (gridMode)
        for (int gy = 0; gy < mzH; gy++)
            for (int gx = 0; gx < mzW; gx++)
            {
                if (!gridOpenA[gy][gx]) continue;
                int ge = gx + 1;
                while (ge < mzW && gridOpenA[gy][ge]) ge++;
                int x0 = mx + gx * mw / mzW, x1 = mx + ge * mw / mzW;
                int y0 = my + gy * mh / mzH, y1 = my + (gy + 1) * mh / mzH;
                s->DrawRectangle(x0, y0, x1 - x0, y1 - y0 > 0 ? y1 - y0 : 1, mapId == MAP_FACTORY ? Color{96, 102, 106} : Color{170, 150, 80});
                gx = ge;
            }
    for (int i = 0; i < numPonds; i++)
    {
        int rw = (int)(ponds[i].r * 2 / ARENA_W * mw);
        s->DrawRectangle(mx + (int)(ponds[i].x / ARENA_W * mw) - rw / 2, my + (int)(ponds[i].z / ARENA_D * mh) - rw / 2, rw, rw, {60, 130, 190});
    }
    if (mapId == MAP_BACKROOMS)
        for (int i = 0; i < numSolids; i++)
        {
            const Solid &so = solids[i];
            int x0 = mx + (int)((so.cx - so.hx) / ARENA_W * mw), z0 = my + (int)((so.cz - so.hz) / ARENA_D * mh);
            int ww = (int)(so.hx * 2 / ARENA_W * mw) + 2, hh = (int)(so.hz * 2 / ARENA_D * mh) + 2;
            if (x0 < mx || z0 < my || x0 + ww > mx + mw + 4 || z0 + hh > my + mh + 4) continue;
            s->DrawRectangle(x0, z0, ww, hh, {50, 44, 24});
        }
    for (int i = 0; i < NUM_ENT; i++)
    {
        const Monster &m = ents[i];
        if ((m.cloak > 0.0f || m.hideT > 0.0f) && !m.player) continue;
        int dx = mx + (int)(m.x / ARENA_W * mw), dz = my + (int)(m.z / ARENA_D * mh);
        Color c = m.isMonster ? Color{235, 50, 50} : Color{240, 240, 240};
        int sz = m.player ? 14 : 10;
        if (m.player) s->DrawRectangle(dx - sz / 2 - 2, dz - sz / 2 - 2, sz + 4, sz + 4, {255, 235, 90});
        s->DrawRectangle(dx - sz / 2, dz - sz / 2, sz, sz, c);
    }

    // Countdown and GO.
    if (countdown > 0.0f)
    {
        int n = (int)ceilf(countdown);
        drawNumber(s, n, W / 2 - 80, H / 2 - 260, 220, {226, 226, 222});
        drawTextCentered(s, p.isMonster ? "GET READY TO HUNT" : "GET READY TO RUN", W / 2, H / 2 + 10, 6, white);
    }
    else if (goT > 0.0f)
        drawTextCentered(s, "GO!", W / 2, H / 2 - 150, 24, {120, 235, 140});
}

// ---------------------------------------------------------------------------
// Menus
// ---------------------------------------------------------------------------
static const Color ACCENT = {196, 38, 36};      // blood red
static const Color TXT = {236, 236, 232}, TXT_DIM = {150, 152, 156}, TXT_OFF = {96, 98, 102};

static void drawTextRight(Scene2D *sc, const char *s, int xr, int y, int px, Color c) { drawText(sc, s, xr - textWidth(s, px), y, px, c); }

// Dark gradient on the left (or everywhere) so text stays readable over the 3D scene.
static void drawShade(Scene2D *sc, int widthPx, int maxAlpha)
{
    for (int x = 0; x < widthPx; x += 16)
    {
        float t = 1.0f - (float)x / (float)widthPx;
        sc->BlendRectangle(x, 0, 16, H, {6, 7, 9}, (int)(maxAlpha * t * t * 0.6f + maxAlpha * t * 0.4f));
    }
    for (int y = 0; y < 150; y += 10) // soft fade top and bottom
    {
        int a = (int)(150.0f * (1.0f - y / 150.0f) * (1.0f - y / 150.0f));
        sc->BlendRectangle(0, y, W, 10, {4, 4, 6}, a);
        sc->BlendRectangle(0, H - y - 10, W, 10, {4, 4, 6}, a);
    }
}

static void drawPanel(Scene2D *sc, int x, int y, int w, int h)
{
    sc->BlendRectangle(x, y, w, h, {8, 9, 12}, 190);
    sc->BlendRectangle(x, y, w, 2, {60, 62, 68}, 200);
    sc->BlendRectangle(x, y + h - 2, w, 2, {30, 31, 36}, 200);
    sc->BlendRectangle(x, y, 4, h, ACCENT, 255);
}

// One menu row. value may be NULL. Arrows are drawn around the value when the row is selected.
static void menuRow(Scene2D *sc, int x, int y, int w, int rowH, const char *label, const char *value, bool sel, bool enabled, int px)
{
    int capH = px * 7;
    int ty = y + (rowH - capH) / 2;
    if (sel)
    {
        sc->BlendRectangle(x, y, w, rowH - 6, {255, 255, 255}, 26);
        sc->BlendRectangle(x, y, 6, rowH - 6, ACCENT, 255);
    }
    Color lc = !enabled ? TXT_OFF : (sel ? TXT : TXT_DIM);
    drawText(sc, label, x + 28, ty, px, lc);
    if (value)
    {
        char b[64];
        snprintf(b, sizeof(b), sel && enabled ? "<  %s  >" : "%s", value);
        drawTextRight(sc, b, x + w - 24, ty, px, enabled ? (sel ? TXT : TXT_DIM) : TXT_OFF);
    }
}

static void drawHint(Scene2D *sc, const char *msg)
{
    drawTextCentered(sc, msg, W / 2, H - 70, 3, TXT_DIM);
}

static void drawTitleBlock(Scene2D *sc, const char *title, const char *sub, int x, int y, int px)
{
    drawText(sc, title, x, y, px, TXT);
    sc->BlendRectangle(x, y + px * 7 + 22, 170, 5, ACCENT, 255);
    if (sub) drawText(sc, sub, x, y + px * 7 + 48, 3, TXT_DIM);
}

static bool g_worldReady = false;
static void ensureMenuWorld()
{
    if (g_worldReady && mapId == MAP_JUNGLE && !gridMode) return;
    mapId = MAP_JUNGLE;
    buildWorld(MAP_JUNGLE);
    setupMapLook(MAP_JUNGLE);
    g_worldReady = true;
}

// Slow camera drift around a gorilla and a Ripper facing each other.
static void renderBackdrop(Scene2D *sc)
{
    ensureMenuWorld();
    float cxs = ARENA_W * 0.5f, czs = ARENA_D * 0.5f;
    float a = menuSpin * 0.12f;
    cam.pos = {cxs + sinf(a) * 950.0f, 250.0f + sinf(menuSpin * 0.2f) * 20.0f, czs - cosf(a) * 950.0f};
    cam.yaw = a - 0.22f;
    cam.pitch = 0.1f;
    cam.focal = 1000.0f / RENDER_SCALE;
    clearFrame(SKY_TOP, FOG_COLOR, true);
    drawFloor();
    for (int i = 0; i < numProps; i++)
    {
        const Prop &p = props[i];
        float dx = p.cx - cxs, dz = p.cz - czs;
        if (dx * dx + dz * dz < 520.0f * 520.0f && p.cy < 500.0f) continue;
        float ex = p.cx - cam.pos.x, ez = p.cz - cam.pos.z;
        if (ex * ex + ez * ez < 600.0f * 600.0f) continue; // nothing blocks the camera
        drawProp(p);
    }
    for (int k = 0; k < 2; k++)
    {
        Monster m;
        memset(&m, 0, sizeof(m));
        m.type = k ? T_RIPPER : T_GOR_BROWN;
        m.isMonster = (k == 1);
        m.onGround = true;
        m.x = cxs + (k ? 150.0f : -150.0f);
        m.z = czs;
        m.face = k ? -1.57f : 1.57f;
        m.abilCd = 1.0f;
        drawCharacter(m, 0.0f, menuSpin);
    }
    sc->BlitSmooth(colorBuf, RW, RH, RENDER_SCALE);
}

static void renderTitle(Scene2D *sc, int sel)
{
    renderBackdrop(sc);
    drawShade(sc, 1100, 235);
    drawTitleBlock(sc, "JUNGLE CHASE", "SURVIVE THE RIPPER   -   OR BE THE RIPPER", 140, 150, 17);
    static const char *items[3] = {"SOLO", "MULTIPLAYER", "SETTINGS"};
    for (int i = 0; i < 3; i++) menuRow(sc, 120, 520 + i * 92, 560, 92, items[i], NULL, sel == i, true, 6);
    drawHint(sc, "UP DOWN: SELECT        CROSS: CONFIRM");
    drawTextRight(sc, "V3  -  UNOFFICIAL HOMEBREW", W - 60, H - 62, 2, TXT_OFF);
}

static const int ROLE_TYPES[2] = {T_GOR_BROWN, T_RIPPER};
static int soloRow = 0;

static void renderStage(Scene2D *sc)
{
    ensureMenuWorld();
    float cxs = ARENA_W * 0.5f, czs = ARENA_D * 0.5f;
    cam.pos = {cxs, 340.0f, czs - 1180.0f};
    cam.yaw = 0.0f;
    cam.pitch = 0.17f;
    cam.focal = 1100.0f / RENDER_SCALE;
    clearFrame(SKY_TOP, FOG_COLOR, true);
    drawFloor();
    for (int i = 0; i < numProps; i++)
    {
        const Prop &p = props[i];
        if (fabsf(p.cx - cxs) < 1100.0f && p.cz > czs - 700.0f && p.cz < czs + 100.0f && p.cy < 500.0f) continue; // keep the stage clear
        drawProp(p);
    }
    for (int i = 0; i < NUM_TYPES; i++)
    {
        Monster m;
        memset(&m, 0, sizeof(m));
        m.type = i;
        m.onGround = true;
        m.isMonster = !isGorillaType(i);
        m.x = cxs + (i - (NUM_TYPES - 1) * 0.5f) * 270.0f;
        m.z = czs;
        m.face = 3.14159f;
        m.abilCd = 1.0f;
        m.bob = menuSpin * 0.5f;
        bool sel = (i == selectedType);
        Color pc = sel ? Color{226, 226, 222} : Color{70, 74, 92};
        drawBoxR(m.x, 6, m.z, 110, 6, 110, 0.0f, 0.0f, pc, sel ? 0.6f : 0.0f);
        drawCharacter(m, sel ? sinf(menuSpin) * 0.8f : sinf(menuSpin * 0.5f + i) * 0.15f, menuSpin);
    }
    sc->BlitSmooth(colorBuf, RW, RH, RENDER_SCALE);
}

static void renderSolo(Scene2D *sc)
{
    renderStage(sc);
    drawShade(sc, 1, 0);
    drawTitleBlock(sc, "SOLO MATCH", NULL, 120, 44, 9);
    drawTextCentered(sc, TYPE_NAMES[selectedType], W / 2, 250, 7, TXT);
    drawTextCentered(sc, TYPE_INFO[selectedType], W / 2, 330, 3, isGorillaType(selectedType) ? TXT_DIM : Color{236, 120, 104});

    int px = 460, pw = 1000, py = 640;
    drawPanel(sc, px, py, pw, 5 * 62 + 62);
    char v[48];
    const char *names[6] = {"CHARACTER", "MAP", "GORILLAS", "MONSTERS", "START MATCH", NULL};
    const char *vals[5];
    vals[0] = TYPE_NAMES[selectedType];
    vals[1] = MAP_NAMES[chosenMap];
    char gv[16], mv[16];
    snprintf(gv, sizeof(gv), "%d", cfgGorillas);
    snprintf(mv, sizeof(mv), "%d", cfgMonsters);
    vals[2] = gv;
    vals[3] = mv;
    vals[4] = NULL;
    for (int i = 0; i < 5; i++) menuRow(sc, px + 14, py + 10 + i * 62, pw - 28, 62, names[i], vals[i], soloRow == i, true, 4);
    bool pm = !isGorillaType(selectedType);
    snprintf(v, sizeof(v), "YOU ARE %s  -  %d PLAYERS IN TOTAL", pm ? "A MONSTER" : "A GORILLA", cfgGorillas + cfgMonsters);
    drawTextCentered(sc, v, W / 2, py + 10 + 5 * 62 + 4, 3, TXT_DIM);
    drawHint(sc, "UP DOWN: ROW      LEFT RIGHT: CHANGE      CROSS: START      CIRCLE: BACK");
}

static void renderListScreen(Scene2D *sc, const char *title, const char *sub, const char *const *items, const bool *enabled, int n, int sel)
{
    renderBackdrop(sc);
    drawShade(sc, 1100, 235);
    drawTitleBlock(sc, title, sub, 140, 150, 12);
    for (int i = 0; i < n; i++) menuRow(sc, 120, 460 + i * 92, 560, 92, items[i], NULL, sel == i, enabled ? enabled[i] : true, 5);
    drawHint(sc, "UP DOWN: SELECT        CROSS: CONFIRM        CIRCLE: BACK");
}

static int hostMap = 0, hostMax = 8, menuSel = 0;
static float joinT = 0.0f;
static const char *NET_NOTE = "LAN NETWORKING IS NOT CONNECTED IN THIS BUILD YET";

static void renderLanHost(Scene2D *sc)
{
    renderBackdrop(sc);
    drawShade(sc, 1300, 235);
    drawTitleBlock(sc, "CREATE GAME", "HOST A LAN LOBBY", 140, 110, 11);
    int px = 120, pw = 760, py = 380;
    char v[32];
    snprintf(v, sizeof(v), "%d", hostMax);
    menuRow(sc, px, py, pw, 80, "GAME NAME", "JUNGLE LOBBY", false, false, 4);
    menuRow(sc, px, py + 80, pw, 80, "MAP", MAP_NAMES[hostMap], menuSel == 0, true, 4);
    menuRow(sc, px, py + 160, pw, 80, "MAX PLAYERS", v, menuSel == 1, true, 4);
    menuRow(sc, px, py + 260, pw, 80, "START GAME", NULL, menuSel == 2, true, 4);
    menuRow(sc, px, py + 340, pw, 80, "BACK", NULL, menuSel == 3, true, 4);
    // lobby list
    drawPanel(sc, 980, 380, 760, 520);
    drawText(sc, "PLAYERS", 1020, 400, 3, TXT_DIM);
    snprintf(v, sizeof(v), "1 / %d", hostMax);
    drawTextRight(sc, v, 1700, 400, 3, TXT_DIM);
    for (int i = 0; i < hostMax && i < 8; i++)
    {
        int y = 450 + i * 54;
        sc->BlendRectangle(1000, y, 720, 46, {255, 255, 255}, i == 0 ? 24 : 10);
        drawText(sc, i == 0 ? "YOU  (HOST)" : "WAITING FOR PLAYER...", 1020, y + 11, 3, i == 0 ? TXT : TXT_OFF);
    }
    drawTextCentered(sc, NET_NOTE, W / 2, H - 150, 3, Color{236, 150, 90});
    drawTextCentered(sc, "START GAME PLAYS THE MATCH WITH BOTS INSTEAD", W / 2, H - 112, 3, TXT_DIM);
    drawHint(sc, "UP DOWN: ROW      LEFT RIGHT: CHANGE      CROSS: CONFIRM      CIRCLE: BACK");
}

static void renderLanJoin(Scene2D *sc)
{
    renderBackdrop(sc);
    drawShade(sc, 1300, 235);
    drawTitleBlock(sc, "JOIN GAME", "FIND A LAN LOBBY", 140, 110, 11);
    int px = 120, pw = 600, py = 380;
    menuRow(sc, px, py, pw, 80, "REFRESH", NULL, menuSel == 0, true, 4);
    menuRow(sc, px, py + 80, pw, 80, "ENTER HOST IP", "NOT AVAILABLE", menuSel == 1, false, 4);
    menuRow(sc, px, py + 160, pw, 80, "BACK", NULL, menuSel == 2, true, 4);
    drawPanel(sc, 800, 380, 940, 520);
    drawText(sc, "GAMES ON YOUR NETWORK", 840, 400, 3, TXT_DIM);
    char b[40];
    if (joinT < 2.5f)
    {
        int dots = (int)(joinT * 3.0f) % 4;
        snprintf(b, sizeof(b), "SEARCHING%.*s", dots, "...");
        drawTextCentered(sc, b, 1270, 610, 5, TXT);
    }
    else
    {
        drawTextCentered(sc, "NO GAMES FOUND", 1270, 590, 5, TXT_DIM);
        drawTextCentered(sc, "ASK A FRIEND TO CREATE A GAME, THEN REFRESH", 1270, 660, 3, TXT_OFF);
    }
    drawTextCentered(sc, NET_NOTE, W / 2, H - 110, 3, Color{236, 150, 90});
    drawHint(sc, "UP DOWN: ROW      CROSS: CONFIRM      CIRCLE: BACK");
}

static int setRoundIdx = 1, setRoundsIdx = 1, setSensIdx = 2, setBotIdx = 1, setDrawIdx = 2;
static const int ROUND_SECS[4] = {60, 90, 120, 180};
static const int ROUND_COUNTS[3] = {1, 3, 5};
static const float SENS_VALS[5] = {0.6f, 0.8f, 1.0f, 1.25f, 1.55f};
static const char *SENS_NAMES[5] = {"VERY LOW", "LOW", "NORMAL", "HIGH", "VERY HIGH"};
static const float BOT_VALS[3] = {0.85f, 1.0f, 1.15f};
static const char *BOT_NAMES[3] = {"EASY", "NORMAL", "HARD"};
static const float DRAW_VALS[3] = {0.65f, 0.85f, 1.0f};
static const char *DRAW_NAMES[3] = {"SHORT", "MEDIUM", "LONG"};

static void applySettings()
{
    ROUND_SECONDS = (float)ROUND_SECS[setRoundIdx];
    TOTAL_ROUNDS = ROUND_COUNTS[setRoundsIdx];
    lookSens = SENS_VALS[setSensIdx];
    botSpeedMul = BOT_VALS[setBotIdx];
    lodMax = DRAW_VALS[setDrawIdx];
    if (lodScale > lodMax) lodScale = lodMax;
}

static void renderSettings(Scene2D *sc)
{
    renderBackdrop(sc);
    drawShade(sc, 1500, 240);
    drawTitleBlock(sc, "SETTINGS", NULL, 140, 80, 11);
    int px = 120, pw = 900, py = 270, rh = 74;
    char v[9][24];
    snprintf(v[0], 24, "%s", bloodOn ? "ON" : "OFF");
    snprintf(v[1], 24, "%s", firstPerson ? "FIRST PERSON" : "THIRD PERSON");
    snprintf(v[2], 24, "%s", SENS_NAMES[setSensIdx]);
    snprintf(v[3], 24, "%s", invertY ? "ON" : "OFF");
    snprintf(v[4], 24, "%d SEC", ROUND_SECS[setRoundIdx]);
    snprintf(v[5], 24, "%d", ROUND_COUNTS[setRoundsIdx]);
    snprintf(v[6], 24, "%s", BOT_NAMES[setBotIdx]);
    snprintf(v[7], 24, "%s", DRAW_NAMES[setDrawIdx]);
    const char *names[9] = {"BLOOD", "DEFAULT VIEW", "LOOK SPEED", "INVERT LOOK Y", "ROUND TIME", "ROUNDS PER MATCH", "BOT SPEED", "DRAW DISTANCE", "BACK"};
    for (int i = 0; i < 9; i++) menuRow(sc, px, py + i * rh, pw, rh, names[i], i < 8 ? v[i] : NULL, menuSel == i, true, 4);
    drawHint(sc, "UP DOWN: ROW      LEFT RIGHT: CHANGE      CIRCLE: BACK");
}

static const char *slotName(int i, char *buf)
{
    if (i == 0) return "YOU";
    snprintf(buf, 16, "BOT %d", i);
    return buf;
}

static void renderScoreboard(Scene2D *sc, bool finalScreen)
{
    sc->DrawRectangle(0, 0, W, H, {22, 24, 34});
    Color white = {240, 240, 240};
    char b[64], nm[16];
    if (finalScreen)
    {
        int best = 0;
        for (int i = 1; i < NUM_ENT; i++) if (totalScore[i] > totalScore[best]) best = i;
        drawTextCentered(sc, "MATCH OVER", W / 2, 30, 8, {226, 226, 222});
        snprintf(b, sizeof(b), "CHAMPION: %s", slotName(best, nm));
        drawTextCentered(sc, b, W / 2, 120, 6, best == 0 ? Color{120, 235, 140} : white);
    }
    else
    {
        drawTextCentered(sc, monstersWon ? "MONSTERS WIN THE ROUND" : "GORILLAS WIN THE ROUND", W / 2, 30, 8,
                         monstersWon ? Color{200, 60, 56} : Color{214, 218, 214});
        snprintf(b, sizeof(b), "ROUND %d OF %d", roundNo, TOTAL_ROUNDS);
        drawTextCentered(sc, b, W / 2, 110, 5, {226, 226, 222});
    }
    drawText(sc, "PLAYER", 300, 170, 3, {160, 165, 185});
    if (!finalScreen) drawText(sc, "ROUND", 1000, 170, 3, {160, 165, 185});
    drawText(sc, "TOTAL", 1300, 170, 3, {160, 165, 185});

    int rh = NUM_ENT > 8 ? 66 : 100;
    int sw = rh - 24;
    bool cp = NUM_ENT > 8;
    for (int i = 0; i < NUM_ENT; i++)
    {
        const Monster &m = ents[i];
        int y = 205 + i * rh;
        sc->BlendRectangle(120, y - 6, 1680, rh - 4, {255, 255, 255}, i & 1 ? 8 : 16);
        sc->DrawRectangle(140, y, sw, sw, TYPE_COLORS[m.type]);
        if (m.player) sc->DrawRectangle(140, y - 6, sw, 5, {255, 235, 90});
        drawText(sc, slotName(i, nm), 300, y + (cp ? 2 : 4), cp ? 3 : 4, m.player ? Color{255, 235, 90} : white);
        drawText(sc, m.isMonster ? "MONSTER" : "SURVIVOR", cp ? 520 : 300, y + (cp ? 2 : 46), 3, m.isMonster ? Color{235, 90, 80} : Color{214, 218, 214});
        if (m.kills > 0)
        {
            snprintf(b, sizeof(b), "INFECTED %d", m.kills);
            drawText(sc, b, cp ? 760 : 560, y + (cp ? 2 : 46), 3, {235, 120, 100});
        }
        else if (!m.isMonster)
        {
            snprintf(b, sizeof(b), "SURVIVED %d S", (int)m.survived);
            drawText(sc, b, cp ? 760 : 560, y + (cp ? 2 : 46), 3, {150, 230, 170});
        }
        if (!finalScreen)
        {
            snprintf(b, sizeof(b), "+%d", roundScore[i]);
            drawText(sc, b, 1000, y + (cp ? 2 : 20), cp ? 4 : 5, {226, 226, 222});
        }
        snprintf(b, sizeof(b), "%d", totalScore[i]);
        drawText(sc, b, 1300, y + (cp ? 2 : 20), cp ? 4 : 5, white);
        int bar = (int)clampf(totalScore[i] * 1.6f, 0.0f, 300.0f);
        sc->DrawRectangle(1490, y + (cp ? 12 : 22), bar + 4, cp ? 20 : 30, m.player ? Color{226, 226, 222} : Color{110, 150, 220});
    }
    const char *hint = finalScreen ? "CROSS: BACK TO MENU" : (roundNo < TOTAL_ROUNDS ? "CROSS: NEXT ROUND" : "CROSS: SEE FINAL RESULT");
    drawTextCentered(sc, hint, W / 2, H - 60, 4, {120, 170, 255});
}

static void renderPauseOverlay(Scene2D *sc)
{
    sc->DrawRectangle(W / 2 - 420, H / 2 - 190, 840, 380, {16, 18, 28});
    sc->DrawRectangle(W / 2 - 416, H / 2 - 186, 832, 372, {44, 48, 70});
    drawTextCentered(sc, "PAUSED", W / 2, H / 2 - 150, 9, {226, 226, 222});
    drawTextCentered(sc, "CROSS: RESUME", W / 2, H / 2 - 50, 5, {120, 235, 140});
    drawTextCentered(sc, "L1: FIRST OR THIRD PERSON", W / 2, H / 2 + 25, 4, {120, 200, 255});
    drawTextCentered(sc, "TRIANGLE: QUIT TO MENU", W / 2, H / 2 + 100, 5, {235, 120, 100});
}

static int titleSel = 0;
static void goToMenu()
{
    state = STATE_TITLE;
    g_worldReady = false;
    paused = false;
    mapId = MAP_JUNGLE;
    buildWorld(MAP_JUNGLE);
    setupMapLook(MAP_JUNGLE);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);

    auto scene = new Scene2D(FRAME_WIDTH, FRAME_HEIGHT, FRAME_DEPTH);
    if (!scene->Init(0xC000000, 2))
    {
        DEBUGLOG << "Failed to initialize 2D scene";
        for (;;) {}
    }
    if (!initPad())
        DEBUGLOG << "Controller not available";

    uint64_t last = sceKernelGetProcessTime();

    for (;;)
    {
        uint64_t now = sceKernelGetProcessTime();
        float dt = (float)(now - last) / 1000000.0f;
        last = now;
        if (state == STATE_PLAY && !paused)
        {
            // Keep the frame rate up: pull the draw distance in when frames run long, ease it back out when there is headroom.
            if (dt > 0.036f) lodScale -= 0.03f;
            else if (dt < 0.021f) lodScale += 0.004f;
            lodScale = clampf(lodScale, 0.5f, lodMax);
            applyLod();
        }
        if (dt > 0.05f) dt = 0.05f;
        if (dt < 0.0f) dt = 0.0f;

        Input in = readInput();
        rngState += (unsigned int)now;

        if (state < STATE_PLAY)
        {
            menuSpin += dt * 1.4f;
            gameTime += dt;
            auto wrap = [](int v, int n) { return (v % n + n) % n; };
            int dv = (in.down ? 1 : 0) - (in.up ? 1 : 0);
            int dh = (in.right ? 1 : 0) - (in.left ? 1 : 0);
            auto startMatch = [&]() {
                mapId = chosenMap;
                roundNo = 1;
                memset(totalScore, 0, sizeof(totalScore));
                g_worldReady = false;
                applySettings();
                startRound();
                state = STATE_PLAY;
            };
            if (state == STATE_TITLE)
            {
                titleSel = wrap(titleSel + dv, 3);
                renderTitle(scene, titleSel);
                if (in.cross)
                {
                    if (titleSel == 0) { state = STATE_SELECT; soloRow = 0; }
                    else if (titleSel == 1) { state = STATE_MULTI; menuSel = 0; }
                    else { state = STATE_SETTINGS; menuSel = 0; }
                }
            }
            else if (state == STATE_SELECT)
            {
                soloRow = wrap(soloRow + dv, 5);
                if (dh)
                {
                    if (soloRow == 0) selectedType = wrap(selectedType + dh, NUM_TYPES);
                    else if (soloRow == 1) chosenMap = wrap(chosenMap + dh, NUM_MAPS);
                    else if (soloRow == 2) cfgGorillas = (int)clampf((float)(cfgGorillas + dh), 1.0f, (float)(MAX_ENT - cfgMonsters));
                    else if (soloRow == 3) cfgMonsters = (int)clampf((float)(cfgMonsters + dh), 1.0f, fminf(5.0f, (float)(MAX_ENT - cfgGorillas)));
                }
                renderSolo(scene);
                if (in.circle) state = STATE_TITLE;
                else if (in.cross) startMatch();
            }
            else if (state == STATE_MULTI || state == STATE_LAN)
            {
                bool top = (state == STATE_MULTI);
                static const char *topItems[3] = {"LAN", "ONLINE  -  COMING SOON", "BACK"};
                static const bool topEn[3] = {true, false, true};
                static const char *lanItems[3] = {"CREATE GAME", "JOIN GAME", "BACK"};
                menuSel = wrap(menuSel + dv, 3);
                renderListScreen(scene, top ? "MULTIPLAYER" : "LAN", top ? "PLAY WITH FRIENDS" : "PLAY ON YOUR LOCAL NETWORK",
                                 top ? topItems : lanItems, top ? topEn : NULL, 3, menuSel);
                if (in.circle || (in.cross && menuSel == 2)) { state = top ? STATE_TITLE : STATE_MULTI; menuSel = 0; }
                else if (in.cross && top && menuSel == 0) { state = STATE_LAN; menuSel = 0; }
                else if (in.cross && !top && menuSel == 0) { state = STATE_LANHOST; menuSel = 0; }
                else if (in.cross && !top && menuSel == 1) { state = STATE_LANJOIN; menuSel = 0; joinT = 0.0f; }
            }
            else if (state == STATE_LANHOST)
            {
                menuSel = wrap(menuSel + dv, 4);
                if (dh && menuSel == 0) hostMap = wrap(hostMap + dh, NUM_MAPS);
                if (dh && menuSel == 1) hostMax = (int)clampf((float)(hostMax + dh), 2.0f, (float)MAX_ENT);
                renderLanHost(scene);
                if (in.circle || (in.cross && menuSel == 3)) { state = STATE_LAN; menuSel = 0; }
                else if (in.cross && menuSel == 2)
                {
                    // No networking yet: start the match with bots filling the slots.
                    chosenMap = hostMap;
                    selectedType = T_GOR_BROWN;
                    cfgMonsters = hostMax >= 8 ? 2 : 1;
                    cfgGorillas = hostMax - cfgMonsters;
                    startMatch();
                }
            }
            else if (state == STATE_LANJOIN)
            {
                joinT += dt;
                menuSel = wrap(menuSel + dv, 3);
                renderLanJoin(scene);
                if (in.circle || (in.cross && menuSel == 2)) { state = STATE_LAN; menuSel = 1; }
                else if (in.cross && menuSel == 0) joinT = 0.0f;
            }
            else if (state == STATE_SETTINGS)
            {
                menuSel = wrap(menuSel + dv, 9);
                bool act = dh != 0 || in.cross;
                int d = dh ? dh : 1;
                if (act)
                {
                    switch (menuSel)
                    {
                    case 0: bloodOn = !bloodOn; break;
                    case 1: firstPerson = !firstPerson; break;
                    case 2: setSensIdx = wrap(setSensIdx + d, 5); break;
                    case 3: invertY = !invertY; break;
                    case 4: setRoundIdx = wrap(setRoundIdx + d, 4); break;
                    case 5: setRoundsIdx = wrap(setRoundsIdx + d, 3); break;
                    case 6: setBotIdx = wrap(setBotIdx + d, 3); break;
                    case 7: setDrawIdx = wrap(setDrawIdx + d, 3); break;
                    default: if (in.cross) { state = STATE_TITLE; } break;
                    }
                    applySettings();
                }
                renderSettings(scene);
                if (in.circle) state = STATE_TITLE;
            }
        }
        else if (state == STATE_PLAY)
        {
            if (in.options) paused = !paused;
            if (paused && in.view) toggleView();
            if (!paused) updatePlay(in, dt);
            if (state == STATE_PLAY)
            {
                renderPlay(scene);
                drawHud(scene);
                if (paused)
                {
                    renderPauseOverlay(scene);
                    if (in.cross) paused = false;
                    else if (in.triangle) goToMenu();
                }
            }
        }
        if (state == STATE_RESULT)
        {
            renderScoreboard(scene, false);
            if (in.cross)
            {
                if (roundNo < TOTAL_ROUNDS) { roundNo++; startRound(); state = STATE_PLAY; }
                else state = STATE_FINAL;
            }
        }
        else if (state == STATE_FINAL)
        {
            renderScoreboard(scene, true);
            if (in.cross) goToMenu();
        }

        scene->SubmitFlip(frameID);
        scene->FrameWait(frameID);
        scene->FrameBufferSwap();
        frameID++;
    }
    return 0;
}
