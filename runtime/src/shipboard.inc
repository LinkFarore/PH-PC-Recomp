/* Phantom Hourglass's shipyard board (included by single.c; the state is assist.c's assist_yard_view).
 *
 * The DS shows the shipwright's Customize across two screens: the ship in a gold frame on the top screen, and on the
 * touch screen the eight kinds of part, then the chosen kind's list three lines at a time with Attach under it. Here it
 * is one board, laid out as the playtest chose from three mockups (2026-12-20, mockup C, "slots"): the ship in the
 * middle in the game's frame, live (the game's own camera, turning to the kind chosen, the part tried on in place);
 * the eight kinds round it, each with the part it has on; under it the chosen kind's drawer, every part held with how
 * many, the one attached marked, the one tried on in the game's yellow. Every piece is the game's own (menuart.c reads
 * them from the player's ROM); the parts are the game's models (itemicons.c, "ship:"), the words its message files.
 * Layout in a 1280 x 720 design, fitted to the window (ledger_geo). */
static int g_sbd_pass;    /* 0: the board's still part (kept from frame to frame while nothing on it changes); 1: what moves */
static int g_sbd_whole;   /* (every part picture was there this time: else not kept, they are still coming) */
static const char *const k_sbd_model[8] = {"anc", "bow", "hul", "can", "dco", "pdl", "fnl", "brg"};
static const u8 k_sbd_slot[8] = {0, 1, 2, 3, 4, 7, 6, 5};   /* (the slots down the left, then down the right) */
#define SBD_PARCH 0xFFCEB573u   /* (the parchment behind the ship: the game's clear colour there) */

/* a piece at (x, y) of the design, s design units a piece pixel */
static void sbd_pic(const MenuPic *p, float x, float y, float s, float u, float ox, float oy, int a) {
    if (p) ROLE(R2D_UI, blit(p->px, p->w, p->h, 0, 0, p->w, p->h, ox + x * u, oy + y * u, p->w * s * u, p->h * s * u, a, 0, 0, 1));
}
/* a mirrored sheet of a piece's part: mx / my double it across / down with the copy flipped, so that tiled it has no
 * seams (the game's cloth and cork were drawn for one screen, not to repeat) */
typedef struct { u32 *px; int w, h; } SbdSheet;
static void sbd_sheet(SbdSheet *o, const MenuPic *p, int cx, int cy, int cw, int ch, int mx, int my) {
    if (o->px || !p || cw <= 0 || ch <= 0 || cx + cw > p->w || cy + ch > p->h) return;
    int W = cw * (mx ? 2 : 1), H = ch * (my ? 2 : 1);
    u32 *q = malloc((size_t)W * H * 4); if (!q) return;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        int sx = x < cw ? x : 2 * cw - 1 - x, sy = y < ch ? y : 2 * ch - 1 - y;
        q[y * W + x] = p->px[(cy + sy) * p->w + cx + sx];
    }
    o->px = q; o->w = W; o->h = H;
}
/* a sheet repeated over a box (design units), s design units a pixel */
static void sbd_tile(const SbdSheet *t, float x, float y, float w, float h, float s, float u, float ox, float oy, int a) {
    if (!t->px) return;
    float tw = t->w * s, th = t->h * s;
    for (float ty = y; ty < y + h - 0.01f; ty += th) for (float tx = x; tx < x + w - 0.01f; tx += tw) {
        float cw = tx + tw > x + w ? x + w - tx : tw, chh = ty + th > y + h ? y + h - ty : th;
        int scw = ceil_i(cw / s), sch = ceil_i(chh / s);
        if (scw > t->w) scw = t->w; if (sch > t->h) sch = t->h;
        ROLE(R2D_UI, blit(t->px, t->w, t->h, 0, 0, scw, sch, ox + tx * u - 0.25f, oy + ty * u - 0.25f, scw * s * u + 0.5f, sch * s * u + 0.5f, a, 0, 0, 1));
    }
}
/* a panel w x h (design units): the piece's corners b pixels square as they are, its edges and middle repeated
 * (mirrored) to fill; sh[5] its sheets (top, bottom, left, right, middle), made on first use */
static void sbd_box(const MenuPic *p, SbdSheet sh[5], int b, float x, float y, float w, float h, float s, float u, float ox, float oy, int a) {
    if (!p || p->w <= 2 * b || p->h <= 2 * b) return;
    int iw = p->w - 2 * b, ih = p->h - 2 * b;
    sbd_sheet(&sh[0], p, b, 0, iw, b, 1, 0); sbd_sheet(&sh[1], p, b, p->h - b, iw, b, 1, 0);
    sbd_sheet(&sh[2], p, 0, b, b, ih, 0, 1); sbd_sheet(&sh[3], p, p->w - b, b, b, ih, 0, 1);
    sbd_sheet(&sh[4], p, b, b, iw, ih, 1, 1);
    float bb = b * s;
    sbd_tile(&sh[4], x + bb, y + bb, w - 2 * bb, h - 2 * bb, s, u, ox, oy, a);
    sbd_tile(&sh[0], x + bb, y, w - 2 * bb, bb, s, u, ox, oy, a); sbd_tile(&sh[1], x + bb, y + h - bb, w - 2 * bb, bb, s, u, ox, oy, a);
    sbd_tile(&sh[2], x, y + bb, bb, h - 2 * bb, s, u, ox, oy, a); sbd_tile(&sh[3], x + w - bb, y + bb, bb, h - 2 * bb, s, u, ox, oy, a);
    int cx[4] = {0, p->w - b, 0, p->w - b}, cy[4] = {0, 0, p->h - b, p->h - b};
    float dx[4] = {x, x + w - bb, x, x + w - bb}, dy[4] = {y, y, y + h - bb, y + h - bb};
    for (int i = 0; i < 4; i++) ROLE(R2D_UI, blit(p->px, p->w, p->h, cx[i], cy[i], b, b, ox + dx[i] * u, oy + dy[i] * u, bb * u, bb * u, a, 0, 0, 1));
}
static SbdSheet g_sbd_cloth[5], g_sbd_strip[5], g_sbd_strip_sel[5], g_sbd_frame[5], g_sbd_cork;
/* the port's gold focus: corner brackets over a thin line (canvas pixels) */
static void sbd_ring(float x, float y, float w, float h, float u) {
    float t = 2 * u, c = 18 * u, k = 4 * u;
    fill(x, y, w, t, 0xFFFFD65Au, 150, 0); fill(x, y + h - t, w, t, 0xFFFFD65Au, 150, 0);
    fill(x, y, t, h, 0xFFFFD65Au, 150, 0); fill(x + w - t, y, t, h, 0xFFFFD65Au, 150, 0);
    fill(x - k * 0.5f, y - k * 0.5f, c, k, 0xFFFFD65Au, 256, 0); fill(x - k * 0.5f, y - k * 0.5f, k, c, 0xFFFFD65Au, 256, 0);
    fill(x + w - c + k * 0.5f, y - k * 0.5f, c, k, 0xFFFFD65Au, 256, 0); fill(x + w - k * 0.5f, y - k * 0.5f, k, c, 0xFFFFD65Au, 256, 0);
    fill(x - k * 0.5f, y + h - k * 0.5f, c, k, 0xFFFFD65Au, 256, 0); fill(x - k * 0.5f, y + h - c + k * 0.5f, k, c, 0xFFFFD65Au, 256, 0);
    fill(x + w - c + k * 0.5f, y + h - k * 0.5f, c, k, 0xFFFFD65Au, 256, 0); fill(x + w - k * 0.5f, y + h - c + k * 0.5f, k, c, 0xFFFFD65Au, 256, 0);
}
/* a part's picture: the game's display model of it (Ship/sp_<kind><NN>g: the part on a little stand) */
static const u32 *sbd_part(int k, int t, int size, int *n) {
    char nm[24]; snprintf(nm, sizeof nm, "ship:%s%02dg", k_sbd_model[k & 7], t + 1);
    const u32 *px = itemicon_get(nm, size, 0, 0.30f, 0, 0.86f);
    *n = px ? itemicon_size_of(px) : 0;
    if (!px && !itemicon_failed(nm, size)) g_sbd_whole = 0;   /* (coming: not kept; known to fail: kept without it, as the train boards) */
    return px;
}
/* the chosen part turning (the shop board's way: the sharp picture for the clock's angle as soon as the background
 * has it, else the nearest drawn, else drawn now) */
static const u32 *sbd_spin(int k, int t, int size, int *n) {
    enum { STEPS = 72 };
    char m[24]; snprintf(m, sizeof m, "ship:%s%02dg", k_sbd_model[k & 7], t + 1);
    int step = (int)((g_frames / 2) % STEPS);
    itemicon_spin_prefetch(m, size, STEPS, 0.30f, 0.98f, step + 3);
    const u32 *px = itemicon_spin_ready(m, size, step, STEPS, 0.30f, 0.98f, n);
    if (!px) px = itemicon_spin_near(m, size, step, STEPS, 0.30f, 0.98f, n);
    if (!px) px = itemicon_spin_now(m, size, step, STEPS, 0.30f, 0.98f, n);
    return px;
}
/* a part's name without its kind's word ("Gem Anchor" in the drawer is "Gem"; "Swim Ring" stays) */
static void sbd_short(char *o, int max, const char *name, const char *kind) {
    snprintf(o, (size_t)max, "%s", name);
    size_t kl = strlen(kind); if (!kl) return;
    for (char *q = o; *q; q++) {
        int same = 1;   /* (letter case aside) */
        for (size_t i = 0; i < kl && same; i++) { char a = q[i], b = kind[i]; if (a >= 'A' && a <= 'Z') a += 32; if (b >= 'A' && b <= 'Z') b += 32; same = a == b; }
        if ((q != o && q[-1] != ' ') || !same || (q[kl] && q[kl] != ' ')) continue;
        char *e = q + kl; if (*e == ' ') e++; else if (q != o && q[-1] == ' ') q--;
        memmove(q, e, strlen(e) + 1);
        if (!o[0]) snprintf(o, (size_t)max, "%s", name);
        return;
    }
}
/* a key hint: the device's buttons, then a word in white with a dark rim; returns its width (design units). click >= 0:
 * a click on it is that */
static float sbd_hint(float x, float y, float h, int g1, int g2, const char *word, int click, float u, float ox, float oy, int draw) {
    float hh = h * u, w = glyph_w(hh, g1) + (g2 >= 0 ? hh * 0.2f + glyph_w(hh, g2) : 0), px = h * 0.85f * u / 14.0f;
    float tw = text_width(word, px), tot = w + hh * 0.3f + tw;
    if (draw) {
        float cx = ox + x * u;
        cx += glyph(cx, oy + y * u, hh, g1, 256);
        if (g2 >= 0) { cx += hh * 0.2f; cx += glyph(cx, oy + y * u, hh, g2, 256); }
        text_rim(cx + hh * 0.3f, oy + y * u + (hh - 14 * px) * 0.5f - px, px, word, 0xFFFFFFFFu, 0xFF32240Eu, 256);
        if (click >= 0) hit(ox + x * u - 4 * u, oy + y * u - 4 * u, tot + 8 * u, hh + 8 * u, HUD_SHIP + click);
    }
    return tot / u;
}
/* the game's green digits after its little cross, right-aligned at x */
static void sbd_count(int n, float x, float y, float s, float u, float ox, float oy) {
    char t[4]; snprintf(t, sizeof t, "%d", n < 0 ? 0 : n > 99 ? 99 : n);
    const MenuPic *xm = menuart_ship(SA_TIMES), *d0 = menuart_ship(SA_DIGIT0);
    if (!xm || !d0) return;
    float step = (d0->w + 1) * s, w = xm->w * s + 2 * s + step * (float)strlen(t), cx = x - w;
    sbd_pic(xm, cx, y + (d0->h - xm->h) * s * 0.5f, s, u, ox, oy, 256); cx += xm->w * s + 2 * s;
    for (const char *q = t; *q; q++) {
        const MenuPic *d = menuart_ship(SA_DIGIT0 + (*q - '0'));
        if (d) sbd_pic(d, cx + (d0->w - d->w) * s * 0.5f, y, s, u, ox, oy, 256);
        cx += step;
    }
}
/* the ship in the frame: the game's own top screen, its 3D at the 3D's high resolution (wider than the DS's screen
 * when the 3D is drawn wide), the parchment where nothing is drawn */
static void sbd_ship(float x, float y, float w, float h, float u, float ox, float oy) {
    float X = ox + x * u, Y = oy + y * u, W = w * u, H = h * u;
    fill(X, Y, W, H, SBD_PARCH, 256, 0);
    int fresh = g_s3d_frame[0] != ~0ull && g_frames - g_s3d_frame[0] < 6;
    if (!fresh) return;
    int sw = g_s3d_w[0]; if (sw < 256) return;
    /* (as much of the wide 3D as the frame's shape takes, centred; the rest stays parchment) */
    int want = (int)(192.0f * w / h + 0.5f), cw = want < sw ? want : sw, cx0 = (sw - cw) / 2;
    float dw = H * cw / 192.0f, dx = X + (W - dw) * 0.5f;
    extern u16 g_3d_hd[2][192 * HD_SMAX][448 * HD_SMAX];
    extern int g_3d_hd_w[2], g_3d_hd_s[2], g_hd_back, g_hd_front; extern u64 g_hd_used;
    g_hd_used = g_frames; gpu3d_hd_need();
    int hb = g_3d_hd_s[g_hd_back] >= 2 ? g_hd_back : g_hd_front, S = g_3d_hd_s[hb];
    if (S >= 2 && g_3d_hd_w[hb] == sw * S) {
        int hw = cw * S, hh = 192 * S, x0 = cx0 * S;
        size_t n = (size_t)hw * hh;
        if (n > g_ocn) { free(g_ocbuf); g_ocbuf = malloc(n * 4); g_ocn = g_ocbuf ? n : 0; }
        if (g_ocbuf) {
            for (int yy = 0; yy < hh; yy++) {
                const u16 *r = &g_3d_hd[hb][yy][x0]; u32 *o = g_ocbuf + (size_t)yy * hw;
                for (int xx = 0; xx < hw; xx++) o[xx] = (r[xx] & 0x8000) ? rgb555(r[xx]) : SBD_PARCH;
            }
            blit(g_ocbuf, hw, hh, 0, 0, hw, hh, dx, Y, dw, H, 256, 0, 0, 0);
            return;
        }
    }
    blit(g_s3d[0], sw, 192, cx0, 0, cw, 192, dx, Y, dw, H, 256, 0, 0, 0);
}
static int sbd_held(const YardView *v, int k) { for (int t = 0; t < 9; t++) if (v->count[k][t] > 0) return 1; return 0; }
/* under the ship: how many of its eight parts are of one set (a pip each, coloured by set) */
static void sbd_matching(const YardView *v, float cx, float y, float u, float ox, float oy) {
    int cnt[9] = {0}, best = 0;
    for (int k = 0; k < 8; k++) if (sbd_held(v, k)) cnt[v->equipped[k] >= 0 && v->equipped[k] < 9 ? v->equipped[k] : 0]++;
    for (int t = 0; t < 9; t++) if (cnt[t] > best) best = cnt[t];
    static const u32 col[9] = {0xFFC89A62u, 0xFFF2EEE2u, 0xFF8E9CAAu, 0xFFB5AE9Eu, 0xFF7EAC6Au, 0xFFC0404Cu, 0xFF3FC0B0u, 0xFF5A72D8u, 0xFFF0CA40u};
    int ord[8], n = 0;
    for (int t = 0; t < 9; t++) for (int k = 0; k < 8; k++) if (v->equipped[k] == t && sbd_held(v, k)) ord[n++] = t;
    float tp = 22 * u / 14.0f, pip = 18, gap = 6;
    const char *t = "Matching parts"; char c[24]; snprintf(c, sizeof c, "%d of 8", best);
    float tw = text_width(t, tp) / u, cw = text_width(c, tp) / u, tot = tw + 16 + 8 * pip + 7 * gap + 16 + cw, x = cx - tot * 0.5f;
    text_rim(ox + x * u, oy + y * u - 14 * tp * 0.5f - tp, tp, t, 0xFFFAF4E6u, 0xFF32240Eu, 256);
    x += tw + 16;
    for (int i = 0; i < n; i++, x += pip + gap) {
        fill(ox + x * u, oy + (y - pip * 0.5f) * u, pip * u, pip * u, 0xFF2A1A08u, 256, pip * 0.5f * u);
        fill(ox + (x + 3) * u, oy + (y - pip * 0.5f + 3) * u, (pip - 6) * u, (pip - 6) * u, col[ord[i]], 256, (pip - 6) * 0.5f * u);
    }
    x += 16 - gap;
    text_rim(ox + x * u, oy + y * u - 14 * tp * 0.5f - tp, tp, c, best == 8 ? 0xFFFFE278u : 0xFFFAF4E6u, 0xFF32240Eu, 256);
}
/* one kind's slot: the cloth, the kind's tile with its silhouette, the part it has on, the kind's name and the part's
 * (a kind with no part held yet, as the cannon early on, as the DS shows it: its tile empty, nothing else) */
static void sbd_slot(const YardView *v, int k, float x, float y, float u, float ox, float oy) {
    float w = 256, h = 102;
    if (!g_sbd_pass) {
        sbd_box(menuart_ship(SA_CLOTH), g_sbd_cloth, 10, x, y, w, h, 2, u, ox, oy, 256);
        int held = sbd_held(v, k);
        const MenuPic *tl = menuart_ship(SA_TILE), *sl = held ? menuart_ship(SA_KIND0 + k) : NULL;
        float ts = 1.5f, tx = x + 12, ty = y + (h - 34 * ts) * 0.5f;
        if (tl) sbd_pic(tl, tx, ty, ts, u, ox, oy, 256);
        if (sl && tl) sbd_pic(sl, tx + (tl->w - sl->w) * ts * 0.5f, ty + (tl->h - sl->h) * ts * 0.5f, ts, u, ox, oy, 256);
        if (!held) return;
        int n = 0; float side = 76; const u32 *px = sbd_part(k, v->equipped[k], ceil_i(side * u), &n);
        if (px) ROLE(R2D_NONE, blit(px, n, n, 0, 0, n, n, ox + (x + 64) * u, oy + (y + (h - side) * 0.5f) * u, side * u, side * u, 256, 0, 0, 1));
        float kp = 17 * u / 14.0f, np = 20 * u / 14.0f;
        draw_text(ox + (x + 146) * u, oy + (y + 18) * u, kp, assist_yard_text(2, k, 0), 0xFF3C3C6Eu, 256);
        char ln[3][200]; int nl = wrap_lines(assist_yard_text(0, k, v->equipped[k]), np, 104 * u, ln, 2); if (nl < 0) nl = -nl;
        for (int i = 0; i < nl; i++) draw_text(ox + (x + 146) * u, oy + (y + 44 + i * 24) * u, np, ln[i], 0xFF1C2060u, 256);
        if (k == v->kind) sbd_ring(ox + (x - 4) * u, oy + (y - 4) * u, (w + 8) * u, (h + 8) * u, u);
        hit(ox + x * u, oy + y * u, w * u, h * u, HUD_SHIP + k);
    }
}
/* the drawer: every part of the chosen kind held, the one pointed at turning */
static void sbd_drawer(const YardView *v, float u, float ox, float oy) {
    float X = 24, Y = 516, W = 1232, H = 176;
    int k = v->kind, on = v->tried >= 0 ? v->tried : v->equipped[k];
    if (!g_sbd_pass) {
        sbd_box(menuart_ship(SA_CLOTH), g_sbd_cloth, 10, X, Y, W, H, 2, u, ox, oy, 256);
        /* the kind's name, then the part pointed at: its name and the game's description of it */
        float kp = 24 * u / 14.0f, np = 20 * u / 14.0f, dp = 18 * u / 14.0f;
        float x = X + 20, y = Y + 10;
        x += draw_text(ox + x * u, oy + y * u, kp, assist_yard_text(2, k, 0), 0xFF1C2060u, 256) / u + 26;
        if (v->cur >= 0) {
            x += draw_text(ox + x * u, oy + (y + 3) * u, np, assist_yard_text(0, k, v->cur), 0xFF46280Au, 256) / u + 16;
            char d[200]; snprintf(d, sizeof d, "%s", assist_yard_text(1, k, v->cur));
            for (char *q = d; *q; q++) if (*q == '\n') *q = ' ';
            float room = X + W - 20 - x, dp2 = dp;
            if (text_width(d, dp2) > room * u) dp2 *= room * u / text_width(d, dp2);
            draw_text(ox + x * u, oy + (y + 5) * u, dp2, d, 0xFF3C3C5Au, 256);
        }
    }
    int col = 0;
    for (int t = 0; t < 9; t++) {
        if (v->count[k][t] <= 0) continue;
        float x = X + 20 + col * 134, y = Y + 44, w = 124, h = 112; col++;
        int turning = t == v->cur;
        if (!g_sbd_pass) {
            const MenuPic *st = menuart_ship(t == on ? SA_STRIP_SEL : SA_STRIP);
            sbd_box(st, t == on ? g_sbd_strip_sel : g_sbd_strip, 5, x, y, w, h, 2, u, ox, oy, 256);
            char sn[64]; sbd_short(sn, sizeof sn, assist_yard_text(0, k, t), assist_yard_text(2, k, 0));
            float sp = 17 * u / 14.0f; if (text_width(sn, sp) > (w - 12) * u) sp *= (w - 12) * u / text_width(sn, sp);
            draw_text(ox + (x + w * 0.5f) * u - text_width(sn, sp) * 0.5f, oy + (y + h - 26) * u, sp, sn, 0xFF1C2060u, 256);
            if (turning) sbd_ring(ox + (x - 4) * u, oy + (y - 4) * u, (w + 8) * u, (h + 8) * u, u);
            hit(ox + x * u, oy + y * u, w * u, h * u, HUD_SHIP + 10 + t);
        }
        if (g_sbd_pass != turning) continue;
        /* the part (the one pointed at turning, drawn each frame over the kept board), then its count and mark over it */
        int n = 0; float side = 76, sp = 96; const u32 *px = turning ? sbd_spin(k, t, ceil_i(sp * u), &n) : NULL;
        if (px) side = sp;   /* (a turning picture is framed on the part's whole sweep: drawn a little larger) */
        else px = sbd_part(k, t, ceil_i(side * u), &n);
        if (px) ROLE(R2D_NONE, blit(px, n, n, 0, 0, n, n, ox + (x + (w - side) * 0.5f) * u, oy + (y + 48 - side * 0.5f) * u, side * u, side * u, 256, 0, 0, 1));
        sbd_count(v->count[k][t], x + w - 8, y + 8, 2, u, ox, oy);
        if (t == v->equipped[k]) sbd_pic(menuart_ship(SA_ONSHIP), x + 6, y + 6, 2, u, ox, oy, 256);
    }
}
static void sbd_board(const YardView *v, float u, float ox, float oy) {
    /* the cork board over the whole window, a little darker */
    {   const MenuPic *ck = menuart_ship(SA_CORK);
        if (ck) { sbd_sheet(&g_sbd_cork, ck, 0, 0, ck->w, ck->h, 1, 1); sbd_tile(&g_sbd_cork, -ox / u, -oy / u, g_cw / u, g_ch / u, 2, u, ox, oy, 256); }
        fill(0, 0, (float)g_cw, (float)g_ch, 0xFF281808u, 64, 0);
    }
    /* the gold frame round the ship (the ship itself goes in each frame) */
    sbd_box(menuart_ship(SA_FRAME), g_sbd_frame, 12, 300, 30, 680, 440, 2, u, ox, oy, 256);
    sbd_matching(v, 640, 494, u, ox, oy);
    for (int i = 0; i < 8; i++) sbd_slot(v, k_sbd_slot[i], i < 4 ? 24 : 1000, 30 + (i & 3) * 112, u, ox, oy);
    sbd_drawer(v, u, ox, oy);
    /* what the keys do (Action and Roll take a click) */
    {   int k = v->kind, tried = v->tried >= 0 ? v->tried : v->equipped[k];
        const char *a = v->cur == tried && v->cur != v->equipped[k] ? "Attach" : v->cur == v->equipped[k] && tried == v->cur ? "On your ship" : "Try on";
        const char *b = v->tried >= 0 ? "Put back" : "Back";
        float h = 26, y = 694, gap = 30, w = 0;
        w += sbd_hint(0, 0, h, G_STICK, -1, "Part", -1, u, ox, oy, 0) + gap;
        w += sbd_hint(0, 0, h, G_LB, G_ITEM, "Kind", -1, u, ox, oy, 0) + gap;
        w += sbd_hint(0, 0, h, G_ACTION, -1, a, 20, u, ox, oy, 0) + gap;
        w += sbd_hint(0, 0, h, G_ROLL, -1, b, 21, u, ox, oy, 0);
        float x = 640 - w * 0.5f;
        x += sbd_hint(x, y, h, G_STICK, -1, "Part", -1, u, ox, oy, 1) + gap;
        x += sbd_hint(x, y, h, G_LB, G_ITEM, "Kind", -1, u, ox, oy, 1) + gap;
        x += sbd_hint(x, y, h, G_ACTION, -1, a, 20, u, ox, oy, 1) + gap;
        sbd_hint(x, y, h, G_ROLL, -1, b, 21, u, ox, oy, 1);
    }
}
/* The board is kept from frame to frame while nothing on it changes (the train boards' way, canvas_restore): drawn
 * whole once, then each frame only the ship and the turning part are drawn again, and the clicks made again. */
static u32 sbd_key(const YardView *v) {
    YardView c = *v; c.busy = 0;   /* (the port at work changes nothing drawn) */
    u32 h = 2166136261u; const u8 *b = (const u8 *)&c;
    for (size_t i = 0; i < sizeof c; i++) h = (h ^ b[i]) * 16777619u;
#define K(x) h = (h ^ (u32)(x)) * 16777619u
    K(g_cw); K(g_ch); K(dialogue_scheme()); K(keybind_generation()); K(padbind_generation());
#undef K
    return h;
}
static int ship_keep_ok(const YardView *v) {
    return g_skeep.valid && g_skeep.px && g_skeep.key == sbd_key(v) && !getenv("PH_LEDGERFULL");
}
static void place_shipboard(const YardView *v, int kept) {
    g_ctx_name = "shipyard board";
    LedgerGeo G = ledger_geo();
    if (!kept) {
        for (int i = 0; i < g_cw * g_ch; i++) g_canvas[i] = 0xFF101014u;
        touched(0, 0, g_cw, g_ch);
        int h0 = g_nhit; g_sbd_pass = 0; g_sbd_whole = 1;
        sbd_board(v, G.u, G.ox, G.oy);
        size_t n = (size_t)g_cw * g_ch;
        if (n > g_skeep.cap) { free(g_skeep.px); g_skeep.px = malloc(n * 4); g_skeep.cap = g_skeep.px ? n : 0; }
        g_skeep.valid = 0;
        if (g_skeep.px && g_sbd_whole) {
            memcpy(g_skeep.px, g_canvas, n * 4);
            g_skeep.key = sbd_key(v); g_skeep.valid = 1; g_canvas_kept = 1;
            g_skeep.nhit = g_nhit - h0; memcpy(g_skeep.hit, &g_hit[h0], sizeof(HudHit) * (size_t)g_skeep.nhit);
        }
    } else for (int i = 0; i < g_skeep.nhit && g_nhit < 24; i++) g_hit[g_nhit++] = g_skeep.hit[i];
    g_sbd_pass = 1;
    sbd_ship(300 + 18, 30 + 18, 680 - 36, 440 - 36, G.u, G.ox, G.oy);
    sbd_drawer(v, G.u, G.ox, G.oy);
    g_sbd_pass = 0;
}
