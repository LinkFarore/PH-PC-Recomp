/* Files in the game's ROM (NitroFS), for port features that read the game's own
 * data at run time (map object lists, the dialogue font). Nothing read here is
 * stored or shipped. */
#include "rt.h"
#include "romfs.h"

static u32 r32(u32 o) { u32 v; memcpy(&v, g_rom + o, 4); return v; }
static u16 r16(u32 o) { u16 v; memcpy(&v, g_rom + o, 2); return v; }

/* walks the directory tree; for each entry calls fn(path, file id or -1 for a dir) */
static int lookup_dir(u32 fnt, u32 dir, const char *path, int *out_dir) {
    /* path: "a/b/c" relative to dir; returns file id, or -1; a trailing directory
     * is returned in out_dir */
    const char *slash = strchr(path, '/');
    size_t want = slash ? (size_t)(slash - path) : strlen(path);
    u32 ent = fnt + 8 * (dir & 0xFFF);
    u32 p = fnt + r32(ent);
    int fid = r16(ent + 4);
    for (;;) {
        u8 t = g_rom[p++];
        if (!t) return -1;
        u32 n = t & 0x7F;
        int match = n == want && !memcmp(g_rom + p, path, n);
        p += n;
        if (t & 0x80) {
            u16 sub = r16(p); p += 2;
            if (match) {
                if (!slash || !slash[1]) { if (out_dir) *out_dir = sub; return -2; }
                return lookup_dir(fnt, sub, slash + 1, out_dir);
            }
        } else {
            if (match && !slash) return fid;
            fid++;
        }
    }
}

const u8 *romfs_file(const char *path, u32 *size) {
    if (!g_rom || g_rom_size < 0x200) return NULL;
    u32 fnt = r32(0x40), fat = r32(0x48);
    int fid = lookup_dir(fnt, 0xF000, path, NULL);
    if (fid < 0) return NULL;
    u32 a = r32(fat + 8 * (u32)fid), b = r32(fat + 8 * (u32)fid + 4);
    if (b < a || b > g_rom_size) return NULL;
    if (size) *size = b - a;
    return g_rom + a;
}

int romfs_list(const char *dirpath, void (*fn)(const char *name, void *ctx), void *ctx) {
    if (!g_rom || g_rom_size < 0x200) return 0;
    u32 fnt = r32(0x40);
    int dir = -1;
    if (lookup_dir(fnt, 0xF000, dirpath, &dir) != -2 || dir < 0) return 0;
    u32 p = fnt + r32(fnt + 8 * ((u32)dir & 0xFFF));
    int n = 0;
    for (;;) {
        u8 t = g_rom[p++];
        if (!t) break;
        u32 len = t & 0x7F;
        char name[128];
        memcpy(name, g_rom + p, len); name[len] = 0;
        p += len;
        if (t & 0x80) p += 2;
        else { fn(name, ctx); n++; }
    }
    return n;
}

/* LZ77 type 0x10 */
u8 *lz10_decode(const u8 *d, u32 n, u32 *out_n) {
    if (n < 4 || d[0] != 0x10) return NULL;
    u32 size = (u32)d[1] | (u32)d[2] << 8 | (u32)d[3] << 16, p = 4, o = 0;
    u8 *out = malloc(size ? size : 1);
    while (o < size && p < n) {
        u8 f = d[p++];
        for (int b = 0; b < 8 && o < size; b++) {
            if (f & (0x80 >> b)) {
                if (p + 1 >= n) { free(out); return NULL; }
                u32 v = (u32)d[p] << 8 | d[p + 1]; p += 2;
                u32 len = (v >> 12) + 3, off = (v & 0xFFF) + 1;
                if (off > o) { free(out); return NULL; }
                for (u32 k = 0; k < len && o < size; k++, o++) out[o] = out[o - off];
            } else {
                if (p >= n) { free(out); return NULL; }
                out[o++] = d[p++];
            }
        }
    }
    *out_n = o;
    return out;
}

/* NARC: the i-th member */
const u8 *narc_member(const u8 *d, u32 n, int i, u32 *size) {
    if (n < 0x10 || memcmp(d, "NARC", 4)) return NULL;
    u32 p = (u32)d[0xC] | (u32)d[0xD] << 8;
    u32 fatb = 0, gmif = 0;
    while (p + 8 <= n) {
        u32 sz; memcpy(&sz, d + p + 4, 4);
        if (!memcmp(d + p, "BTAF", 4)) fatb = p;
        if (!memcmp(d + p, "GMIF", 4)) gmif = p;
        if (sz < 8) break;
        p += sz;
    }
    if (!fatb || !gmif) return NULL;
    u16 cnt; memcpy(&cnt, d + fatb + 8, 2);
    if (i < 0 || i >= cnt) return NULL;
    u32 a, b; memcpy(&a, d + fatb + 12 + 8 * i, 4); memcpy(&b, d + fatb + 16 + 8 * i, 4);
    if (gmif + 8 + b > n || b < a) return NULL;
    *size = b - a;
    return d + gmif + 8 + a;
}
int narc_count(const u8 *d, u32 n) {
    if (n < 0x10 || memcmp(d, "NARC", 4)) return 0;
    u32 p = (u32)d[0xC] | (u32)d[0xD] << 8;
    while (p + 8 <= n) {
        u32 sz; memcpy(&sz, d + p + 4, 4);
        if (!memcmp(d + p, "BTAF", 4)) { u16 c; memcpy(&c, d + p + 8, 2); return c; }
        if (sz < 8) break;
        p += sz;
    }
    return 0;
}
