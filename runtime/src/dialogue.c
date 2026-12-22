/* In-game text for the PC controls.
 *
 * The game's dialogue explains the DS's stylus, touch screen, microphone and lid.
 * runtime/data/dialogue.txt (built into the executable) rewrites those pages for
 * the port's controls; this file applies it to the message files of the user's
 * own ROM as the game loads them, so no game text is part of the port.
 *
 * The game loads a message file (BMG) into its heap and records where its sections
 * are (BMGGroups::Load, main:020372ac, wrapped in recomp/hle.txt). Right after
 * that, the file is copied to port-owned memory (0x0B000000, see mem9.c) with the
 * rewritten messages appended to its text section, and the game's record is
 * pointed at the copy; the heap copy stays where it was, so the game frees it as
 * usual. There is one copy per control scheme (keyboard and mouse, Xbox names,
 * PlayStation symbols, Nintendo names); when the player switches between keyboard and controller,
 * the loaded files are pointed at the other copy. Copies are never freed, so text
 * already on screen stays valid.
 *
 * Rules name a message page (three lines, as the message box shows them) and carry
 * the CRC-32 of that page in the ROM: a page that doesn't match (another language,
 * another revision) is left alone. tools/dialogue/dlgtool.py checks the rules. */
#include <ctype.h>
#include "region.h"
#include "rt.h"
#include "dialogue.h"
#include "keybind.h"
#include "padbind.h"

/* ---- the rules ---- */
#ifndef PH_DLG_FILE
#error "PH_DLG_FILE: path of runtime/data/dialogue.txt (set by the build)"
#endif
#ifdef _WIN32
#define DLG_SECTION ".section .rdata,\"dr\"\n"
#else
#define DLG_SECTION ".section .rodata\n"
#endif
__asm__(DLG_SECTION
        ".global ph_dialogue_rules\n"
        "ph_dialogue_rules:\n"
        ".incbin \"" PH_DLG_FILE "\"\n"
        ".byte 0\n"
        ".text\n");
extern const char ph_dialogue_rules[];

typedef struct {
    char file[16];
    int msg, p0, p1;
    u32 crc;
    char *kbm, *pad;   /* replacement lines, '\n'-separated (pad NULL: same as kbm) */
    char flags[32];    /* words after the CRC: "mic" (asks for the voice), "lid" (to close the DS) */
} Rule;
static Rule *g_rules;
static int g_nrules;

static char *xstrndup(const char *s, size_t n) { char *d = malloc(n + 1); memcpy(d, s, n); d[n] = 0; return d; }

static void rules_parse(const char *text) {
    int cap = 0;
    Rule *cur = NULL;
    const char *kb = NULL, *ke = NULL, *pb = NULL, *pe = NULL;   /* block extents */
    const char *p = text;
#define CLOSE()                                                                    \
    do {                                                                           \
        if (cur) {                                                                 \
            while (ke > kb && (ke[-1] == '\n' || ke[-1] == '\r')) ke--;            \
            cur->kbm = xstrndup(kb ? kb : "", kb ? (size_t)(ke - kb) : 0);         \
            if (pb) { while (pe > pb && (pe[-1] == '\n' || pe[-1] == '\r')) pe--;  \
                      cur->pad = xstrndup(pb, (size_t)(pe - pb)); }                \
        }                                                                          \
    } while (0)
    while (*p) {
        const char *e = strchr(p, '\n'); if (!e) e = p + strlen(p);
        const char *next = *e ? e + 1 : e;
        if (*p == '#') { p = next; continue; }
        if (*p == '@') {
            CLOSE();
            if (g_nrules == cap) { cap = cap ? cap * 2 : 64; g_rules = realloc(g_rules, cap * sizeof *g_rules); }
            cur = &g_rules[g_nrules++];
            memset(cur, 0, sizeof *cur);
            char pg[32] = {0};
            unsigned crc = 0;
            int used = 0;
            if (sscanf(p + 1, "%15s %d %31s %x%n", cur->file, &cur->msg, pg, &crc, &used) != 4) { g_nrules--; cur = NULL; p = next; continue; }
            {   /* optional flags to the end of the line */
                const char *fl = p + 1 + used; while (fl < e && (*fl == ' ' || *fl == '\t')) fl++;
                size_t fn = (size_t)(e - fl); if (fn > sizeof cur->flags - 1) fn = sizeof cur->flags - 1;
                memcpy(cur->flags, fl, fn); cur->flags[fn] = 0;
            }
            cur->crc = crc;
            if (sscanf(pg, "%d-%d", &cur->p0, &cur->p1) != 2) { cur->p0 = atoi(pg); cur->p1 = cur->p0; }
            kb = ke = next; pb = pe = NULL;
            p = next; continue;
        }
        if (cur) {
            if (!strncmp(p, "--pad", 5) && (e - p) <= 6) { pb = pe = next; p = next; continue; }
            if (pb) pe = next; else ke = next;
        }
        p = next;
    }
    CLOSE();
#undef CLOSE
}

/* ---- CRC-32 (zlib's) ---- */
static u32 crc_tab[256];
static u32 crc32_buf(u32 crc, const void *data, size_t n) {
    if (!crc_tab[1]) for (u32 i = 0; i < 256; i++) { u32 c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; crc_tab[i] = c; }
    const u8 *b = data; crc = ~crc;
    while (n--) crc = crc_tab[(crc ^ *b++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

/* ---- messages as UTF-16 units; a code is 0x1A, then a byte count (whole code) ---- */
typedef struct { u16 *u; int n, cap; } Units;
static void put(Units *s, u16 v) { if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 256; s->u = realloc(s->u, s->cap * 2); } s->u[s->n++] = v; }
static int code_len(const u16 *u, int i, int n) {   /* units in the code at i */
    if (u[i] != 0x1A || i + 1 >= n) return 1;
    int bytes = u[i + 1] & 0xFF, k = bytes / 2;
    if (k < 2) k = 2;
    return i + k <= n ? k : n - i;
}
/* CRC of units [a, b) in the checker's notation (codes as "{hex}") */
static u32 crc_units(const u16 *u, int a, int b) {
    u32 crc = 0;
    for (int i = a; i < b;) {
        int k = code_len(u, i, b);
        if (k == 1 && u[i] != 0x1A) { u8 le[2] = {(u8)u[i], (u8)(u[i] >> 8)}; crc = crc32_buf(crc, le, 2); i++; continue; }
        static const char hx[] = "0123456789abcdef";
        u8 buf[2 * 2 * 64 + 8]; int m = 0;
        buf[m++] = '{'; buf[m++] = 0;
        const u8 *bytes = (const u8 *)&u[i];   /* little-endian host */
        for (int j = 2; j < 2 * k && m < (int)sizeof buf - 4; j++) { buf[m++] = (u8)hx[bytes[j] >> 4]; buf[m++] = 0; buf[m++] = (u8)hx[bytes[j] & 15]; buf[m++] = 0; }
        buf[m++] = '}'; buf[m++] = 0;
        crc = crc32_buf(crc, buf, (size_t)m);
        i += k;
    }
    return crc;
}

/* the bindings the text names (keyboard keys or controller buttons): a copy is rebuilt when they change */
/* (and Phantom Zelda's way of moving, Gameplay > Phantom Zelda: rules flagged "free" or "drawn" are for one of them) */
extern int g_zelda_drawn;
static int binds_gen(int scheme) { return (scheme == DLG_KBM ? keybind_generation() : padbind_generation()) * 2 + (g_zelda_drawn ? 1 : 0); }
static int rule_now(const Rule *r) {
    if (strstr(r->flags, "drawn")) return g_zelda_drawn;
    if (strstr(r->flags, "free")) return !g_zelda_drawn;
    return 1;
}

/* control scheme: button names */
static const char *const PAD_NAMES[4][12] = {
    {"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "Back", "Start", "L3", "R3"},
    {"\xc3\x97", "\xe2\x97\x8b", "\xe2\x96\xa1", "\xe2\x96\xb3", "L1", "R1", "L2", "R2", "Create", "Options", "L3", "R3"},
    {"B", "A", "Y", "X", "L", "R", "ZL", "ZR", "-", "+", "LS", "RS"},   /* Nintendo labels on the same places */
    {"A", "B", "X", "Y", "L", "R", "ZL", "ZR", "-", "+", "LS", "RS"},   /* Nintendo, with the Nintendo layout on */
};
static const char *const PAD_TOKENS[12] = {"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "BACK", "START", "L3", "R3"};

static void put_utf8(Units *s, const char *t, const char *end) {
    while (t < end && *t) {
        u32 c = (u8)*t++;
        if (c >= 0xE0 && t + 1 < end) { c = ((c & 15) << 12) | ((t[0] & 63) << 6) | (t[1] & 63); t += 2; }
        else if (c >= 0xC0 && t < end) { c = ((c & 31) << 6) | (t[0] & 63); t += 1; }
        put(s, (u16)c);
    }
}
static int hexv(int ch) { return isdigit(ch) ? ch - '0' : tolower(ch) - 'a' + 10; }
static void put_code_hex(Units *s, const char *h, int nh) {   /* "08ff00000100": length byte first */
    u8 b[64]; int n = 0;
    b[n++] = 0x1A; b[n++] = 0;
    for (int i = 0; i + 1 < nh && n < 64; i += 2) b[n++] = (u8)(hexv(h[i]) << 4 | hexv(h[i + 1]));
    if (n & 1) b[n++] = 0;
    for (int i = 0; i < n; i += 2) put(s, (u16)(b[i] | b[i + 1] << 8));
}
/* one replacement line to units for a control scheme */
static void put_line(Units *s, const char *t, const char *end, int scheme) {
    while (t < end) {
        if (*t == '{') {
            const char *c = memchr(t, '}', (size_t)(end - t));
            if (c) {
                int n = (int)(c - t - 1);
                const char *k = t + 1;
                if (n == 2 && k[0] == 'c' && k[1] >= '0' && k[1] <= '3') { char h[13] = "08ff00000000"; h[9] = k[1]; put_code_hex(s, h, 12); }
                else if (n == 4 && !strncmp(k, "NAME", 4)) put_code_hex(s, "06fe0000", 8);
                else if (n > 2 && k[0] == 'K' && (k[1] == ':' || (k[1] == 'U' && k[2] == ':'))) {   /* a keyboard key, as bound */
                    int up = k[1] == 'U', skip = up ? 3 : 2;
                    const char *nm = keybind_text(k + skip, n - skip, up);
                    if (nm) put_utf8(s, nm, nm + strlen(nm)); else put_utf8(s, t, c + 1);
                }
                else {
                    int hex = n > 0;
                    for (int i = 0; i < n; i++) if (!isxdigit((u8)k[i]) || isupper((u8)k[i])) hex = 0;
                    if (hex) put_code_hex(s, k, n);
                    else {
                        int done = 0;
                        for (int b = 0; b < 12 && !done; b++)
                            if ((int)strlen(PAD_TOKENS[b]) == n && !strncmp(k, PAD_TOKENS[b], (size_t)n)) {
                                const char *nm = padbind_token(k, n, dlg_pad_style(scheme));   /* the button now doing that job */
                                if (!nm) nm = PAD_NAMES[dlg_pad_style(scheme) == 2 && g_pad_ns_layout ? 3 : dlg_pad_style(scheme)][b];
                                put_utf8(s, nm, nm + strlen(nm)); done = 1;
                            }
                        if (!done) {   /* a job with no DS button of its own ({PARTNER}): only the binding names it */
                            const char *nm = padbind_token(k, n, dlg_pad_style(scheme));
                            if (nm) { put_utf8(s, nm, nm + strlen(nm)); done = 1; }
                        }
                        if (!done) put_utf8(s, t, c + 1);
                    }
                }
                t = c + 1;
                continue;
            }
        }
        const char *nx = t + 1;
        while (nx < end && *nx != '{') nx++;
        put_utf8(s, t, nx);
        t = nx;
    }
}

/* split a message into lines: returns line starts (units), count; line i is
 * [st[i], st[i+1]-1) without its '\n' */
static int lines_of(const u16 *u, int n, int *st, int max) {
    int k = 0;
    st[k++] = 0;
    for (int i = 0; i < n;) {
        int c = code_len(u, i, n);
        if (c == 1 && u[i] == '\n') { if (k < max - 1) st[k++] = i + 1; i++; continue; }
        i += c;
    }
    st[k] = n + 1;   /* sentinel: end of the last line + 1 */
    return k;
}

static const char *const BMG_NAMES[] = {
    "system", "regular", "battle", "test", "default", "sea", "kaitei", "main_isl", "brave", "flame", "wind",
    "frost", "power", "wisdom", "ghost", "hidari", "sennin", "ship", "collect", "mainselect", "field",
    "wisdom_dngn", "demo", "battleCommon", "bossLast1", "bossLast3", "torii", "myou", "kojima1", "kojima2",
    "kojima5", "kojima3", "staff", "kaitei_F"};
#define NBMG ((int)(sizeof BMG_NAMES / sizeof BMG_NAMES[0]))

/* apply the rules for one message; returns 1 and the new text in out if any page changed */
static int rewrite(const char *file, int msg, const u16 *u, int n, int scheme, Units *out) {
    int st[512], nl = lines_of(u, n, st, 512);
    int npages = (nl + 2) / 3, changed = 0;
    out->n = 0;
    int line = 0;   /* next original line to emit */
    int emitted = 0;
#define EMIT_SEP() do { if (emitted++) put(out, '\n'); } while (0)
    for (int pg = 0; pg < npages;) {
        const Rule *r = NULL;
        for (int i = 0; i < g_nrules; i++)
            if (g_rules[i].msg == msg && g_rules[i].p0 == pg && !strcmp(g_rules[i].file, file) && rule_now(&g_rules[i])) { r = &g_rules[i]; break; }
        if (r && r->p1 < npages) {
            int a = st[pg * 3], lb = (r->p1 + 1) * 3; if (lb > nl) lb = nl;
            int b = st[lb] - 1;
            u32 got = crc_units(u, a, b);
            static int log = -1; if (log < 0) log = getenv("PH_DLGLOG") != NULL;
            if (log && got != r->crc) {
                fprintf(stderr, "[dialogue] %s %d page %d: CRC %08x, rule has %08x (left as is):", file, msg, pg, got, r->crc);
                for (int i = a; i < b; i++) fprintf(stderr, " %04x", u[i]);
                fprintf(stderr, "\n");
            }
            if (got == r->crc) {
                const char *t = (scheme != DLG_KBM && r->pad) ? r->pad : r->kbm;
                int count = 0;
                while (1) {
                    const char *e = strchr(t, '\n'); if (!e) e = t + strlen(t);
                    const char *ee = e; if (ee > t && ee[-1] == '\r') ee--;
                    EMIT_SEP(); put_line(out, t, ee, scheme); count++;
                    if (!*e) break;
                    t = e + 1;
                }
                if (r->p1 < npages - 1) while (count % 3) { EMIT_SEP(); count++; }   /* whole pages */
                changed = 1;
                pg = r->p1 + 1; line = lb;
                continue;
            }
        }
        for (int k = 0; k < 3 && line < nl; k++, line++) {
            EMIT_SEP();
            for (int i = st[line]; i < st[line + 1] - 1; i++) put(out, u[i]);
        }
        pg++;
    }
#undef EMIT_SEP
    return changed;
}

/* ---- port memory ---- */
static u32 g_port_used;
static u32 port_alloc(u32 n) {
    n = (n + 31) & ~31u;
    if (g_port_used + n > PORTMEM_SIZE) return 0;
    u32 a = PORTMEM_BASE + g_port_used; g_port_used += n;
    return a;
}

/* a patched copy of one message file for one scheme */
typedef struct { u32 src_crc; int scheme, gen; u32 base; u32 dat_end, delta; } Copy;   /* gen: the keyboard keys it names */   /* delta: signed, as u32 */
static Copy g_copies[NBMG * 4 * 2];   /* (four schemes: keys, Xbox, PlayStation, Nintendo) */
static int g_ncopies;

static u32 rd32h(const u8 *p) { return (u32)p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static void wr32h(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

/* builds the copy; NULL if the file has nothing to change (or doesn't parse) */
static const Copy *build(int idx, const u8 *f, u32 size, u32 src_crc, int scheme) {
    for (int i = 0; i < g_ncopies; i++)
        if (g_copies[i].src_crc == src_crc && g_copies[i].scheme == scheme && g_copies[i].gen == binds_gen(scheme))
            return g_copies[i].base ? &g_copies[i] : NULL;
    Copy *cp = NULL;
    for (int i = 0; i < g_ncopies && !cp; i++)   /* the same file for keys since changed: rebuilt in its place */
        if (g_copies[i].src_crc == src_crc && g_copies[i].scheme == scheme) cp = &g_copies[i];
    if (!cp) {
        if (g_ncopies >= (int)(sizeof g_copies / sizeof g_copies[0])) return NULL;
        cp = &g_copies[g_ncopies++];
    }
    memset(cp, 0, sizeof *cp); cp->src_crc = src_crc; cp->scheme = scheme; cp->gen = binds_gen(scheme);
    if (size < 0x20 || memcmp(f, "MESGbmg1", 8) || f[0x10] != 2) return NULL;   /* UTF-16 files only */
    u32 nsec = rd32h(f + 0xC), o = 0x20, inf = 0, dat = 0, dat_sz = 0;
    for (u32 i = 0; i < nsec && o + 8 <= size; i++) {
        u32 sz = rd32h(f + o + 4);
        if (!memcmp(f + o, "INF1", 4)) inf = o;
        if (!memcmp(f + o, "DAT1", 4)) { dat = o; dat_sz = sz; }
        if (sz < 8) break;
        o += sz;
    }
    if (!inf || !dat) return NULL;
    u16 nmsg = (u16)(f[inf + 8] | f[inf + 9] << 8), esz = (u16)(f[inf + 10] | f[inf + 11] << 8);
    /* the text section rebuilt in message order (the game expects the offsets to
     * increase from one message to the next): rewritten messages in place of the
     * old, the rest copied byte for byte */
    Units msg = {0}, out = {0};
    u8 *nd = malloc(dat_sz * 2 + 4096); u32 ncap = dat_sz * 2 + 4096, nlen = 0;
    u32 *newoff = calloc(nmsg, sizeof *newoff);
    int any = 0;
    u32 first = nmsg ? rd32h(f + inf + 0x10) & ~1u : 0;
    if (first > dat_sz - 8) first = 0;
    memcpy(nd, f + dat + 8, first); nlen = first;
    for (int m = 0; m < nmsg; m++) {
        u32 off = rd32h(f + inf + 0x10 + m * esz) & ~1u, p = dat + 8 + off;
        u32 next = m + 1 < nmsg ? rd32h(f + inf + 0x10 + (m + 1) * esz) & ~1u : dat_sz - 8;
        if (off > dat_sz - 8 || next > dat_sz - 8 || next < off) { free(nd); free(newoff); free(msg.u); free(out.u); return NULL; }
        msg.n = 0;
        while (p + 1 < dat + 8 + next) {
            u16 v = (u16)(f[p] | f[p + 1] << 8);
            if (!v) break;
            if (v == 0x1A && p + 2 < size) {   /* a code: copied whole (it may hold zeros) */
                u32 len = f[p + 2] < 4 ? 4 : f[p + 2];
                for (u32 j = 0; j < len && p + j + 1 < size; j += 2) put(&msg, (u16)(f[p + j] | f[p + j + 1] << 8));
                p += (len + 1) & ~1u;
                continue;
            }
            put(&msg, v); p += 2;
        }
        int changed = rewrite(BMG_NAMES[idx], m, msg.u, msg.n, scheme, &out);
        u32 need = changed ? (u32)out.n * 2 + 2 : next - off;
        if (nlen + need + 2 > ncap) { ncap = (nlen + need) * 2 + 4096; nd = realloc(nd, ncap); }
        newoff[m] = nlen | (rd32h(f + inf + 0x10 + m * esz) & 1u);
        if (changed) {
            memcpy(nd + nlen, out.u, (size_t)out.n * 2); nlen += (u32)out.n * 2;
            nd[nlen++] = 0; nd[nlen++] = 0;
            any = 1;
        } else { memcpy(nd + nlen, f + dat + 8 + off, need); nlen += need; }
    }
    free(msg.u); free(out.u);
    if (!any) { free(nd); free(newoff); return NULL; }
    u32 dat_end = dat + dat_sz, ndat_sz = (8 + nlen + 31) & ~31u;
    s32 delta = (s32)ndat_sz - (s32)dat_sz;
    u32 nsize = (u32)((s32)size + delta);
    u32 base = port_alloc(nsize);
    if (!base) { free(nd); free(newoff); LOG(0, "dialogue: port memory full\n"); return NULL; }
    u8 *d = &g_portmem[base - PORTMEM_BASE];
    memcpy(d, f, dat + 8);
    memset(d + dat + 8, 0, ndat_sz - 8);
    memcpy(d + dat + 8, nd, nlen);
    memcpy(d + dat + ndat_sz, f + dat_end, size - dat_end);
    wr32h(d + 8, (u32)((s32)rd32h(f + 8) + delta));   /* the size field as the game had it, moved likewise */
    wr32h(d + dat + 4, ndat_sz);
    for (int m = 0; m < nmsg; m++) wr32h(d + inf + 0x10 + m * esz, newoff[m]);
    free(nd); free(newoff);
    u32 grow = (u32)delta;
    cp->base = base; cp->dat_end = dat_end; cp->delta = grow;
    return cp;
}

/* ---- the game's records of loaded files ---- */
typedef struct { u32 entry; int idx; u32 src_crc, orig_hdr; u32 off[5]; int scheme, gen; const Copy *cp; } Loaded;
static Loaded g_loaded[64];
static int g_nloaded;
static int g_scheme = DLG_KBM, g_enabled = -1;

/* kept as they are in this run when a save state is loaded (state.c): host pointers */
void state_keep(void *p, size_t n);
__attribute__((constructor)) static void keep_rules(void) {
    state_keep(&g_rules, sizeof g_rules); state_keep(&g_nrules, sizeof g_nrules);
    state_keep(&g_scheme, sizeof g_scheme); state_keep(&g_enabled, sizeof g_enabled);
}

void dialogue_set_scheme(int scheme) { g_scheme = scheme; }
int dialogue_scheme(void) { return g_scheme; }

static void point_at(Loaded *l, const Copy *cp) {
    /* BMGFileInfo: +0 header, +4 INF1, +8 FLW1, +C FLI1, +10 DAT1 data; +14 (the
     * heap copy, freed by the game) is left alone */
    for (int k = 0; k < 5; k++) {
        if (l->off[k] == 0xFFFFFFFFu) continue;
        u32 o = l->off[k];
        wr32(l->entry + 4 * k, cp->base + (o < cp->dat_end ? o : o + cp->delta));
    }
    l->cp = cp;
}

static void init_once(void) {
    if (g_enabled >= 0) return;
    const char *e = getenv("PH_DIALOGUE");   /* "0": the game's own text; a path: rules from that file */
    g_enabled = !(e && !strcmp(e, "0"));
    const char *text = ph_dialogue_rules;
    char *loaded = NULL;
    if (e && strcmp(e, "0") && strcmp(e, "1")) {
        FILE *f = fopen(e, "rb");
        if (f) { fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); loaded = calloc(1, (size_t)n + 1); if (fread(loaded, 1, (size_t)n, f) != (size_t)n) {} fclose(f); text = loaded; }
    }
    rules_parse(text);
    const char *s = getenv("PH_DEVICE");   /* headless: kbm / xbox / ps / ns */
    if (s) g_scheme = !strcmp(s, "ps") ? DLG_PS : !strcmp(s, "ns") ? DLG_NS : !strcmp(s, "xbox") ? DLG_XBOX : DLG_KBM;
}

static void install(Loaded *l) {
    /* the file's extent from its sections (the header's size field leaves out the
     * flow sections in some files) */
    u32 nsec = rd32(l->orig_hdr + 0xC), size = 0x20;
    for (u32 i = 0; i < nsec && i < 16; i++) {
        u32 sz = rd32(l->orig_hdr + size + 4);
        if (sz < 8 || sz > 0x100000) return;
        size += sz;
    }
    if (size > 0x100000) return;
    u8 *f = malloc(size);
    for (u32 i = 0; i < size; i++) f[i] = (u8)rd8(l->orig_hdr + i);
    if (!l->src_crc) l->src_crc = crc32_buf(0, f, size) ^ (u32)l->idx;
    const Copy *cp = build(l->idx, f, size, l->src_crc, l->scheme);
    free(f);
    if (cp) point_at(l, cp);
}

/* main:020372ac BMGGroups::Load(this, file index, heap kind) */
void f_main_020372ac_orig(Cpu *c), f_main_020372f0_orig(Cpu *c), hle_bmg_load_orig(Cpu *c);
void hle_bmg_load(Cpu *c) {
    u32 self = c->r[0]; int idx = (int)c->r[1];
    u32 ents = rd32(self), n = rd32(self + 4);
    u32 before[64];
    for (u32 i = 0; i < n && i < 64; i++) before[i] = rd32(ents + i * 0x1C);
    RGN(f_main_020372ac_orig, f_main_020372f0_orig, hle_bmg_load_orig, hle_bmg_load_orig)(c);
    init_once();
    if (!g_enabled || idx < 0 || idx >= NBMG) return;
    for (u32 i = 0; i < n && i < 64; i++) {
        u32 e = ents + i * 0x1C, hdr = rd32(e);
        if (!hdr || hdr == before[i]) continue;
        Loaded *l = NULL;
        for (int k = 0; k < g_nloaded; k++) if (g_loaded[k].entry == e) l = &g_loaded[k];
        if (!l) { if (g_nloaded == 64) return; l = &g_loaded[g_nloaded++]; }
        memset(l, 0, sizeof *l);
        l->entry = e; l->idx = idx; l->orig_hdr = hdr; l->scheme = g_scheme; l->gen = binds_gen(g_scheme);
        for (int k = 0; k < 5; k++) { u32 p = rd32(e + 4 * k); l->off[k] = p ? p - hdr : 0xFFFFFFFFu; }
        install(l);
        return;
    }
}

/* main:02037214 BMGFileInfo::GetEntryINF1(this, index) (the decomp calls it func_02037258): every message the game shows is
 * looked up here first. The port notes the latest lookup per file and the frame, so a
 * line the game draws as pixels (Linebeck's remarks on the top screen at sea) can be
 * drawn again from its text (single.c top_remark). */
void f_main_02037214_orig(Cpu *c), f_main_02037258_orig(Cpu *c), hle_bmg_entry_orig(Cpu *c);
static struct { int msg; u64 frame; } g_last_msg[40];
void hle_bmg_entry(Cpu *c) {
    u32 self = c->r[0]; int m = (int)(c->r[1] & 0xFFFF);
    RGN(f_main_02037214_orig, f_main_02037258_orig, hle_bmg_entry_orig, hle_bmg_entry_orig)(c);
    for (int k = 0; k < g_nloaded; k++)
        if (g_loaded[k].entry == self && g_loaded[k].idx >= 0 && g_loaded[k].idx < 40) {
            g_last_msg[g_loaded[k].idx].msg = m; g_last_msg[g_loaded[k].idx].frame = g_frames;
            break;
        }
}
/* the latest message looked up in FILE, if within max_age frames: its text as UTF-8 with
 * '\n' between lines and "\x01" + '0'..'9' where the colour changes (0 = the default);
 * other codes dropped. Returns the message index, or -1. */
int g_recent_force = -1;   /* (test, control "remarkforce N": dialogue_recent gives message N) */
static int msg_text(int idx, int msg, char *out, int max);
static int st_file(const char *file);
static int st_msg_text(int nf, int msg, char *out, int max);
static u64 st_recent_frame(int nf, int *msg);
int dialogue_recent(const char *file, int max_age, char *out, int max) {
    if (!strncmp(file, "st:", 3)) {   /* Spirit Tracks: its own files and lookup hook (below) */
        int nf = st_file(file), m = -1;
        if (nf < 0) return -1;
        if (g_recent_force >= 0) return st_msg_text(nf, g_recent_force, out, max);
        u64 f = st_recent_frame(nf, &m);
        if (!f || g_frames - f > (u64)max_age) return -1;
        return st_msg_text(nf, m, out, max);
    }
    int idx = -1;
    for (int i = 0; i < NBMG && i < 40; i++) if (!strcmp(BMG_NAMES[i], file)) idx = i;
    if (idx >= 0 && g_recent_force >= 0) return msg_text(idx, g_recent_force, out, max);
    if (idx < 0 || !g_last_msg[idx].frame || g_frames - g_last_msg[idx].frame > (u64)max_age) return -1;
    return msg_text(idx, g_last_msg[idx].msg, out, max);
}
/* Phantom Hourglass: the file of the K-th most recent lookup (0 the latest) no older than MAX_AGE
 * frames (remarks over the map: Linebeck's at sea, and calls from off screen on islands) */
const char *dialogue_ph_recent_file(int k, int max_age) {
    int used[40] = {0};
    for (int i = 0; i <= k; i++) {
        int best = -1;
        for (int f = 0; f < NBMG && f < 40; f++)
            if (!used[f] && g_last_msg[f].frame && g_frames - g_last_msg[f].frame <= (u64)max_age && (best < 0 || g_last_msg[f].frame > g_last_msg[best].frame)) best = f;
        if (best < 0) return NULL;
        if (i == k) return BMG_NAMES[best];
        used[best] = 1;
    }
    return NULL;
}
/* the frame of the latest lookup in FILE (0: none) */
u64 dialogue_recent_frame(const char *file) {
    if (!strncmp(file, "st:", 3)) { int nf = st_file(file), m; return nf < 0 ? 0 : st_recent_frame(nf, &m); }
    for (int i = 0; i < NBMG && i < 40; i++) if (!strcmp(BMG_NAMES[i], file)) return g_last_msg[i].frame;
    return 0;
}
static int msg_text(int idx, int msg, char *out, int max) {
    int o = 0;
    for (int k = 0; k < g_nloaded; k++) {
        const Loaded *l = &g_loaded[k];
        if (l->idx != idx) continue;
        u32 inf = rd32(l->entry + 4), dat = rd32(l->entry + 16);
        if (!inf || !dat) return -1;
        u32 n = rd16(inf + 8), esz = rd16(inf + 10);
        if ((u32)msg >= n) return -1;
        u32 p = dat + (rd32(inf + 0x10 + msg * esz) & ~1u);
        while (o < max - 8) {
            u16 v = (u16)rd16(p);
            if (!v) break;
            if (v == 0x1A) {   /* a code: length, group, type, data; group 0xFF type 0 = colour */
                int len = rd8(p + 2);
                if (rd8(p + 3) == 0xFF && rd16(p + 4) == 0 && len >= 8) { out[o++] = 1; out[o++] = (char)('0' + rd16(p + 6) % 10); }
                if (rd8(p + 3) == 0xFE && rd16(p + 4) == 0)   /* the player's name (the save's, UTF-16 at 020ec5f8, found by searching RAM) */
                    for (u32 a = RGN(0x020EC5F8u, 0x020EC658u, 0u, 0u), i = 0; i < 8 && o < max - 8; i++) {
                        u16 ch = (u16)rd16(a + i * 2);
                        if (!ch) break;
                        if (ch < 0x80) out[o++] = (char)ch;
                        else if (ch < 0x800) { out[o++] = (char)(0xC0 | ch >> 6); out[o++] = (char)(0x80 | (ch & 63)); }
                        else { out[o++] = (char)(0xE0 | ch >> 12); out[o++] = (char)(0x80 | ((ch >> 6) & 63)); out[o++] = (char)(0x80 | (ch & 63)); }
                    }
                p += (u32)(len < 4 ? 4 : len);
                continue;
            }
            if (v < 0x80) out[o++] = (char)v;
            else if (v < 0x800) { out[o++] = (char)(0xC0 | v >> 6); out[o++] = (char)(0x80 | (v & 63)); }
            else { out[o++] = (char)(0xE0 | v >> 12); out[o++] = (char)(0x80 | ((v >> 6) & 63)); out[o++] = (char)(0x80 | (v & 63)); }
            p += 2;
        }
        out[o] = 0;
        return msg;
    }
    return -1;
}

/* once a frame: follow the control scheme in use */
void dialogue_frame(void) {
    if (g_enabled <= 0) return;
    for (int k = 0; k < g_nloaded; k++) {
        Loaded *l = &g_loaded[k];
        u32 hdr = rd32(l->entry);
        int ours = l->cp && hdr == l->cp->base;
        if (!ours && hdr != l->orig_hdr) { g_loaded[k--] = g_loaded[--g_nloaded]; continue; }   /* unloaded / replaced */
        int gen = binds_gen(g_scheme);
        if (l->scheme == g_scheme && l->gen == gen) continue;
        l->scheme = g_scheme; l->gen = gen;
        install(l);
    }
}

/* debug (control "msg FILE N"): message N of a loaded file as the game would show it,
 * read through the game's own record of the file; codes as {hex} */
static int st_debug_text(const char *file, int msg, char *out, int max);
int dialogue_debug_text(const char *file, int msg, char *out, int max) {
    int o = 0;
    out[0] = 0;
    if (!strncmp(file, "st:", 3)) return st_debug_text(file, msg, out, max);
    for (int k = 0; k < g_nloaded; k++) {
        const Loaded *l = &g_loaded[k];
        if (strcmp(BMG_NAMES[l->idx], file)) continue;
        u32 inf = rd32(l->entry + 4), dat = rd32(l->entry + 16);
        if (!inf || !dat) return -1;
        u32 n = rd16(inf + 8), esz = rd16(inf + 10);
        if ((u32)msg >= n) return -1;
        u32 p = dat + (rd32(inf + 0x10 + msg * esz) & ~1u);
        while (o < max - 16) {
            u16 v = (u16)rd16(p);
            if (!v) break;
            if (v == 0x1A) {
                int len = rd8(p + 2);
                o += snprintf(out + o, (size_t)(max - o), "{");
                for (int j = 2; j < len && o < max - 8; j++) o += snprintf(out + o, (size_t)(max - o), "%02x", rd8(p + j));
                o += snprintf(out + o, (size_t)(max - o), "}");
                p += (u32)(len < 4 ? 4 : len);
                continue;
            }
            if (v == '\n') { out[o++] = '|'; }
            else if (v < 0x80) out[o++] = (char)v;
            else if (v < 0x800) { out[o++] = (char)(0xC0 | v >> 6); out[o++] = (char)(0x80 | (v & 63)); }
            else { out[o++] = (char)(0xE0 | v >> 12); out[o++] = (char)(0x80 | ((v >> 6) & 63)); out[o++] = (char)(0x80 | (v & 63)); }
            p += 2;
        }
        out[o] = 0;
        return (int)(rd32(l->entry) >= PORTMEM_BASE);
    }
    return -1;
}

/* Which message a text address belongs to (MsgProc +0x12C points into the text while
 * a page is shown): the loaded files' INF1 tables (BMGFileInfo +4) give each
 * message's offset into DAT1 (+0x10). Returns the message index and sets *file to
 * the file's name, or -1. */
int dialogue_message_at(u32 addr, const char **file) {
    for (int i = 0; i < g_nloaded; i++) {
        Loaded *l = &g_loaded[i];
        u32 inf = rd32(l->entry + 4), dat = rd32(l->entry + 0x10);
        if (inf < 0x02000000u || dat < 0x02000000u || addr < dat) continue;
        u32 dsz = rd32(dat - 8 + 4);   /* DAT1 section size (data follows its 8-byte header) */
        if (rd32(dat - 8) != 0x31544144u) dsz = 0x40000;   /* "DAT1" not where expected: a generous bound */
        if (addr >= dat + dsz) continue;
        u32 n = rd16(inf + 8), esz = rd16(inf + 10), off = addr - dat;
        int best = -1; u32 bo = 0;
        for (u32 m = 0; m < n && m < 4096; m++) {
            u32 o = rd32(inf + 0x10 + m * esz);
            if (o <= off && o >= bo) { bo = o; best = (int)m; }
        }
        if (best >= 0) { if (file) *file = l->idx >= 0 && l->idx < NBMG ? BMG_NAMES[l->idx] : "?"; return best; }
    }
    return -1;
}

/* Does a rule for this message carry a flag ("mic", "lid") or mention a token in its
 * text? */
int dialogue_rule_mentions(const char *file, int msg, const char *token) {
    init_once();
    for (int i = 0; i < g_nrules; i++) {
        const Rule *r = &g_rules[i];
        if (r->msg != msg || strcmp(r->file, file)) continue;
        if (strstr(r->flags, token) || (r->pad && strstr(r->pad, token)) || (r->kbm && strstr(r->kbm, token))) return 1;
    }
    return 0;
}


/* ---- Spirit Tracks ----
 * Spirit Tracks keeps its message files differently (no BMGFileInfo record to repoint),
 * but it reads each message through the file's own INF1 table, so a rewritten message is
 * placed in port memory and its INF1 entry in the loaded file is pointed at it (an offset
 * from the text section, wherever that lands). The loaded files are found by their
 * headers in main RAM ("MESGbmg1"), a few times a second; each is named by matching its
 * first bytes against the player's own ROM (English/Message/<name>.bmg). Rules for Spirit
 * Tracks name their file "st:<name>" (runtime/data/dialogue.txt). */
#include "romfs.h"
#include "gamestate.h"
typedef struct { char name[24]; u8 head[64]; } StFile;
static StFile g_stf[48]; static int g_nstf = -1;
static void st_list_cb(const char *name, void *ctx) {
    (void)ctx;
    size_t n = strlen(name);
    if (g_nstf >= 48 || n < 5 || strcmp(name + n - 4, ".bmg")) return;
    char path[96]; snprintf(path, sizeof path, "English/Message/%s", name);
    u32 sz; const u8 *f = romfs_file(path, &sz);
    if (!f || sz < 64) return;
    StFile *e = &g_stf[g_nstf++];
    snprintf(e->name, sizeof e->name, "st:%.*s", (int)(n - 4), name);
    memcpy(e->head, f, 64);
}
typedef struct { u32 hdr; int nf; u32 inf_sum; int scheme, gen; } StLoaded;
static StLoaded g_stl[16]; static int g_nstl;
/* rewritten messages kept (per file, message and scheme), so a reloaded file reuses them */
typedef struct { short nf, msg; int scheme, gen; u32 addr; } StMsg;
static StMsg g_stm[1024]; static int g_nstm;
typedef struct { short nf, msg; u32 off; } StOrig;
static StOrig g_sto[1024]; static int g_nsto;
static u32 st_inf_sum(u32 inf, u32 n, u32 esz) { u32 s = 0; for (u32 i = 0; i < n; i++) s = s * 31 + rd32(inf + 0x10 + i * esz); return s; }
static void st_patch(StLoaded *L) {
    u32 hdr = L->hdr, nsec = rd32(hdr + 0xC), o = 0x20, inf = 0, dat = 0;
    for (u32 i = 0; i < nsec && i < 8; i++) {
        u32 mg = rd32(hdr + o), sz = rd32(hdr + o + 4);
        if (mg == 0x31464E49u) inf = hdr + o;   /* INF1 */
        if (mg == 0x31544144u) dat = hdr + o + 8;   /* DAT1 data */
        if (sz < 8 || sz > 0x40000) return;
        o += sz;
    }
    if (!inf || !dat) return;
    u32 n = rd16(inf + 8), esz = rd16(inf + 10);
    if (esz < 4 || n > 2000) return;
    const char *name = g_stf[L->nf].name;
    int any = 0;
    for (int i = 0; i < g_nrules && !any; i++) if (!strcmp(g_rules[i].file, name)) any = 1;
    if (!any) { L->inf_sum = st_inf_sum(inf, n, esz); return; }
    Units msg = {0}, out = {0};
    for (u32 m = 0; m < n; m++) {
        int has = 0;
        for (int i = 0; i < g_nrules && !has; i++) if (g_rules[i].msg == (int)m && !strcmp(g_rules[i].file, name)) has = 1;
        if (!has) continue;
        u32 addr = 0;
        for (int k = 0; k < g_nstm; k++)
            if (g_stm[k].nf == L->nf && g_stm[k].msg == (int)m && g_stm[k].scheme == g_scheme && g_stm[k].gen == binds_gen(g_scheme)) addr = g_stm[k].addr;
        u32 cur = rd32(inf + 0x10 + m * esz);
        /* the game's own offset of this message (the same wherever the file is loaded): kept the
         * first time, so a message already pointed at one scheme's text can be pointed at another */
        int ok = -1;
        for (int k = 0; k < g_nsto; k++) if (g_sto[k].nf == L->nf && g_sto[k].msg == (int)m) ok = k;
        if (dat + (cur & ~1u) < PORTMEM_BASE) {
            if (ok < 0 && g_nsto < 1024) { ok = g_nsto++; g_sto[ok].nf = (short)L->nf; g_sto[ok].msg = (short)m; }
            if (ok >= 0) g_sto[ok].off = cur;
        } else if (ok >= 0) cur = g_sto[ok].off;
        else continue;   /* (ours, from before this run kept track: left until the file reloads) */
        if (!addr) {
            u32 p = dat + (cur & ~1u);
            msg.n = 0;
            for (int guard = 0; guard < 4000; guard++) {
                u16 v = (u16)rd16(p);
                if (!v) break;
                if (v == 0x1A) { u32 len = rd8(p + 2) < 4 ? 4 : rd8(p + 2); for (u32 j = 0; j < len; j += 2) put(&msg, (u16)rd16(p + j)); p += (len + 1) & ~1u; continue; }
                put(&msg, v); p += 2;
            }
            if (!rewrite(name, (int)m, msg.u, msg.n, g_scheme, &out)) continue;
            addr = port_alloc((u32)out.n * 2 + 2);
            if (!addr) break;
            for (int k = 0; k < out.n; k++) wr16(addr + 2 * k, out.u[k]);
            wr16(addr + 2 * out.n, 0);
            if (g_nstm < 1024) g_stm[g_nstm++] = (StMsg){(short)L->nf, (short)m, g_scheme, binds_gen(g_scheme), addr};
        }
        wr32(inf + 0x10 + m * esz, (addr - dat) | (cur & 1u));
    }
    free(msg.u); free(out.u);
    L->inf_sum = st_inf_sum(inf, n, esz);
    L->scheme = g_scheme; L->gen = binds_gen(g_scheme);
}
void dialogue_st_frame(void) {
    init_once();
    if (!g_enabled) return;
    if (g_nstf < 0) { g_nstf = 0; romfs_list("English/Message", st_list_cb, NULL); }
    static u64 next; static u32 last_key;
    u32 key = gs_scene_key() ^ (u32)gs_ui_mode() << 20;
    if (key == last_key && g_frames < next) return;
    if (key != last_key) { last_key = key; next = g_frames + 2; return; }   /* (a moment after a change: the loads are done) */
    next = g_frames + 15;
    /* the files the game holds now */
    StLoaded now[16]; int nn = 0;
    extern u8 *g_main;
    for (u32 off = 0; off + 64 < 0x3F0000 && nn < 16; off += 4) {   /* (headers are word-aligned heap blocks) */
        if (g_main[off] != 'M' || memcmp(g_main + off, "MESGbmg1", 8)) continue;
        u32 a = 0x02000000u + off;
        for (int f = 0; f < g_nstf; f++) {
            int same = 1;
            for (int b = 8; b < 64 && same; b += 4) { u32 v; memcpy(&v, g_stf[f].head + b, 4); same = rd32(a + b) == v; }
            if (!same) continue;
            StLoaded *L = NULL;
            for (int k = 0; k < g_nstl; k++) if (g_stl[k].hdr == a && g_stl[k].nf == f) L = &g_stl[k];
            StLoaded e = L ? *L : (StLoaded){a, f, 0, -1, -1};
            u32 nsec = rd32(a + 0xC); (void)nsec;
            u32 inf = a + 0x20, n = rd16(inf + 8), esz = rd16(inf + 10);
            if (esz >= 4 && n < 2000 && (e.inf_sum != st_inf_sum(inf, n, esz) || e.scheme != g_scheme || e.gen != binds_gen(g_scheme))) st_patch(&e);
            now[nn++] = e;
            break;
        }
    }
    memcpy(g_stl, now, sizeof(StLoaded) * (size_t)nn); g_nstl = nn;
}

/* which message each Spirit Tracks file last handed out, and when (the twin of PH's hle_bmg_entry):
 * ov000:02067548 takes a file's record (its first word: the INF1 section, 0x20 into the file) and a
 * message index and returns that message's INF1 entry */
typedef struct { int msg; u64 frame; } StRecent;
static StRecent g_st_recent[48];
void hle_st_bmg_entry_orig(Cpu *c);
void hle_st_bmg_entry(Cpu *c) {
    u32 rec = c->r[0]; int m = (int)(c->r[1] & 0xFFFF);
    { static int on = -1; if (on < 0) on = getenv("PH_BMGLOG") != NULL;
      if (on) { extern u32 g_recent[16]; extern unsigned g_recent_i; u32 sp = c->r[13];
        LOG(0, "bmg f%llu msg %d lr %08x fn %08x %08x %08x %08x stk %08x %08x %08x %08x %08x %08x %08x %08x\n", (unsigned long long)g_frames, m, c->r[14],
            g_recent[(g_recent_i - 1) & 15], g_recent[(g_recent_i - 2) & 15], g_recent[(g_recent_i - 3) & 15], g_recent[(g_recent_i - 4) & 15],
            rd32(sp), rd32(sp + 4), rd32(sp + 8), rd32(sp + 12), rd32(sp + 16), rd32(sp + 20), rd32(sp + 24), rd32(sp + 28)); } }
    hle_st_bmg_entry_orig(c);
    u32 hdr = rd32(rec) - 0x20;
    for (int k = 0; k < g_nstl; k++)
        if (g_stl[k].hdr == hdr) { g_st_recent[g_stl[k].nf].msg = m; g_st_recent[g_stl[k].nf].frame = g_frames; return; }
    for (int f = 0; f < g_nstf; f++) {   /* (a file loaded since the last scan) */
        int same = rd32(hdr) == 0x4753454Du;   /* "MESG" */
        for (int b = 8; b < 64 && same; b += 4) { u32 v; memcpy(&v, g_stf[f].head + b, 4); same = rd32(hdr + b) == v; }
        if (same) { g_st_recent[f].msg = m; g_st_recent[f].frame = g_frames; return; }
    }
}
static u64 st_recent_frame(int nf, int *msg) { if (nf < 0 || nf >= 48) return 0; *msg = g_st_recent[nf].msg; return g_st_recent[nf].frame; }
static int st_file(const char *file) { for (int f = 0; f < g_nstf; f++) if (!strcmp(g_stf[f].name, file)) return f; return -1; }
/* Spirit Tracks: the file of the K-th most recent lookup (0 the latest) no older than MAX_AGE frames
 * (remarks over the map come from many files: Zelda's on the train, a call from off screen in a village) */
const char *dialogue_st_recent_file(int k, int max_age) {
    int used[48] = {0};
    for (int i = 0; i <= k; i++) {
        int best = -1;
        for (int f = 0; f < g_nstf && f < 48; f++)
            if (!used[f] && g_st_recent[f].frame && g_frames - g_st_recent[f].frame <= (u64)max_age && (best < 0 || g_st_recent[f].frame > g_st_recent[best].frame)) best = f;
        if (best < 0) return NULL;
        if (i == k) return g_stf[best].name;
        used[best] = 1;
    }
    return NULL;
}
/* a loaded Spirit Tracks message as dialogue_recent gives it (UTF-8, '\n' between lines, "\x01" +
 * '0'..'9' where the colour changes; other codes dropped); -1 if the file isn't loaded */
static int st_msg_text(int nf, int msg, char *out, int max) {
    for (int k = 0; k < g_nstl; k++) {
        if (g_stl[k].nf != nf) continue;
        u32 hdr = g_stl[k].hdr, nsec = rd32(hdr + 0xC), so = 0x20, inf = 0, dat = 0;
        for (u32 i = 0; i < nsec && i < 8; i++) {
            u32 mg = rd32(hdr + so), sz = rd32(hdr + so + 4);
            if (mg == 0x31464E49u) inf = hdr + so;
            if (mg == 0x31544144u) dat = hdr + so + 8;
            if (sz < 8) break;
            so += sz;
        }
        if (!inf || !dat) return -1;
        u32 n = rd16(inf + 8), esz = rd16(inf + 10);
        if ((u32)msg >= n) return -1;
        u32 p = dat + (rd32(inf + 0x10 + (u32)msg * esz) & ~1u);
        int o = 0;
        while (o < max - 8) {
            u16 v = (u16)rd16(p);
            if (!v) break;
            if (v == 0x1A) {   /* a code: length, group, type, data; group 0xFF type 0 = colour */
                int len = rd8(p + 2);
                if (rd8(p + 3) == 0xFF && rd16(p + 4) == 0 && len >= 8) { out[o++] = 1; out[o++] = (char)('0' + rd16(p + 6) % 10); }
                if (rd8(p + 3) == 0xFE && rd16(p + 4) == 0) {   /* the player's name: gSaveManager +0x21C +6 (Rev 0 020b6288, Rev 1 020b62d0) */
                    u32 nm = (g_gen_rom_version ? 0x020B62D0u : 0x020B6288u) + 0x222;
                    for (int i = 0; i < 16 && o < max - 8; i++) {
                        u16 ch = (u16)rd16(nm + 2 * i);
                        if (!ch) break;
                        if (ch < 0x80) out[o++] = (char)ch;
                        else if (ch < 0x800) { out[o++] = (char)(0xC0 | ch >> 6); out[o++] = (char)(0x80 | (ch & 63)); }
                        else { out[o++] = (char)(0xE0 | ch >> 12); out[o++] = (char)(0x80 | ((ch >> 6) & 63)); out[o++] = (char)(0x80 | (ch & 63)); }
                    }
                }
                p += (u32)((len < 4 ? 4 : len) + 1) & ~1u;
                continue;
            }
            if (v < 0x80) out[o++] = (char)v;
            else if (v < 0x800) { out[o++] = (char)(0xC0 | v >> 6); out[o++] = (char)(0x80 | (v & 63)); }
            else { out[o++] = (char)(0xE0 | v >> 12); out[o++] = (char)(0x80 | ((v >> 6) & 63)); out[o++] = (char)(0x80 | (v & 63)); }
            p += 2;
        }
        out[o] = 0;
        return msg;
    }
    return -1;
}

/* a loaded Spirit Tracks message as the game will read it (control.c "dlg st:<file> <msg>");
 * returns 1 if it is a rewritten one (in port memory), 0 if the game's own, -1 if the file isn't
 * loaded */
static int st_debug_text(const char *file, int msg, char *out, int max) {
    int o = 0;
    out[0] = 0;
    for (int k = 0; k < g_nstl; k++) {
        if (strcmp(g_stf[g_stl[k].nf].name, file)) continue;
        u32 hdr = g_stl[k].hdr, nsec = rd32(hdr + 0xC), so = 0x20, inf = 0, dat = 0;
        for (u32 i = 0; i < nsec && i < 8; i++) {
            u32 mg = rd32(hdr + so), sz = rd32(hdr + so + 4);
            if (mg == 0x31464E49u) inf = hdr + so;
            if (mg == 0x31544144u) dat = hdr + so + 8;
            if (sz < 8) break;
            so += sz;
        }
        if (!inf || !dat) return -1;
        u32 n = rd16(inf + 8), esz = rd16(inf + 10);
        if ((u32)msg >= n) return -1;
        u32 p = dat + (rd32(inf + 0x10 + (u32)msg * esz) & ~1u);
        int ours = p >= PORTMEM_BASE;
        while (o < max - 16) {
            u16 v = (u16)rd16(p);
            if (!v) break;
            if (v == 0x1A) {
                u32 len = rd8(p + 2) < 4 ? 4 : rd8(p + 2);
                o += snprintf(out + o, (size_t)(max - o), "{");
                for (u32 j = 2; j < len && o < max - 8; j++) o += snprintf(out + o, (size_t)(max - o), "%02x", rd8(p + j));
                o += snprintf(out + o, (size_t)(max - o), "}");
                p += (len + 1) & ~1u;
                continue;
            }
            if (v == '\n') out[o++] = '|';
            else if (v < 0x80) out[o++] = (char)v;
            else if (v < 0x800) { out[o++] = (char)(0xC0 | v >> 6); out[o++] = (char)(0x80 | (v & 63)); }
            else { out[o++] = (char)(0xE0 | v >> 12); out[o++] = (char)(0x80 | ((v >> 6) & 63)); out[o++] = (char)(0x80 | (v & 63)); }
            p += 2;
        }
        out[o] = 0;
        return ours;
    }
    return -1;
}
