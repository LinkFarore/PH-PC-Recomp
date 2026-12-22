/* Spirit Tracks' train boards (included by single.c; the state is assist_st.c's assist_train_view).
 *
 * The DS shows Alfonzo's Arrange Cars and Linebeck's Purchase Car across two screens: the train (or the chosen car) on
 * the top screen with the speaker's words, the kinds, the list and the buttons on the touch screen, a page at a time.
 * Here each is one board, laid out as the playtest chose from four mockups (2026-12-20):
 *   A, Alfonzo's: the whole train on the Collection's parchment with the chosen kind glowing, a card with the chosen
 *     car's name and description, the four kinds in a row, and every style of that kind on the Collection's tray (the
 *     ones not owned as silhouettes); choosing a style puts it on the train at once, as the game does; OK asks "Is this
 *     good?" there.
 *   B, Linebeck's: the Trading Post's wall and red window with the chosen car turning in it (a silhouette until bought,
 *     as on the DS), Linebeck's words on a card under it, the price with the treasures held and needed in the game's
 *     own panel and digits, Buy and Quit; the kinds as tabs over the list of cars with its scroll bar.
 * Every piece is the game's own (menuart.c reads them from the player's ROM); the cars are the game's models
 * (itemicons.c). Layout in a 1280 x 720 design, fitted to the window (ledger_geo). */
static int g_tb_whole;   /* (everything drawn in full this time: else a picture is still coming, see train_keep_ok) */
static int g_tb_pass;   /* 0: the board's still part (kept from frame to frame while nothing on it changes); 1: what moves */
static const char *const k_tb_kind[4] = {"Engine", "Cannon", "Passenger Car", "Freight Car"};
static const char *const k_tb_model[4] = {"loco", "cann", "pass", "flat"};
static const char *const k_tb_sty[8] = {"lord", "wood", "iron", "bone", "euro", "fest", "cute", "gold"};
/* a piece at (x, y) of the design, s design units a piece pixel; its part cx, cy, cw, ch (cw 0: all of it) */
static void tb_pic(const MenuPic *p, int cx, int cy, int cw, int ch, float x, float y, float s, float u, float ox, float oy, int a) {
    if (!p) return;
    if (!cw) { cw = p->w - cx; ch = p->h - cy; }
    if (cx < 0 || cy < 0 || cx + cw > p->w || cy + ch > p->h) return;   /* (a crop past the piece: never read outside it) */
    ROLE(R2D_UI, blit(p->px, p->w, p->h, cx, cy, cw, ch, ox + x * u, oy + y * u, cw * s * u, ch * s * u, a, 0, 0, 1));
}
/* a piece stretched to w x h (design units), its b pixels of border kept on every side */
static void tb_nine(const MenuPic *p, float x, float y, float w, float h, float s, int b, float u, float ox, float oy, int a) {
    if (!p) return;
    float bb = b * s;
    float xs[3] = {x, x + bb, x + w - bb}, ws[3] = {bb, w - 2 * bb, bb};
    float ys[3] = {y, y + bb, y + h - bb}, hs[3] = {bb, h - 2 * bb, bb};
    int sx[3] = {0, b, p->w - b}, sw[3] = {b, p->w - 2 * b, b};
    int sy[3] = {0, b, p->h - b}, sh[3] = {b, p->h - 2 * b, b};
    for (int j = 0; j < 3; j++) for (int i = 0; i < 3; i++) {
        if (ws[i] <= 0 || hs[j] <= 0 || sw[i] <= 0 || sh[j] <= 0) continue;
        float o = (i == 1 || j == 1) ? 0.5f : 0;   /* (the middles overlap by half a pixel: no seams) */
        ROLE(R2D_UI, blit(p->px, p->w, p->h, sx[i], sy[j], sw[i], sh[j], ox + xs[i] * u - o, oy + ys[j] * u - o, ws[i] * u + 2 * o, hs[j] * u + 2 * o, a, 0, 0, 1));
    }
}
/* a piece's rows cy..cy+ch repeated over a box (design units), s design units a pixel */
static void tb_tile(const MenuPic *p, int cy, int ch, float x, float y, float w, float h, float s, float u, float ox, float oy, int a) {
    if (!p) return;
    float tw = p->w * s, th = ch * s;
    for (float ty = y; ty < y + h; ty += th) for (float tx = x; tx < x + w; tx += tw) {
        float cw = tx + tw > x + w ? x + w - tx : tw, chh = ty + th > y + h ? y + h - ty : th;
        int scw = ceil_i(cw / s), sch = ceil_i(chh / s);
        if (scw > p->w) scw = p->w; if (sch > ch) sch = ch;
        ROLE(R2D_UI, blit(p->px, p->w, p->h, 0, cy, scw, sch, ox + tx * u, oy + ty * u, scw * s * u, sch * s * u, a, 0, 0, 1));
    }
}
/* the port's gold focus: corner brackets over a thin line (canvas pixels) */
static void tb_ring(float x, float y, float w, float h, float u) {
    float t = 2 * u, c = 18 * u, k = 4 * u;
    fill(x, y, w, t, 0xFFFFD65Au, 150, 0); fill(x, y + h - t, w, t, 0xFFFFD65Au, 150, 0);
    fill(x, y, t, h, 0xFFFFD65Au, 150, 0); fill(x + w - t, y, t, h, 0xFFFFD65Au, 150, 0);
    fill(x - k * 0.5f, y - k * 0.5f, c, k, 0xFFFFD65Au, 256, 0); fill(x - k * 0.5f, y - k * 0.5f, k, c, 0xFFFFD65Au, 256, 0);
    fill(x + w - c + k * 0.5f, y - k * 0.5f, c, k, 0xFFFFD65Au, 256, 0); fill(x + w - k * 0.5f, y - k * 0.5f, k, c, 0xFFFFD65Au, 256, 0);
    fill(x - k * 0.5f, y + h - k * 0.5f, c, k, 0xFFFFD65Au, 256, 0); fill(x - k * 0.5f, y + h - c + k * 0.5f, k, c, 0xFFFFD65Au, 256, 0);
    fill(x + w - c + k * 0.5f, y + h - k * 0.5f, c, k, 0xFFFFD65Au, 256, 0); fill(x + w - k * 0.5f, y + h - c + k * 0.5f, k, c, 0xFFFFD65Au, 256, 0);
}
/* the lined card (the Collection's description card: its top, as many ruled rows as wanted, its foot), w design units
 * wide; returns its height. Row i's line at y + (14 + 9 + 18 i) * 2 */
static float tb_card(float x, float y, float w, int rows, float u, float ox, float oy, int a) {
    const MenuPic *p = menuart_train(TA_CARD);
    if (!p) return 0;
    float s = 2, yy = y;
    /* (each band stretched across, its 10 px ends kept) */
    struct { int cy, ch; } band[3] = {{0, 14}, {14, 18}, {46, 18}};
    for (int r = 0; r < rows + 2; r++) {
        int b = r == 0 ? 0 : r == rows + 1 ? 2 : 1;
        int cy = band[b].cy, ch = band[b].ch; float h = ch * s;
        ROLE(R2D_UI, blit(p->px, p->w, p->h, 0, cy, 10, ch, ox + x * u, oy + yy * u, 10 * s * u, h * u, a, 0, 0, 1));
        ROLE(R2D_UI, blit(p->px, p->w, p->h, 10, cy, p->w - 20, ch, ox + (x + 10 * s) * u - 0.5f, oy + yy * u, (w - 20 * s) * u + 1, h * u, a, 0, 0, 1));
        ROLE(R2D_UI, blit(p->px, p->w, p->h, p->w - 10, cy, 10, ch, ox + (x + w - 10 * s) * u, oy + yy * u, 10 * s * u, h * u, a, 0, 0, 1));
        yy += h;
    }
    return yy - y;
}
static float tb_line_y(int i) { return (14 + 9 + 18 * i) * 2.0f; }
/* the game's digits (the payment panel's: white, or orange for too few), right-aligned at x when right, else from x */
static float tb_digits(int n, int orange, float x, float y, float s, int right, float u, float ox, float oy, int a) {
    char t[8]; snprintf(t, sizeof t, "%d", n < 0 ? 0 : n > 99 ? 99 : n);
    const MenuPic *d0 = menuart_train(TA_DIGIT0);
    if (!d0) return 0;
    float step = (d0->w - 2) * s, w = step * (float)strlen(t) + 2 * s, cx = right ? x - w : x;
    for (const char *q = t; *q; q++) { tb_pic(menuart_train((orange ? TA_DIGITO0 : TA_DIGIT0) + (*q - '0')), 0, 0, 0, 0, cx, y, s, u, ox, oy, a); cx += step; }
    return w;
}
/* a key hint: the device's buttons, then a word in white with a dark rim; returns its width (design units). click >= 0:
 * a click on it is that */
static float tb_hint(float x, float y, float h, int g1, int g2, const char *word, int click, float u, float ox, float oy, int draw) {
    float hh = h * u, w = glyph_w(hh, g1) + (g2 >= 0 ? hh * 0.2f + glyph_w(hh, g2) : 0), px = h * 0.85f * u / 14.0f;
    float tw = text_width(word, px), tot = w + hh * 0.3f + tw;
    if (draw) {
        float cx = ox + x * u;
        cx += glyph(cx, oy + y * u, hh, g1, 256);
        if (g2 >= 0) { cx += hh * 0.2f; cx += glyph(cx, oy + y * u, hh, g2, 256); }
        text_rim(cx + hh * 0.3f, oy + y * u + (hh - 14 * px) * 0.5f - px, px, word, 0xFFFFFFFFu, 0xFF1E1206u, 256);
        if (click >= 0) hit(ox + x * u - 4 * u, oy + y * u - 4 * u, tot + 8 * u, hh + 8 * u, HUD_TRAIN + click);
    }
    return tot / u;
}
/* a car's still picture (the list's and the tray's): owned in colour, else the silhouette in the colour given. Drawn in
 * the background (2026-12-21, playtest: the boards stuttered, 5-20 ms a picture on the main thread, 8 for a new kind):
 * NULL until it is there; the board is drawn again with it once it comes (train_keep_ok). */
static void tb_car_name(char *nm, size_t n, int k, int s, int owned, u32 silrgb) {
    if (owned) snprintf(nm, n, "train:%s_%s", k_tb_model[k], k_tb_sty[s]);
    else snprintf(nm, n, "train:%s_%s~%06x", k_tb_model[k], k_tb_sty[s], silrgb & 0xFFFFFF);
}
static const u32 *tb_car(int k, int s, int owned, u32 silrgb, int size, int *n) {
    char nm[32]; tb_car_name(nm, sizeof nm, k, s, owned, silrgb);
    const u32 *px = itemicon_get_ready(nm, size, 0.95f, 0.30f, 0, 0.9f);
    if (!px && !itemicon_failed(nm, size)) g_tb_whole = 0;   /* (coming: not kept; known to fail: kept without it) */
    *n = px ? itemicon_size_of(px) : 0;
    return px;
}
/* every car the board may show next (the other kinds' styles), asked for ahead: the kind on show first */
static void tb_car_ahead(const TrainView *v, u32 silrgb, int size) {
    for (int kk = 0; kk < 4; kk++) {
        int k = (v->part + kk) & 3;
        for (int s = 0; s < 8; s++) {
            char nm[32]; tb_car_name(nm, sizeof nm, k, s, v->owned >> (s * 4 + k) & 1, silrgb);
            itemicon_prefetch(nm, size, 0.95f, 0.30f, 0, 0.9f);
        }
    }
}
/* a car turning (the chosen one): the sharp picture for the clock's angle as soon as the background has it, else the
 * nearest drawn, else drawn now (the shop board's way) */
static const u32 *tb_spin(const char *mdl, int size, int *n) {
    enum { STEPS = 72 };
    int step = (int)((g_frames / 2) % STEPS);
    itemicon_spin_prefetch(mdl, size, STEPS, 0.30f, 0.86f, step + 3);
    const u32 *px = itemicon_spin_ready(mdl, size, step, STEPS, 0.30f, 0.86f, n);
    if (!px) px = itemicon_spin_near(mdl, size, step, STEPS, 0.30f, 0.86f, n);
    return px;   /* (none drawn yet: NULL, the caller shows the still picture; drawing one here took up to ~120 ms) */
}
/* a paragraph wrapped into a width; returns the lines drawn */
static int tb_para(float x, float y, float maxw, float lh, float px, const char *t, u32 col, int maxl, float u, float ox, float oy, int a) {
    char ln[8][200]; char tmp[600]; snprintf(tmp, sizeof tmp, "%s", t);
    for (char *q = tmp; *q; q++) if (*q == '\n') *q = ' ';
    int n = wrap_lines(tmp, px, maxw * u, ln, maxl < 8 ? maxl : 8); if (n < 0) n = -n;
    for (int i = 0; i < n; i++) draw_text(ox + x * u, oy + (y + i * lh) * u - 14 * px + px * 2, px, ln[i], col, a);
    return n;
}
/* the two answers of a question (the game's Selection bars: purple for the first, green for the second), centred under
 * (cx, y) */
static void tb_answers(const TrainView *v, float cx, float y, float maxw, float u, float ox, float oy) {
    const MenuPic *q = menuart_train(TA_QUIT), *o = menuart_train(TA_OK);
    if (!q || !o) return;
    float gap = 20, sc = 2;
    if (q->w * sc * 2 + gap > maxw) sc = (maxw - gap) / (q->w * 2.0f);
    float bw = q->w * sc, bh = q->h * sc;
    for (int i = 0; i < 2; i++) {
        float x = cx - bw - gap * 0.5f + i * (bw + gap);
        tb_pic(i ? o : q, 0, 0, 0, 0, x, y, sc, u, ox, oy, 256);
        float px = 12 * sc * u / 14.0f;
        text_in(ox + x * u, oy + y * u, bw * u, bh * u, px, v->ask[i], 0xFFFFFFFFu, i ? 0xFF1E4A10u : 0xFF3A0E50u, 1, 256);
        if (v->btn == i) tb_ring(ox + (x - 6) * u, oy + (y - 6) * u, (bw + 12) * u, (bh + 12) * u, u);
        hit(ox + x * u, oy + y * u, bw * u, bh * u, HUD_TRAIN + 22 + i);
    }
}

static void tb_alf_tray(const TrainView *v, float u, float ox, float oy);
/* A: Alfonzo's Arrange Cars */
static void tb_alfonzo(const TrainView *v, float u, float ox, float oy) {
    const MenuPic *bg = menuart_train(TA_BG_TRI);
    if (bg) tb_tile(bg, 0, bg->h, -ox / u, -oy / u, g_cw / u, g_ch / u, 2, u, ox, oy, 256);   /* (the whole window) */
    /* the plate and its title */
    tb_pic(menuart_train(TA_PLATE), 0, 0, 0, 0, 24, 12, 2, u, ox, oy, 256);
    { float px = 30 * u / 14.0f; text_rim(ox + 136 * u, oy + 61 * u - 14 * px * 0.5f - px, px, v->title, 0xFFFFF6DCu, 0xFF46220Au, 256); }
    /* what the keys do (top right; OK and Back take a click) */
    {   float h = 26, x = 1256, w;
        w = tb_hint(0, 0, h, G_ROLL, -1, "Back", -1, u, ox, oy, 0); x -= w; tb_hint(x, 40, h, G_ROLL, -1, "Back", 21, u, ox, oy, 1); x -= 26;
        w = tb_hint(0, 0, h, G_ACTION, -1, v->ok, -1, u, ox, oy, 0); x -= w; tb_hint(x, 40, h, G_ACTION, -1, v->ok, 20, u, ox, oy, 1); x -= 26;
        w = tb_hint(0, 0, h, G_STICK, -1, "Style", -1, u, ox, oy, 0); x -= w; tb_hint(x, 40, h, G_STICK, -1, "Style", -1, u, ox, oy, 1); x -= 26;
        w = tb_hint(0, 0, h, G_LB, G_ITEM, "Part", -1, u, ox, oy, 0); x -= w; tb_hint(x, 40, h, G_LB, G_ITEM, "Part", -1, u, ox, oy, 1);
    }
    /* the stage: the train on the parchment, the kind chosen glowing */
    const MenuPic *par = menuart_train(TA_PARCH);
    tb_nine(par, 24, 108, 800, 320, 2, 14, u, ox, oy, 256);
    {   int tw = ceil_i(900 * u), th = ceil_i(300 * u); itemicon_train_size(&tw, &th);
        int ready = 0; const u32 *px = itemicon_train(v->equipped, 0, v->part, tw, th, 1.15f, 0.30f, &ready);
        if (!ready) g_tb_whole = 0;   /* (the last train shown until this one is drawn: not kept) */
        /* (the picture's middle 80 %: every train lies well inside its fixed frame) */
        float dw = 760 * u, dh = dw * th / (tw * 0.8f);
        if (px) ROLE(R2D_NONE, blit(px, tw, th, (int)(tw * 0.1f), 0, (int)(tw * 0.8f), th, ox + (24 + 400) * u - dw * 0.5f, oy + (108 + 160) * u - dh * 0.5f + 6 * u, dw, dh, 256, 0, 0, 1));
    }
    /* the card: the chosen car */
    {   float cx = 840, cy = 108, cw = 416;
        tb_card(cx, cy, cw, 6, u, ox, oy, 256);
        if (v->page == 2) {   /* "Is this good?" */
            float px = 26 * u / 14.0f;
            tb_para(cx + 22, cy + tb_line_y(1) - 4, cw - 44, 36, px, v->say, 0xFF46220Au, 4, u, ox, oy, 256);
            tb_answers(v, cx + cw * 0.5f, cy + tb_line_y(4) - 14, cw - 28, u, ox, oy);
        } else {
            int own = v->owned >> (v->cur * 4 + v->part) & 1;
            char up[32]; snprintf(up, sizeof up, "%s", k_tb_kind[v->part]); for (char *q = up; *q; q++) if (*q >= 'a' && *q <= 'z') *q -= 32;
            draw_text(ox + (cx + 22) * u, oy + (cy + 16) * u, 18 * u / 14.0f, up, 0xFF966028u, 256);
            float np = 30 * u / 14.0f;
            draw_text(ox + (cx + 22) * u, oy + (cy + tb_line_y(1) - 4) * u - 14 * np + np * 2, np, v->name[v->cur], 0xFF46220Au, 256);
            if (own) {
                tb_para(cx + 24, cy + tb_line_y(2) - 5, cw - 44, 36, 22 * u / 14.0f, v->desc, 0xFF50321Au, 3, u, ox, oy, 256);
                if (v->equipped[v->part] == v->cur) {
                    const MenuPic *ot = menuart_train(TA_OWNED);   /* (the same green check as on the tray) */
                    tb_pic(ot, 0, 0, 0, 0, cx + 20, cy + tb_line_y(5) - 40, 2, u, ox, oy, 256);
                    float tp = 22 * u / 14.0f;
                    draw_text(ox + (cx + 72) * u, oy + (cy + tb_line_y(5) - 5) * u - 14 * tp + tp * 2, tp, "On your train", 0xFF286E28u, 256);
                }
            }
        }
    }
    /* the four kinds */
    for (int k = 0; k < 4; k++) {
        float x = 34 + k * 308, y = 444;
        int on = k == v->part;
        const MenuPic *t = menuart_train((on ? TA_TABS0 : TA_TAB0) + k);
        if (t) tb_pic(t, 0, 0, 0, 0, x, y, 2, u, ox, oy, 256);
        float kp = 24 * u / 14.0f, np = 17 * u / 14.0f;
        text_rim(ox + (x + 122) * u, oy + 470 * u, kp, k_tb_kind[k], on ? 0xFFFFECA0u : 0xFFEBDCC8u, 0xFF281608u, 256);
        text_rim(ox + (x + 122) * u, oy + 506 * u, np, v->eqname[k], 0xFFE1CDAFu, 0xFF281608u, 256);
        if (on && t) tb_ring(ox + (x - 6) * u, oy + (y - 6) * u, (t->w * 2 + 12) * u, (t->h * 2 + 12) * u, u);
        if (t) hit(ox + x * u, oy + y * u, (t->w * 2 + 280) * u, t->h * 2 * u, HUD_TRAIN + k);
    }
    tb_alf_tray(v, u, ox, oy);
}
/* the tray of styles: every style of the kind, the chosen one turning */
static void tb_alf_tray(const TrainView *v, float u, float ox, float oy) {
    {   const MenuPic *tr = menuart_train(TA_TRAY);
        if (!g_tb_pass) {
            fill(ox + 32 * u, oy + 580 * u, 1216 * u, 124 * u, 0xFF422931u, 256, 0);   /* (the tray's inside: the DS's plum layer) */
            tb_nine(tr, 24, 572, 1232, 140, 2, 8, u, ox, oy, 256);
        }
        for (int j = 0; j < v->nlist; j++) {
            int s = v->list[j], own = v->owned >> (s * 4 + v->part) & 1;
            float cx = 24 + 10 + j * 152;
            float side = 108 * u; int n = 0; const u32 *px = NULL;
            int turning = s == v->cur && own;   /* (the chosen one turns: drawn each frame, over the kept board) */
            if (g_tb_pass && !turning) continue;
            if (g_tb_pass || !turning) {   /* (its picture and marks: the still pass leaves the turning one to the other) */
                float sd = side;
                if (turning) {   /* (a turning picture is framed by the car's farthest point, so it is drawn a quarter larger
                                  * to match the still ones beside it) */
                    char m[24]; snprintf(m, sizeof m, "train:%s_%s", k_tb_model[v->part], k_tb_sty[s]);
                    sd = side * 1.25f; px = tb_spin(m, ceil_i(sd), &n);
                }
                if (!px) { sd = side; px = tb_car(v->part, s, own, 0x76596A, ceil_i(side), &n); }
                if (px) ROLE(R2D_NONE, blit(px, n, n, 0, 0, n, n, ox + (cx + 74) * u - sd * 0.5f, oy + 640 * u - sd * 0.5f, sd, sd, 256, 0, 0, 1));
                /* (the green check marks the one on the train: playtest 2026-12-21, "instead of having the grey swirl be the
                 * equipped indicator, why don't we just use the green check?"; the cars owned already show in colour) */
                if (v->equipped[v->part] == s) tb_pic(menuart_train(TA_OWNED), 0, 0, 0, 0, cx + 106, 668, 2, u, ox, oy, 256);
            }
            if (g_tb_pass) continue;   /* (the ring and the click: in the kept drawing, for the turning one too) */
            if (s == v->cur) tb_ring(ox + (cx + 2) * u, oy + 578 * u, 144 * u, 128 * u, u);
            hit(ox + (cx + 2) * u, oy + 578 * u, 144 * u, 128 * u, HUD_TRAIN + 10 + s);
        }
    }
}

/* B: Linebeck's Purchase Car */
static void tb_linebeck(const TrainView *v, float u, float ox, float oy) {
    const MenuPic *wall = menuart_train(TA_WALL);
    float L = -ox / u, T = -oy / u, W = g_cw / u, H = g_ch / u;
    if (wall) { tb_tile(wall, 0, 104, L, T, W, 564 - T, 2, u, ox, oy, 256); tb_tile(wall, 96, wall->h - 96, L, 564, W, T + H - 564, 2, u, ox, oy, 256); }
    /* the window with the chosen car in it, turning (a silhouette until it is owned) */
    tb_nine(menuart_train(TA_WINDOW), 20, 84, 736, 340, 2, 16, u, ox, oy, 256);
    {   /* (a soft light on the wall behind it, so the silhouette reads on the dark window: 18 nested rounded boxes of faint
         * light, 2.5 r x 2 r with corners of radius r, r from 150 down by 7. Worked out once per size as a picture: drawn as
         * 18 fills it was half of a whole board's drawing, 2026-12-21) */
        int own = v->owned >> (v->cur * 4 + v->part) & 1;
        static u32 *gl; static int gw, gh, gown = -1; static float gu;
        float rr = 150 * u; int W = ceil_i(rr * 2.5f) + 2, H = ceil_i(rr * 2) + 2;
        if (!gl || gu != u || gown != own) {
            free(gl); gl = malloc((size_t)W * H * 4); gw = W; gh = H; gu = u; gown = own;
            if (gl) {
                float a = (own ? 5 : 8) / 256.0f, cx = W * 0.5f, cy = H * 0.5f;
                for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                    float px = x + 0.5f - cx, py = y + 0.5f - cy, keep = 1;
                    for (int i = 0; i < 18; i++) {   /* (inside box i: within r of the middle line of half-length r / 4) */
                        float r = (150 - i * 7) * u, half = r * 0.25f, dx = fabsf(px) > half ? fabsf(px) - half : 0;
                        if (dx * dx + py * py <= r * r) keep *= 1 - a; else break;   /* (the boxes nest: once outside one, outside the rest) */
                    }
                    u32 al = (u32)lroundf((1 - keep) * 255);
                    gl[(size_t)y * W + x] = al << 24 | 0xFFD890u;
                }
            }
        }
        if (gl) ROLE(R2D_NONE, blit(gl, gw, gh, 0, 0, gw, gh, ox + 388 * u - gw * 0.5f, oy + 214 * u - gh * 0.5f, (float)gw, (float)gh, 256, 0, 0, 1));
    }
}
/* Linebeck's car, turning in the window (drawn each frame over the kept board; cut at the card under it) */
static void tb_linebeck_car(const TrainView *v, float u, float ox, float oy) {
    int own = v->owned >> (v->cur * 4 + v->part) & 1;
    char m[32];
    if (own) snprintf(m, sizeof m, "train:%s_%s", k_tb_model[v->part], k_tb_sty[v->cur & 7]);
    else snprintf(m, sizeof m, "train:%s_%s~120806", k_tb_model[v->part], k_tb_sty[v->cur & 7]);
    float side = 250 * u, x = ox + 388 * u - side * 0.5f, y = oy + 214 * u - side * 0.5f, cut = oy + 318 * u;
    int n = 0; const u32 *px = tb_spin(m, ceil_i(side) < 384 ? ceil_i(side) : 384, &n);
    if (!px) {   /* (the turn not drawn yet, a moment after choosing: the list's still picture, as large) */
        int keep = g_tb_whole; px = tb_car(v->part, v->cur & 7, own, 0x120806, 128, &n); g_tb_whole = keep;
        if (px) { float s2 = side * 0.8f; x += (side - s2) * 0.5f; y += (side - s2) * 0.5f; side = s2; }
    }
    if (!px || cut <= y) return;
    float dh = y + side > cut ? cut - y : side; int sh = (int)(n * dh / side);
    if (sh > 0) ROLE(R2D_NONE, blit(px, n, n, 0, 0, n, sh, x, y, side, side * sh / n, 256, 0, 0, 1));
}
static void tb_linebeck_rest(const TrainView *v, float u, float ox, float oy) {
    tb_pic(menuart_train(TA_BRICK), 0, 0, 0, 0, 24, 18, 2, u, ox, oy, 256);
    { float px = 30 * u / 14.0f; text_rim(ox + 52 * u, oy + 50 * u - 14 * px * 0.5f - px, px, v->title, 0xFFFFF6DCu, 0xFF46220Au, 256); }
    /* Linebeck's words */
    tb_card(36, 316, 704, 2, u, ox, oy, 256);
    tb_para(58, 316 + tb_line_y(0) - 5, 660, 36, 22 * u / 14.0f, v->say, 0xFF50321Au, 2, u, ox, oy, 256);
    int ask = v->page == 2;
    if (ask) tb_answers(v, 388, 480, 600, u, ox, oy);   /* "Now let's fit that new car to your train!": Later / Yes */
    else {   /* the price: the game's treasure panel, held / needed in its digits */   const MenuPic *pay = menuart_train(TA_PAY);
        tb_pic(pay, 0, 0, 0, 0, 24, 440, 2, u, ox, oy, 256);
        int lacking = -1, more = 0;
        for (int r = 0; r < 3; r++) {
            if (!v->cost[r][1]) continue;
            int t = v->cost[r][0] & 15, have = v->have[t] < 0 ? 0 : v->have[t], need = v->cost[r][1];
            float y0 = 440 + (10 + 35 * r) * 2;
            {   const MenuPic *tp_ = menuart_train(TA_TREASURE0 + t);   /* (centred in its 32 x 32 place) */
                if (tp_) tb_pic(tp_, 0, 0, 0, 0, 24 + 16 * 2 + (32 - tp_->w), y0 - 4 + (32 - tp_->h), 2, u, ox, oy, 256); }
            float tp = 22 * u / 14.0f;
            text_rim(ox + (24 + 60 * 2) * u, oy + (y0 + 26) * u - 14 * tp * 0.5f - tp, tp, v->treasure[r], 0xFFFFF0D2u, 0xFF3C1E08u, 256);
            tb_digits(have, have < need, 24 + 198 * 2, y0 + 10, 2, 1, u, ox, oy, 256);
            tb_digits(need, 0, 24 + 221 * 2, y0 + 10, 2, 0, u, ox, oy, 256);
            if (have < need && lacking < 0) { lacking = r; more = need - have; }
        }
        /* Buy (the game's green bar; dimmed when the price isn't in hand or the car is owned), Quit */
        const MenuPic *ok = menuart_train(TA_OK), *qu = menuart_train(TA_QUIT);
        if (ok && qu) {
            float bw = ok->w * 2.0f, bh = ok->h * 2.0f, px = 24 * u / 14.0f;
            int own = v->owned >> (v->cur * 4 + v->part) & 1;
            tb_pic(ok, 0, 0, 0, 0, 520, 456, 2, u, ox, oy, v->afford ? 256 : 110);
            text_in(ox + 520 * u, oy + 456 * u, bw * u, bh * u, px, v->ok, v->afford ? 0xFFFFFFFFu : 0xFFC8C8BEu, 0xFF1E4A10u, 1, 256);
            if (v->afford) hit(ox + 520 * u, oy + 456 * u, bw * u, bh * u, HUD_TRAIN + 20);
            tb_pic(qu, 0, 0, 0, 0, 520, 536, 2, u, ox, oy, 256);
            text_in(ox + 520 * u, oy + 536 * u, bw * u, bh * u, px, v->back, 0xFFFFFFFFu, 0xFF3A0E50u, 1, 256);
            hit(ox + 520 * u, oy + 536 * u, bw * u, bh * u, HUD_TRAIN + 21);
            float hp = 20 * u / 14.0f;
            if (own) text_rim(ox + 524 * u, oy + 612 * u, hp, "Already yours", 0xFFFFE0AAu, 0xFF3C140Au, 256);
            else if (lacking >= 0) {
                char t[64]; snprintf(t, sizeof t, "Need %d more", more);
                text_rim(ox + 524 * u, oy + 612 * u, hp, t, 0xFFFFE0AAu, 0xFF3C140Au, 256);
                text_rim(ox + 524 * u, oy + 640 * u, hp, v->treasure[lacking], 0xFFFFE0AAu, 0xFF3C140Au, 256);
            }
        }
    }
    /* the kinds, as the game's tabs */
    for (int k = 0; k < 4; k++) {
        float x = 800 + k * 116, y = 84;
        int on = k == v->part;
        const MenuPic *t = menuart_train((on ? TA_TABS0 : TA_TAB0) + k);
        if (t) { tb_pic(t, 0, 0, 0, 0, x, y, 2, u, ox, oy, 256); if (on) tb_ring(ox + (x - 6) * u, oy + (y - 6) * u, (t->w * 2 + 12) * u, (t->h * 2 + 12) * u, u);
                 if (!ask) hit(ox + x * u, oy + y * u, t->w * 2 * u, t->h * 2 * u, HUD_TRAIN + k); }
    }
    /* the list: six rows shown, scrolled to keep the chosen one in view; the scroll bar beside it */
    {   static int first; int nshow = 6, at = 0;
        for (int i = 0; i < v->nlist; i++) if (v->list[i] == v->cur) at = i;
        if (at < first) first = at; if (at > first + nshow - 1) first = at - nshow + 1;
        if (first > v->nlist - nshow) first = v->nlist - nshow; if (first < 0) first = 0;
        const MenuPic *st0 = menuart_train(TA_STRIP), *st1 = menuart_train(TA_STRIP_SEL);
        for (int r = 0; r < nshow && first + r < v->nlist; r++) {
            int s = v->list[first + r], on = s == v->cur, own = v->owned >> (s * 4 + v->part) & 1;
            float y = 224 + r * 70, X0 = 800;
            const MenuPic *sp = on ? st1 : st0;
            if (sp) tb_pic(sp, 4, 2, 191, 28, X0, y, 2, u, ox, oy, 256);   /* (the strip from its 5th column and 3rd row to its edges:
                                                                          * the crop ran 1 column and 2 rows past the 195 x 30 piece, and
                                                                          * drew whatever memory followed it, 2026-12-21) */
            float tp = 24 * u / 14.0f;
            text_rim(ox + (X0 + 60) * u, oy + (y + 30) * u - 14 * tp * 0.5f - tp, tp, v->name[s], 0xFFFFFFFFu, 0xFF6E3206u, 256);
            if (own) tb_pic(menuart_train(TA_OWNED), 0, 0, 0, 0, X0 + 8, y + 6, 2, u, ox, oy, 256);
            int n = 0; float side = 60 * u; const u32 *px = tb_car(v->part, s, own, 0x3C1E0A, ceil_i(side), &n);
            if (px) ROLE(R2D_NONE, blit(px, n, n, 0, 0, n, n, ox + (X0 + 350) * u - side * 0.5f, oy + (y + 30) * u - side * 0.5f, side, side, 256, 0, 0, 1));
            if (on) tb_ring(ox + (X0 - 6) * u, oy + (y - 6) * u, 404 * u, 72 * u, u);
            if (!ask) hit(ox + X0 * u, oy + y * u, 392 * u, 60 * u, HUD_TRAIN + 10 + s);
        }
        /* the scroll bar: the game's arrows, track and thumb */
        float sx = 1206, top = 224, bot = 224 + nshow * 70 - 12;
        const MenuPic *up = menuart_train(TA_UP), *dn = menuart_train(TA_DOWN), *th = menuart_train(TA_THUMB), *tk = menuart_train(TA_TRACK);
        if (up && dn && th && tk) {
            float ah = up->h * 2.0f;
            ROLE(R2D_UI, blit(tk->px, tk->w, tk->h, 1, 0, 6, tk->h, ox + (sx + 23) * u, oy + (top + ah) * u, 12 * u, (bot - top - 2 * ah) * u, 256, 0, 0, 1));
            tb_pic(up, 0, 0, 0, 0, sx, top, 2, u, ox, oy, 256); tb_pic(dn, 0, 0, 0, 0, sx, bot - ah, 2, u, ox, oy, 256);
            float room = bot - top - 2 * ah - th->h * 2.0f, ty = top + ah + (v->nlist > nshow ? room * first / (v->nlist - nshow) : 0);
            tb_pic(th, 0, 0, 0, 0, sx, ty, 2, u, ox, oy, 256);
            if (!ask) {   int pr = first > 0 ? v->list[first - 1] : -1, nx = first + nshow < v->nlist ? v->list[first + nshow] : -1;
                if (pr >= 0) hit(ox + sx * u, oy + top * u, up->w * 2 * u, ah * u, HUD_TRAIN + 10 + pr);
                if (nx >= 0) hit(ox + sx * u, oy + (bot - ah) * u, dn->w * 2 * u, ah * u, HUD_TRAIN + 10 + nx); }
        }
    }
    /* what the keys do */
    if (!ask) {   float h = 24, x = 804, y = 662;
        x += tb_hint(x, y, h, G_ACTION, -1, v->ok, 20, u, ox, oy, 1) + 22;
        x += tb_hint(x, y, h, G_ROLL, -1, v->back, 21, u, ox, oy, 1) + 22;
        tb_hint(x, y, h, G_LB, G_ITEM, "Part", -1, u, ox, oy, 1);
    }
}
/* The board is kept from frame to frame while nothing on it changes (the shop board's way: canvas_restore puts back
 * only what the last frame drew over): drawn whole once, then each frame only the turning car is drawn again, and the
 * clicks the whole drawing made are made again. 2026-12-20: drawn whole every frame it took 9-26 ms here. */
/* (g_tkeep: single.c, before the frame code that restores it) */
static u32 tb_key(const TrainView *v) {
    /* (busy isn't drawn: it flipped with every tap the port made, and each flip drew the whole board again; review
     * 2026-12-21, as the shipyard board's key already does) */
    TrainView c = *v; c.busy = 0;
    u32 h = 2166136261u; const u8 *b = (const u8 *)&c;
    for (size_t i = 0; i < sizeof c; i++) h = (h ^ b[i]) * 16777619u;
#define K(x) h = (h ^ (u32)(x)) * 16777619u
    K(g_cw); K(g_ch); K(dialogue_scheme()); K(keybind_generation()); K(padbind_generation());
#undef K
    return h;
}
/* A board drawn while a picture on it was still coming (the train, a car) is kept too, and drawn again only when a
 * picture has come since and 4 frames have passed, or after 30 frames: drawn again every frame meanwhile, it cost a
 * whole board's drawing (10-40 ms here) for every frame of the wait (2026-12-21, playtest: the boards stuttered). */
static int train_keep_ok(const TrainView *v) {
    if (!g_tkeep.valid || !g_tkeep.px || g_tkeep.key != tb_key(v) || getenv("PH_LEDGERFULL")) return 0;
    if (!g_tkeep.pending) return 1;
    u64 age = g_frames - g_tkeep.at;
    return age < 4 || (age < 30 && itemicon_generation() == g_tkeep.gen);
}
static void place_trainboard(const TrainView *v, int kept) {
    g_ctx_name = "train";
    LedgerGeo G = ledger_geo();
    if (v->where == 1) tb_car_ahead(v, 0x76596A, ceil_i(108 * G.u)); else tb_car_ahead(v, 0x3C1E0A, ceil_i(60 * G.u));
    if (!kept) {
        for (int i = 0; i < g_cw * g_ch; i++) g_canvas[i] = 0xFF101014u;
        touched(0, 0, g_cw, g_ch);
        int h0 = g_nhit; g_tb_pass = 0; g_tb_whole = 1;
        u32 gen0 = itemicon_generation();   /* (before drawing: a picture finished while drawing counts as new) */
        g_blit_noletters = 1;
        if (v->where == 1) tb_alfonzo(v, G.u, G.ox, G.oy); else { tb_linebeck(v, G.u, G.ox, G.oy); tb_linebeck_rest(v, G.u, G.ox, G.oy); }
        g_blit_noletters = 0;
        size_t n = (size_t)g_cw * g_ch;
        if (n > g_tkeep.cap) { free(g_tkeep.px); g_tkeep.px = malloc(n * 4); g_tkeep.cap = g_tkeep.px ? n : 0; }
        g_tkeep.valid = 0;
        if (g_tkeep.px) {
            memcpy(g_tkeep.px, g_canvas, n * 4);
            g_tkeep.key = tb_key(v); g_tkeep.valid = 1; g_canvas_kept = 1;
            g_tkeep.pending = !g_tb_whole; g_tkeep.gen = gen0; g_tkeep.at = g_frames;
            g_tkeep.nhit = g_nhit - h0; memcpy(g_tkeep.hit, &g_hit[h0], sizeof(HudHit) * (size_t)g_tkeep.nhit);
        }
    } else for (int i = 0; i < g_tkeep.nhit && g_nhit < 24; i++) g_hit[g_nhit++] = g_tkeep.hit[i];
    g_tb_pass = 1; g_blit_noletters = 1;
    if (v->where == 1) tb_alf_tray(v, G.u, G.ox, G.oy); else tb_linebeck_car(v, G.u, G.ox, G.oy);
    g_tb_pass = 0; g_blit_noletters = 0;
}
