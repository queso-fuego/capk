/* Box drawing, blocks and braille: see glyphs.h. */
#include "glyphs.h"

/* U+2500 to U+257F: the lines from the middle up, right, down and left: 0 none, 1 thin, 2 thick, 3 double */
#define L(u, r, d, l) (u | r << 2 | d << 4 | l << 6)
static const uint8_t arms[128] = {
    L(0,1,0,1), L(0,2,0,2), L(1,0,1,0), L(2,0,2,0), L(0,1,0,1), L(0,2,0,2), L(1,0,1,0), L(2,0,2,0),
    L(0,1,0,1), L(0,2,0,2), L(1,0,1,0), L(2,0,2,0), L(0,1,1,0), L(0,2,1,0), L(0,1,2,0), L(0,2,2,0),
    L(0,0,1,1), L(0,0,1,2), L(0,0,2,1), L(0,0,2,2), L(1,1,0,0), L(1,2,0,0), L(2,1,0,0), L(2,2,0,0),
    L(1,0,0,1), L(1,0,0,2), L(2,0,0,1), L(2,0,0,2), L(1,1,1,0), L(1,2,1,0), L(2,1,1,0), L(1,1,2,0),
    L(2,1,2,0), L(2,2,1,0), L(1,2,2,0), L(2,2,2,0), L(1,0,1,1), L(1,0,1,2), L(2,0,1,1), L(1,0,2,1),
    L(2,0,2,1), L(2,0,1,2), L(1,0,2,2), L(2,0,2,2), L(0,1,1,1), L(0,1,1,2), L(0,2,1,1), L(0,2,1,2),
    L(0,1,2,1), L(0,1,2,2), L(0,2,2,1), L(0,2,2,2), L(1,1,0,1), L(1,1,0,2), L(1,2,0,1), L(1,2,0,2),
    L(2,1,0,1), L(2,1,0,2), L(2,2,0,1), L(2,2,0,2), L(1,1,1,1), L(1,1,1,2), L(1,2,1,1), L(1,2,1,2),
    L(2,1,1,1), L(1,1,2,1), L(2,1,2,1), L(2,1,1,2), L(2,2,1,1), L(1,1,2,2), L(1,2,2,1), L(2,2,1,2),
    L(1,2,2,2), L(2,1,2,2), L(2,2,2,1), L(2,2,2,2), L(0,1,0,1), L(0,2,0,2), L(1,0,1,0), L(2,0,2,0),
    L(0,3,0,3), L(3,0,3,0), L(0,3,1,0), L(0,1,3,0), L(0,3,3,0), L(0,0,1,3), L(0,0,3,1), L(0,0,3,3),
    L(1,3,0,0), L(3,1,0,0), L(3,3,0,0), L(1,0,0,3), L(3,0,0,1), L(3,0,0,3), L(1,3,1,0), L(3,1,3,0),
    L(3,3,3,0), L(1,0,1,3), L(3,0,3,1), L(3,0,3,3), L(0,3,1,3), L(0,1,3,1), L(0,3,3,3), L(1,3,0,3),
    L(3,1,0,1), L(3,3,0,3), L(1,3,1,3), L(3,1,3,1), L(3,3,3,3), L(0,1,1,0), L(0,0,1,1), L(1,0,0,1),
    L(1,1,0,0), 0, 0, 0, L(0,0,0,1), L(1,0,0,0), L(0,1,0,0), L(0,0,1,0), L(0,0,0,2), L(2,0,0,0),
    L(0,2,0,0), L(0,0,2,0), L(0,2,0,1), L(1,0,2,0), L(0,1,0,2), L(2,0,1,0),
};

int glyph_draws(unsigned cp) { return (cp >= 0x2500 && cp < 0x25a0) || (cp >= 0x2800 && cp < 0x2900); }

static void lines(capk_canvas *c, capk_box b, unsigned cp, uint32_t ink)
{
    int t = b.w / 8 > 1 ? b.w / 8 : 1, mx = b.x + b.w / 2, my = b.y + b.h / 2;
    if (cp >= 0x2571 && cp <= 0x2573) {
        if (cp != 0x2572) capk_line(c, b.x, b.y + b.h - 1, b.x + b.w - 1, b.y, t, ink);
        if (cp != 0x2571) capk_line(c, b.x, b.y, b.x + b.w - 1, b.y + b.h - 1, t, ink);
        return;
    }
    int a = arms[cp - 0x2500], kind[4], apart = t + (t + 1) / 2, h = t / 2;     /* apart: a double one's lines, from the middle */
    for (int i = 0; i < 4; i++) kind[i] = a >> 2 * i & 3;
    for (int i = 0; i < 4; i++) {
        if (!kind[i]) continue;
        int two = kind[i] == 3, wide = kind[i] == 2 ? 2 * t + 1 : t;
        for (int side = two ? -1 : 0; side <= two; side += 2) {
            /* over: how far it goes on over the middle, to end at the edge of the lines across it. Lines that
               are double all along one side, it does not cross: a double cross is open inside. */
            int less = kind[i & 1 ? 0 : 3], more = kind[i & 1 ? 2 : 1];         /* those across, up or left, and down or right */
            int beside = side < 0 ? less : more, over = 0;
            if (less == 2 || more == 2) over = (2 * t + 1) / 2 - h;
            if (two && beside == 3) over = -apart;
            else if (two && (less == 3 || more == 3)) over = apart;
            else if (!two && !kind[i ^ 2]) over = less == 3 && more == 3 ? -apart : less == 3 || more == 3 ? apart : over;
            int off = side * apart - wide / 2, lo = -h - over, hi = t - h + over;
            if (over > 0 && over != apart) hi++;        /* a thick line is one wider on that side */
            if (i == 0) capk_rect(c, mx + off, b.y, wide, my + hi - b.y, ink);
            if (i == 1) capk_rect(c, mx + lo, my + off, b.x + b.w - mx - lo, wide, ink);
            if (i == 2) capk_rect(c, mx + off, my + lo, wide, b.y + b.h - my - lo, ink);
            if (i == 3) capk_rect(c, b.x, my + off, mx + hi - b.x, wide, ink);
        }
    }
}

static uint32_t mix(uint32_t a, uint32_t b, int of4)            /* of4 quarters of a */
{
    uint32_t out = 0xff000000u;
    for (int s = 0; s < 24; s += 8) out |= ((a >> s & 255) * (uint32_t)of4 + (b >> s & 255) * (uint32_t)(4 - of4)) / 4 << s;
    return out;
}

static void block(capk_canvas *c, capk_box b, unsigned cp, uint32_t ink, uint32_t paper)
{
    int hw = b.w / 2, hh = b.h / 2, n = (int)cp - 0x2580;
    if (n == 0) capk_rect(c, b.x, b.y, b.w, hh, ink);
    else if (n <= 8) { int h = b.h * n / 8; capk_rect(c, b.x, b.y + b.h - h, b.w, h, ink); }
    else if (n < 16) capk_rect(c, b.x, b.y, b.w * (16 - n) / 8, b.h, ink);
    else if (n == 16) capk_rect(c, b.x + hw, b.y, b.w - hw, b.h, ink);
    else if (n < 20) capk_rect(c, b.x, b.y, b.w, b.h, mix(ink, paper, n - 16));
    else if (n == 20) capk_rect(c, b.x, b.y, b.w, b.h / 8, ink);
    else if (n == 21) capk_rect(c, b.x + b.w - b.w / 8, b.y, b.w / 8, b.h, ink);
    else {
        static const uint8_t quarters[] = { 4, 8, 1, 13, 9, 7, 11, 2, 6, 14 };          /* 1 2 over 4 8 */
        int q = quarters[n - 22];
        if (q & 1) capk_rect(c, b.x, b.y, hw, hh, ink);
        if (q & 2) capk_rect(c, b.x + hw, b.y, b.w - hw, hh, ink);
        if (q & 4) capk_rect(c, b.x, b.y + hh, hw, b.h - hh, ink);
        if (q & 8) capk_rect(c, b.x + hw, b.y + hh, b.w - hw, b.h - hh, ink);
    }
}

void glyph_draw(capk_canvas *c, capk_box b, unsigned cp, uint32_t ink, uint32_t paper)
{
    if (cp < 0x2580) lines(c, b, cp, ink);
    else if (cp < 0x25a0) block(c, b, cp, ink, paper);
    else {
        static const uint8_t col[] = { 0, 0, 0, 1, 1, 1, 0, 1 }, row[] = { 0, 1, 2, 0, 1, 2, 3, 3 };
        int d = b.w / 4 > 1 ? b.w / 4 : 1;
        for (int i = 0; i < 8; i++)
            if (cp >> i & 1) capk_rect(c, b.x + b.w * (1 + 2 * col[i]) / 4 - d / 2, b.y + b.h * (1 + 2 * row[i]) / 8 - d / 2, d, d, ink);
    }
}
