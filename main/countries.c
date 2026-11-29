/*
 * Country table and procedural flags.
 *
 * A flag is a list of layers in flag coordinates (u across 0..1, v down 0..1):
 * rectangles, circles (radius in flag heights, so they stay round), and convex
 * polygons (stars are a pentagon plus five triangles). Drawing walks the flag
 * in narrow vertical slices; each slice can be shifted up/down for a waving
 * cloth with a bit of shading. Simplified designs: recognisable at 40 px.
 */

#include <math.h>
#include <string.h>
#include "gfx.h"
#include "audio.h"
#include "countries.h"

#define K(r, g, b) RGB(r, g, b)
#define WHITE  K(255, 255, 255)
#define BLACK  K(0, 0, 0)
#define RED    K(206, 17, 38)
#define BLUE   K(0, 56, 147)
#define NAVY   K(0, 36, 125)
#define YELLOW K(255, 205, 0)
#define GREEN  K(0, 146, 70)
#define ORANGE K(255, 130, 0)
#define SKY    K(116, 172, 223)

const country_t g_countries[] = {
    {"us", "USA", "USA", K(40, 70, 170), RED},
    {"gb", "GBR", "BRITAIN", NAVY, RED},
    {"de", "GER", "GERMANY", BLACK, RED},
    {"fr", "FRA", "FRANCE", BLUE, RED},
    {"it", "ITA", "ITALY", K(0, 110, 200), GREEN},
    {"es", "ESP", "SPAIN", RED, YELLOW},
    {"se", "SWE", "SWEDEN", K(0, 106, 167), YELLOW},
    {"no", "NOR", "NORWAY", RED, NAVY},
    {"dk", "DEN", "DENMARK", RED, WHITE},
    {"fi", "FIN", "FINLAND", K(0, 53, 128), WHITE},
    {"is", "ISL", "ICELAND", K(2, 82, 156), RED},
    {"nl", "NED", "NETHERLANDS", ORANGE, BLUE},
    {"be", "BEL", "BELGIUM", RED, YELLOW},
    {"pl", "POL", "POLAND", RED, WHITE},
    {"pt", "POR", "PORTUGAL", K(0, 102, 0), RED},
    {"ie", "IRL", "IRELAND", GREEN, ORANGE},
    {"at", "AUT", "AUSTRIA", RED, WHITE},
    {"hu", "HUN", "HUNGARY", RED, GREEN},
    {"ee", "EST", "ESTONIA", K(0, 114, 206), BLACK},
    {"ua", "UKR", "UKRAINE", K(0, 87, 183), YELLOW},
    {"gr", "GRE", "GREECE", K(13, 94, 175), WHITE},
    {"tr", "TUR", "TURKEY", RED, WHITE},
    {"jp", "JPN", "JAPAN", K(20, 40, 110), RED},
    {"kr", "KOR", "KOREA", BLUE, RED},
    {"cn", "CHN", "CHINA", RED, YELLOW},
    {"in", "IND", "INDIA", K(0, 80, 160), ORANGE},
    {"br", "BRA", "BRAZIL", YELLOW, GREEN},
    {"ar", "ARG", "ARGENTINA", SKY, WHITE},
    {"ca", "CAN", "CANADA", RED, WHITE},
    {"mx", "MEX", "MEXICO", GREEN, RED},
    {"au", "AUS", "AUSTRALIA", K(0, 0, 139), YELLOW},
};
const int g_country_count = sizeof(g_countries) / sizeof(g_countries[0]);

/* ---------- layers ---------- */

typedef enum { L_RECT, L_CIRC, L_POLY } ltype_t;
typedef struct {
    uint8_t type, n;
    uint16_t c;
    float p[12];   /* rect: u0 v0 u1 v1 | circ: cu cv r | poly: u,v pairs */
} layer_t;

#define MAXL 72
static layer_t s_l[MAXL];
static int s_n;
static float s_aspect;   /* w / h of the flag being drawn */

static void rect(float u0, float v0, float u1, float v1, uint16_t c)
{
    if (s_n < MAXL) {
        s_l[s_n++] = (layer_t){.type = L_RECT, .c = c, .p = {u0, v0, u1, v1}};
    }
}

static void circ(float cu, float cv, float r, uint16_t c)
{
    if (s_n < MAXL) {
        s_l[s_n++] = (layer_t){.type = L_CIRC, .c = c, .p = {cu, cv, r}};
    }
}

static void poly(int n, const float *uv, uint16_t c)
{
    if (s_n < MAXL && n <= 6) {
        layer_t *l = &s_l[s_n++];
        *l = (layer_t){.type = L_POLY, .n = (uint8_t)n, .c = c};
        memcpy(l->p, uv, sizeof(float) * 2 * n);
    }
}

static void quad(float u0, float v0, float u1, float v1, float u2, float v2, float u3, float v3, uint16_t c)
{
    const float p[8] = {u0, v0, u1, v1, u2, v2, u3, v3};
    poly(4, p, c);
}

/* five-point star, radius r in flag heights, `rot` radians */
static void star(float cu, float cv, float r, float rot, uint16_t c)
{
    const float ri = r * 0.382f;
    float ou[5], ov[5], iu[5], iv[5];
    for (int i = 0; i < 5; i++) {
        const float a = rot + i * 1.2566f, b = a + 0.6283f;
        ou[i] = cu + sinf(a) * r / s_aspect;
        ov[i] = cv - cosf(a) * r;
        iu[i] = cu + sinf(b) * ri / s_aspect;
        iv[i] = cv - cosf(b) * ri;
    }
    const float pent[10] = {iu[0], iv[0], iu[1], iv[1], iu[2], iv[2], iu[3], iv[3], iu[4], iv[4]};
    poly(5, pent, c);
    for (int i = 0; i < 5; i++) {
        const int j = (i + 4) % 5;   /* inner points either side of outer point i */
        const float t[6] = {ou[i], ov[i], iu[i], iv[i], iu[j], iv[j]};
        poly(3, t, c);
    }
}

static void hstripes(int n, const uint16_t *c)
{
    for (int i = 0; i < n; i++) {
        rect(0, (float)i / n, 1, (float)(i + 1) / n, c[i]);
    }
}

static void vstripes(int n, const uint16_t *c)
{
    for (int i = 0; i < n; i++) {
        rect((float)i / n, 0, (float)(i + 1) / n, 1, c[i]);
    }
}

/* Nordic cross: the vertical bar's centre at `cu`; widths in flag heights */
static void nordic(float cu, float wide, uint16_t c)
{
    const float hw = wide / 2.0f / s_aspect;
    rect(cu - hw, 0, cu + hw, 1, c);
    rect(0, 0.5f - wide / 2.0f, 1, 0.5f + wide / 2.0f, c);
}

/* union flag inside the box (u0,v0)-(u1,v1) */
static void union_jack(float u0, float v0, float u1, float v1)
{
    const float W = u1 - u0, H = v1 - v0;
#define UX(x) (u0 + (x) * W)
#define VY(y) (v0 + (y) * H)
    rect(u0, v0, u1, v1, NAVY);
    const float d = 0.12f, r = 0.045f;   /* half widths of the diagonals, box units */
    quad(UX(0), VY(0), UX(d), VY(0), UX(1), VY(1), UX(1 - d), VY(1), WHITE);
    quad(UX(0), VY(0), UX(0), VY(d * 1.6f), UX(1), VY(1), UX(1), VY(1 - d * 1.6f), WHITE);
    quad(UX(1), VY(0), UX(1 - d), VY(0), UX(0), VY(1), UX(d), VY(1), WHITE);
    quad(UX(1), VY(0), UX(1), VY(d * 1.6f), UX(0), VY(1), UX(0), VY(1 - d * 1.6f), WHITE);
    quad(UX(0), VY(0), UX(r), VY(0), UX(1), VY(1), UX(1 - r), VY(1), RED);
    quad(UX(1), VY(0), UX(1 - r), VY(0), UX(0), VY(1), UX(r), VY(1), RED);
    rect(UX(0.5f - 0.11f), v0, UX(0.5f + 0.11f), v1, WHITE);
    rect(u0, VY(0.5f - 0.17f), u1, VY(0.5f + 0.17f), WHITE);
    rect(UX(0.5f - 0.065f), v0, UX(0.5f + 0.065f), v1, RED);
    rect(u0, VY(0.5f - 0.1f), u1, VY(0.5f + 0.1f), RED);
#undef UX
#undef VY
}

static void build(const char *cc)
{
    s_n = 0;
#define IS(x) (!strcmp(cc, x))
    if (IS("us")) {
        rect(0, 0, 1, 1, WHITE);
        for (int i = 0; i < 7; i++) {
            rect(0, i * 2 / 13.0f, 1, (i * 2 + 1) / 13.0f, K(178, 34, 52));
        }
        rect(0, 0, 0.4f, 7 / 13.0f, K(60, 59, 110));
        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < 5; c++) {
                circ(0.045f + c * 0.078f + (r & 1) * 0.039f, 0.07f + r * 0.13f, 0.028f, WHITE);
            }
        }
    } else if (IS("gb")) {
        union_jack(0, 0, 1, 1);
    } else if (IS("de")) {
        hstripes(3, (const uint16_t[]){BLACK, K(221, 0, 0), K(255, 206, 0)});
    } else if (IS("fr")) {
        vstripes(3, (const uint16_t[]){K(0, 35, 149), WHITE, K(237, 41, 57)});
    } else if (IS("it")) {
        vstripes(3, (const uint16_t[]){K(0, 146, 70), WHITE, K(206, 43, 55)});
    } else if (IS("es")) {
        rect(0, 0, 1, 1, K(170, 21, 27));
        rect(0, 0.25f, 1, 0.75f, K(241, 191, 0));
    } else if (IS("se")) {
        rect(0, 0, 1, 1, K(0, 106, 167));
        nordic(0.375f, 0.2f, K(254, 204, 0));
    } else if (IS("no")) {
        rect(0, 0, 1, 1, K(186, 12, 47));
        nordic(0.36f, 0.25f, WHITE);
        nordic(0.36f, 0.125f, K(0, 32, 91));
    } else if (IS("dk")) {
        rect(0, 0, 1, 1, K(200, 16, 46));
        nordic(0.36f, 0.14f, WHITE);
    } else if (IS("fi")) {
        rect(0, 0, 1, 1, WHITE);
        nordic(0.36f, 0.27f, K(0, 47, 108));
    } else if (IS("is")) {
        rect(0, 0, 1, 1, K(2, 82, 156));
        nordic(0.36f, 0.25f, WHITE);
        nordic(0.36f, 0.125f, K(220, 30, 53));
    } else if (IS("nl")) {
        hstripes(3, (const uint16_t[]){K(174, 28, 40), WHITE, K(33, 70, 139)});
    } else if (IS("be")) {
        vstripes(3, (const uint16_t[]){BLACK, K(253, 218, 36), K(239, 51, 64)});
    } else if (IS("pl")) {
        hstripes(2, (const uint16_t[]){WHITE, K(220, 20, 60)});
    } else if (IS("pt")) {
        rect(0, 0, 1, 1, K(255, 0, 0));
        rect(0, 0, 0.4f, 1, K(0, 102, 0));
        circ(0.4f, 0.5f, 0.22f, K(255, 220, 0));
        circ(0.4f, 0.5f, 0.15f, K(255, 0, 0));
        circ(0.4f, 0.5f, 0.09f, WHITE);
    } else if (IS("ie")) {
        vstripes(3, (const uint16_t[]){K(22, 155, 98), WHITE, K(255, 136, 62)});
    } else if (IS("at")) {
        hstripes(3, (const uint16_t[]){K(200, 16, 46), WHITE, K(200, 16, 46)});
    } else if (IS("hu")) {
        hstripes(3, (const uint16_t[]){K(206, 41, 57), WHITE, K(71, 112, 80)});
    } else if (IS("ee")) {
        hstripes(3, (const uint16_t[]){K(0, 114, 206), BLACK, WHITE});
    } else if (IS("ua")) {
        hstripes(2, (const uint16_t[]){K(0, 87, 183), K(255, 215, 0)});
    } else if (IS("gr")) {
        const uint16_t b = K(13, 94, 175);
        for (int i = 0; i < 9; i++) {
            rect(0, i / 9.0f, 1, (i + 1) / 9.0f, (i & 1) ? WHITE : b);
        }
        rect(0, 0, 0.37f, 5 / 9.0f, b);
        rect(0.148f, 0, 0.222f, 5 / 9.0f, WHITE);
        rect(0, 2 / 9.0f, 0.37f, 3 / 9.0f, WHITE);
    } else if (IS("tr")) {
        const uint16_t r = K(227, 10, 23);
        rect(0, 0, 1, 1, r);
        circ(0.36f, 0.5f, 0.25f, WHITE);
        circ(0.40f, 0.5f, 0.2f, r);
        star(0.55f, 0.5f, 0.12f, -1.5708f, WHITE);
    } else if (IS("jp")) {
        rect(0, 0, 1, 1, WHITE);
        circ(0.5f, 0.5f, 0.3f, K(188, 0, 45));
    } else if (IS("kr")) {
        rect(0, 0, 1, 1, WHITE);
        circ(0.5f, 0.5f, 0.25f, K(0, 71, 160));
        /* red upper half (tilted) as a polygon fan */
        float p[12];
        for (int i = 0; i < 6; i++) {
            const float a = -2.55f + i * (3.14159f / 5.0f);
            p[2 * i] = 0.5f + cosf(a) * 0.25f / s_aspect;
            p[2 * i + 1] = 0.5f + sinf(a) * 0.25f;
        }
        poly(6, p, K(205, 46, 58));
        circ(0.5f - 0.0625f / s_aspect * 1.0f, 0.5f - 0.04f, 0.125f, K(205, 46, 58));
        circ(0.5f + 0.0625f / s_aspect * 1.0f, 0.5f + 0.04f, 0.125f, K(0, 71, 160));
        /* trigrams as short black bars */
        /* trigrams: three short black bars at each corner, square to the diagonal */
        const float tu[4] = {0.2f, 0.8f, 0.2f, 0.8f}, tv[4] = {0.22f, 0.22f, 0.78f, 0.78f};
        for (int i = 0; i < 4; i++) {
            const float th = (i == 0 || i == 3) ? -0.98f : 0.98f;   /* bar direction (height units) */
            const float dx = cosf(th), dy = sinf(th), nx = -dy, ny = dx;
            for (int k = 0; k < 3; k++) {
                const float o = (k - 1) * 0.055f, L = 0.09f, T = 0.016f;
                const float cx = nx * o, cy = ny * o;
#define PU(a, b) (tu[i] + (cx + dx * (a) + nx * (b)) / s_aspect)
#define PV(a, b) (tv[i] + cy + dy * (a) + ny * (b))
                quad(PU(-L, -T), PV(-L, -T), PU(L, -T), PV(L, -T), PU(L, T), PV(L, T), PU(-L, T), PV(-L, T), BLACK);
#undef PU
#undef PV
            }
        }
    } else if (IS("cn")) {
        const uint16_t y = K(255, 222, 0);
        rect(0, 0, 1, 1, K(238, 28, 37));
        star(0.17f, 0.25f, 0.15f, 0.0f, y);
        star(0.33f, 0.1f, 0.05f, 0.6f, y);
        star(0.4f, 0.2f, 0.05f, 0.9f, y);
        star(0.4f, 0.35f, 0.05f, 0.0f, y);
        star(0.33f, 0.45f, 0.05f, 0.4f, y);
    } else if (IS("in")) {
        hstripes(3, (const uint16_t[]){K(255, 153, 51), WHITE, K(19, 136, 8)});
        circ(0.5f, 0.5f, 0.14f, K(0, 0, 128));
        circ(0.5f, 0.5f, 0.115f, WHITE);
        circ(0.5f, 0.5f, 0.035f, K(0, 0, 128));
    } else if (IS("br")) {
        rect(0, 0, 1, 1, K(0, 151, 57));
        quad(0.5f, 0.08f, 0.92f, 0.5f, 0.5f, 0.92f, 0.08f, 0.5f, K(254, 221, 0));
        circ(0.5f, 0.5f, 0.25f, K(1, 33, 105));
        quad(0.33f, 0.47f, 0.66f, 0.5f, 0.66f, 0.55f, 0.33f, 0.52f, WHITE);
    } else if (IS("ar")) {
        hstripes(3, (const uint16_t[]){K(116, 172, 223), WHITE, K(116, 172, 223)});
        circ(0.5f, 0.5f, 0.11f, K(246, 180, 14));
    } else if (IS("ca")) {
        const uint16_t r = K(216, 6, 33);
        rect(0, 0, 1, 1, WHITE);
        rect(0, 0, 0.25f, 1, r);
        rect(0.75f, 0, 1, 1, r);
        star(0.5f, 0.47f, 0.3f, 0.0f, r);      /* the leaf, simplified */
        rect(0.49f, 0.55f, 0.51f, 0.8f, r);
    } else if (IS("mx")) {
        vstripes(3, (const uint16_t[]){K(0, 104, 71), WHITE, K(206, 17, 38)});
        circ(0.5f, 0.5f, 0.14f, K(140, 90, 40));
        circ(0.5f, 0.56f, 0.07f, K(60, 130, 60));
    } else if (IS("au")) {
        rect(0, 0, 1, 1, K(0, 0, 139));
        union_jack(0, 0, 0.5f, 0.5f);
        star(0.25f, 0.75f, 0.14f, 0.0f, WHITE);
        star(0.75f, 0.83f, 0.07f, 0.0f, WHITE);
        star(0.62f, 0.45f, 0.07f, 0.0f, WHITE);
        star(0.75f, 0.17f, 0.07f, 0.0f, WHITE);
        star(0.87f, 0.38f, 0.07f, 0.0f, WHITE);
    } else {
        rect(0, 0, 1, 1, K(90, 90, 100));   /* unknown */
    }
#undef IS
}

/* vertical extent [v0, v1] of a layer at column u; false if it misses */
static bool layer_span(const layer_t *l, float u, float *v0, float *v1)
{
    switch (l->type) {
    case L_RECT:
        if (u < l->p[0] || u >= l->p[2]) {
            return false;
        }
        *v0 = l->p[1];
        *v1 = l->p[3];
        return true;
    case L_CIRC: {
        const float du = (u - l->p[0]) * s_aspect;
        const float r = l->p[2];
        if (fabsf(du) >= r) {
            return false;
        }
        const float h = sqrtf(r * r - du * du);
        *v0 = l->p[1] - h;
        *v1 = l->p[1] + h;
        return true;
    }
    case L_POLY: {
        float lo = 1e9f, hi = -1e9f;
        for (int i = 0; i < l->n; i++) {
            const int j = (i + 1) % l->n;
            const float ua = l->p[2 * i], va = l->p[2 * i + 1], ub = l->p[2 * j], vb = l->p[2 * j + 1];
            if ((u >= ua && u <= ub) || (u >= ub && u <= ua)) {
                const float t = fabsf(ub - ua) < 1e-6f ? 0.5f : (u - ua) / (ub - ua);
                const float v = va + (vb - va) * t;
                lo = fminf(lo, v);
                hi = fmaxf(hi, v);
                if (fabsf(ub - ua) < 1e-6f) {
                    lo = fminf(lo, fminf(va, vb));
                    hi = fmaxf(hi, fmaxf(va, vb));
                }
            }
        }
        if (hi <= lo) {
            return false;
        }
        *v0 = lo;
        *v1 = hi;
        return true;
    }
    }
    return false;
}

static void flag_draw_impl(int c, float x, float y, float w, float h, float wave, float phase, bool flip)
{
    if (c < 0 || c >= g_country_count) {
        gfx_fill_rect((int)x, (int)y, (int)w, (int)h, K(70, 70, 80));
        gfx_text_c((int)(x + w / 2), (int)(y + h / 2 - 7), "?", 2, WHITE);
        return;
    }
    /* skip work for strips that can't touch the flag */
    if (y + h + wave + 2 < gfx_clip_y0() || y - wave - 2 >= gfx_clip_y1()) {
        return;
    }
    s_aspect = w / h;
    build(g_countries[c].code);
    const int sw = w >= 120.0f ? 4 : (w >= 48.0f ? 3 : 2);
    const int ns = (int)(w / sw + 0.5f);
    for (int j = 0; j < ns; j++) {
        const float u = (j + 0.5f) / ns;
        const float k = 0.25f + 0.75f * u;   /* the pole end moves least */
        const float dy = wave * k * sinf(phase - u * 6.0f);
        const int px = (int)x + (flip ? ns - 1 - j : j) * sw;   /* flip: pole on the right */
        for (int i = 0; i < s_n; i++) {
            float v0, v1;
            if (layer_span(&s_l[i], u, &v0, &v1)) {
                v0 = fmaxf(0.0f, v0);
                v1 = fminf(1.0f, v1);
                const int y0 = (int)(y + dy + v0 * h + 0.5f), y1 = (int)(y + dy + v1 * h + 0.5f);
                if (y1 > y0) {
                    gfx_fill_rect(px, y0, sw, y1 - y0, s_l[i].c);
                }
            }
        }
        if (wave > 0.5f) {
            /* folds: darker where the cloth turns away */
            const float sh = cosf(phase - u * 6.0f);
            if (sh < 0.0f) {
                gfx_fill_rect_alpha(px, (int)(y + dy), sw, (int)h, BLACK, (uint8_t)(-sh * 70.0f));
            }
        }
    }
}

const anthem_t *country_anthem(int c)
{
    return (c >= 0 && c < g_country_count) ? anthem_find(g_countries[c].code) : NULL;
}

void country_anthem_play(int c, float gain)
{
    const anthem_t *a = country_anthem(c);
    if (a) {
        audio_tune_play(a->mel, a->nmel, a->bas, a->nbas, gain);
    }
}

void flag_draw(int c, float x, float y, float w, float h, float wave, float phase)
{
    flag_draw_impl(c, x, y, w, h, wave, phase, false);
}

void flag_draw_flip(int c, float x, float y, float w, float h, float wave, float phase)
{
    flag_draw_impl(c, x, y, w, h, wave, phase, true);
}
