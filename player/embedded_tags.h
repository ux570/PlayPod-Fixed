/* Song tags and embedded cover from the start of a file (pure: host-tested in tests/host_test.c).
 * MP3: ID3v2.2 / 2.3 / 2.4 (TIT2 TPE1 TALB APIC, TT2 TP1 TAL PIC). FLAC: VORBIS_COMMENT and PICTURE blocks.
 * Text comes out as UTF-8 with control characters as spaces. The picture is located inside the given buffer
 * (offset + length), never copied. Names from the path when a file has no tags: "Artist/Album/07 Title.mp3". */
#ifndef VM_TAGS_H
#define VM_TAGS_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>

typedef struct {
    char title[128], artist[96], album[96];
    size_t pic_at, pic_len;   /* picture bytes inside the buffer (pic_len 0 = none) */
    int pic_png;              /* 1 PNG, 0 JPEG */
    int pic_cut;              /* the tag says there is a picture, but the buffer ended first */
} vm_tags;

static void vt_put(char *o, size_t n, size_t *k, uint32_t c) {
    if (c < 0x20 || c == 0x7F) c = ' ';
    char u[4]; size_t m;
    if (c < 0x80) { u[0] = (char)c; m = 1; }
    else if (c < 0x800) { u[0] = (char)(0xC0 | c >> 6); u[1] = (char)(0x80 | (c & 63)); m = 2; }
    else if (c < 0x10000) { u[0] = (char)(0xE0 | c >> 12); u[1] = (char)(0x80 | (c >> 6 & 63)); u[2] = (char)(0x80 | (c & 63)); m = 3; }
    else { u[0] = (char)(0xF0 | c >> 18); u[1] = (char)(0x80 | (c >> 12 & 63)); u[2] = (char)(0x80 | (c >> 6 & 63)); u[3] = (char)(0x80 | (c & 63)); m = 4; }
    if (*k + m < n) { memcpy(o + *k, u, m); *k += m; }
}
static void vt_trim(char *o) {
    size_t n = strlen(o), a = 0;
    while (n && (o[n - 1] == ' ')) o[--n] = 0;
    while (o[a] == ' ') a++;
    if (a) memmove(o, o + a, n - a + 1);
}
/* ID3 text frame body (encoding byte first) -> UTF-8. Only the first of several values. */
static void vt_text(const uint8_t *p, size_t len, char *o, size_t n) {
    size_t k = 0; o[0] = 0;
    if (!len || !n) return;
    uint8_t enc = p[0]; p++; len--;
    if (enc == 0) { for (size_t i = 0; i < len && p[i]; i++) vt_put(o, n, &k, p[i]); }
    else if (enc == 3) {                                  /* UTF-8: copy, cut at a NUL, drop broken tails */
        for (size_t i = 0; i < len && p[i] && k + 1 < n; i++) o[k++] = (char)(p[i] < 0x20 || p[i] == 0x7F ? ' ' : p[i]);
        while (k && ((unsigned char)o[k - 1] & 0xC0) == 0x80) { size_t j = k; while (j && ((unsigned char)o[j - 1] & 0xC0) == 0x80) j--; if (!j) { k = 0; break; }
            unsigned char lead = (unsigned char)o[j - 1]; size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2; if (k - (j - 1) < need) k = j - 1; break; }
    } else {                                              /* UTF-16 with BOM (1) or big-endian (2) */
        int be = enc == 2;
        size_t i = 0;
        if (enc == 1 && len >= 2) { if (p[0] == 0xFE && p[1] == 0xFF) { be = 1; i = 2; } else if (p[0] == 0xFF && p[1] == 0xFE) { be = 0; i = 2; } }
        for (; i + 1 < len; i += 2) {
            uint32_t c = be ? (uint32_t)(p[i] << 8 | p[i + 1]) : (uint32_t)(p[i + 1] << 8 | p[i]);
            if (!c) break;
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < len) {
                uint32_t d = be ? (uint32_t)(p[i + 2] << 8 | p[i + 3]) : (uint32_t)(p[i + 3] << 8 | p[i + 2]);
                if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i += 2; } else c = '?';
            } else if (c >= 0xD800 && c < 0xE000) c = '?';
            vt_put(o, n, &k, c);
        }
    }
    o[k] = 0; vt_trim(o);
}
static uint32_t vt_ss(const uint8_t *b) { return (uint32_t)(b[0] & 0x7F) << 21 | (uint32_t)(b[1] & 0x7F) << 14 | (uint32_t)(b[2] & 0x7F) << 7 | (b[3] & 0x7F); }
static uint32_t vt_be(const uint8_t *b) { return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]; }
static uint32_t vt_le(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }

/* Size of the ID3v2 tag at the start of a file (header included), 0 = none. Needs 10 bytes. */
static size_t vm_id3_size(const uint8_t *b, size_t n) {
    if (n < 10 || memcmp(b, "ID3", 3) || b[3] < 2 || b[3] > 4 || (b[6] | b[7] | b[8] | b[9]) & 0x80) return 0;
    return 10 + vt_ss(b + 6) + ((b[5] & 0x10) ? 10 : 0);
}
static void vt_picture(vm_tags *t, const uint8_t *base, const uint8_t *p, size_t len, int v22) {
    /* APIC: enc, mime\0, type, desc\0(enc), data. PIC (2.2): enc, fmt[3], type, desc\0, data. */
    if (len < 4 || t->pic_len) return;
    uint8_t enc = p[0]; size_t i = 1; int png = 0;
    if (v22) { png = !memcmp(p + 1, "PNG", 3); i = 4; }
    else { const uint8_t *m = p + 1; while (i < len && p[i]) i++; png = (i - 1 >= 9 && !memcmp(m, "image/png", 9)); i++; }
    if (i >= len) return;
    i++;                                                   /* picture type */
    if (enc == 1 || enc == 2) { while (i + 1 < len && (p[i] || p[i + 1])) i += 2; i += 2; }
    else { while (i < len && p[i]) i++; i++; }
    if (i + 8 > len) return;
    const uint8_t *d = p + i; size_t dl = len - i;
    int jpg = d[0] == 0xFF && d[1] == 0xD8, isp = !memcmp(d, "\x89PNG", 4);
    if (!jpg && !isp) return;
    (void)png;
    t->pic_at = (size_t)(d - base); t->pic_len = dl; t->pic_png = isp;
}
/* Parses an ID3v2 tag held whole in b[0..n). Returns 0 if one was found. */
static int vm_id3(const uint8_t *b, size_t n, vm_tags *t) {
    size_t total = vm_id3_size(b, n);
    if (!total) return -1;
    int v = b[3];
    size_t end = total < n ? total : n, i = 10;
    if (v == 3 && (b[5] & 0x40) && i + 4 <= end) i += 4 + vt_be(b + i);   /* extended header (v2.3) */
    if (v == 4 && (b[5] & 0x40) && i + 4 <= end) i += vt_ss(b + i);
    while (i + (v == 2 ? 6 : 10) <= end) {
        const uint8_t *f = b + i; size_t fl, h = v == 2 ? 6 : 10;
        if (!f[0]) break;                                  /* padding */
        fl = v == 2 ? (size_t)(f[3] << 16 | f[4] << 8 | f[5]) : v == 4 ? vt_ss(f + 4) : vt_be(f + 4);
        if (fl > total) break;
        const uint8_t *body = f + h;
        size_t have = i + h + fl <= end ? fl : (end > i + h ? end - (i + h) : 0);
        int compressed = v == 4 ? (f[9] & 0x0E) != 0 : v == 3 ? (f[9] & 0xC0) != 0 : 0;
        if (!compressed) {
            if (v == 2) {
                if (!memcmp(f, "TT2", 3)) vt_text(body, have, t->title, sizeof t->title);
                else if (!memcmp(f, "TP1", 3)) vt_text(body, have, t->artist, sizeof t->artist);
                else if (!memcmp(f, "TAL", 3)) vt_text(body, have, t->album, sizeof t->album);
                else if (!memcmp(f, "PIC", 3)) { if (have < fl) t->pic_cut = 1; else vt_picture(t, b, body, have, 1); }
            } else {
                if (!memcmp(f, "TIT2", 4)) vt_text(body, have, t->title, sizeof t->title);
                else if (!memcmp(f, "TPE1", 4)) vt_text(body, have, t->artist, sizeof t->artist);
                else if (!memcmp(f, "TALB", 4)) vt_text(body, have, t->album, sizeof t->album);
                else if (!memcmp(f, "APIC", 4)) { if (have < fl) t->pic_cut = 1; else vt_picture(t, b, body, have, 0); }
            }
        }
        i += h + fl;
    }
    return 0;
}
/* FLAC metadata blocks held in b[0..n). Returns 0 if the file is FLAC. Sets *need when a block runs past n. */
static int vm_flac(const uint8_t *b, size_t n, vm_tags *t, size_t *need) {
    if (n < 4 || memcmp(b, "fLaC", 4)) return -1;
    size_t i = 4;
    *need = 0;
    while (i + 4 <= n) {
        int last = b[i] & 0x80, type = b[i] & 0x7F;
        size_t len = (size_t)(b[i + 1] << 16 | b[i + 2] << 8 | b[i + 3]);
        const uint8_t *p = b + i + 4;
        if (i + 4 + len > n) { *need = i + 4 + len; if (type == 6) t->pic_cut = 1; break; }
        if (type == 4 && len >= 8) {                       /* VORBIS_COMMENT (little-endian lengths) */
            size_t j = 4 + vt_le(p), cnt;
            if (j + 4 <= len) {
                cnt = vt_le(p + j); j += 4;
                for (size_t c = 0; c < cnt && j + 4 <= len; c++) {
                    size_t cl = vt_le(p + j); j += 4;
                    if (j + cl > len) break;
                    const char *s = (const char *)p + j;
                    char *dst = NULL; size_t cap = 0, skip = 0;
                    if (cl > 6 && !strncmp(s, "TITLE=", 6)) { dst = t->title; cap = sizeof t->title; skip = 6; }
                    else if (cl > 7 && !strncmp(s, "ARTIST=", 7)) { dst = t->artist; cap = sizeof t->artist; skip = 7; }
                    else if (cl > 6 && !strncmp(s, "ALBUM=", 6)) { dst = t->album; cap = sizeof t->album; skip = 6; }
                    else if (cl > 6 && (s[0] | 32) == 't' && !strncmp(s + 1, "itle=", 5)) { dst = t->title; cap = sizeof t->title; skip = 6; }
                    else if (cl > 7 && (s[0] | 32) == 'a' && !strncmp(s + 1, "rtist=", 6)) { dst = t->artist; cap = sizeof t->artist; skip = 7; }
                    else if (cl > 6 && (s[0] | 32) == 'a' && !strncmp(s + 1, "lbum=", 5)) { dst = t->album; cap = sizeof t->album; skip = 6; }
                    if (dst && !dst[0]) {
                        size_t k = 0;
                        for (size_t q = skip; q < cl && k + 1 < cap; q++) dst[k++] = (char)((unsigned char)s[q] < 0x20 ? ' ' : s[q]);
                        dst[k] = 0; vt_trim(dst);
                    }
                    j += cl;
                }
            }
        } else if (type == 6 && len > 32 && !t->pic_len) {  /* PICTURE (big-endian lengths) */
            size_t j = 4, ml = vt_be(p + j); j += 4 + ml;
            if (j + 4 <= len) { size_t dl = vt_be(p + j); j += 4 + dl + 16; }
            if (j + 4 <= len) {
                size_t pl = vt_be(p + j); j += 4;
                if (j + pl <= len && pl > 8) {
                    const uint8_t *d = p + j;
                    if ((d[0] == 0xFF && d[1] == 0xD8) || !memcmp(d, "\x89PNG", 4)) { t->pic_at = (size_t)(d - b); t->pic_len = pl; t->pic_png = d[0] == 0x89; }
                }
            }
        }
        i += 4 + len;
        if (last) break;
    }
    return 0;
}
/* Names from the path "Artist/Album/07 - Title.mp3" (relative to the share) when a tag is missing. */
static void vm_path_names(const char *rel, vm_tags *t) {
    const char *slash = strrchr(rel, '/'), *file = slash ? slash + 1 : rel;
    char name[sizeof t->title]; snprintf(name, sizeof name, "%s", file);
    char *dot = strrchr(name, '.'); if (dot) *dot = 0;
    char *p = name;
    while (*p >= '0' && *p <= '9') p++;                    /* "07", "07.", "07 -", "1-07" */
    if (p != name) { if (*p == '-' && p[1] >= '0' && p[1] <= '9') { p++; while (*p >= '0' && *p <= '9') p++; }
        while (*p == ' ' || *p == '.' || *p == '-' || *p == '_') p++;
        if (!*p) p = name; }
    if (!t->artist[0] && slash) {                          /* the top folder */
        const char *s2 = strchr(rel, '/');
        size_t al = (size_t)(s2 - rel); if (al >= sizeof t->artist) al = sizeof t->artist - 1;
        memcpy(t->artist, rel, al); t->artist[al] = 0;
    }
    if (t->artist[0]) {                                    /* "Artist - 05 - Title" -> "Title" */
        size_t al = strlen(t->artist);
        if (!strncmp(p, t->artist, al) && !strncmp(p + al, " - ", 3)) {
            char *q = p + al + 3, *digits = q;
            while (*q >= '0' && *q <= '9') q++;
            if (q != digits) while (*q == ' ' || *q == '-' || *q == '.') q++;
            if (*q) p = q;
        }
    }
    if (!t->title[0]) snprintf(t->title, sizeof t->title, "%s", *p ? p : name);
    if (!t->album[0] && slash) {                           /* the folder the file is in, below the top one */
        const char *s2 = strchr(rel, '/');
        if (s2 && s2 != slash) { size_t l = (size_t)(slash - s2 - 1); const char *a = strrchr(s2, '/'); (void)a;
            const char *start = slash - 1; while (start > s2 && *start != '/') start--; if (*start == '/') start++;
            l = (size_t)(slash - start); if (l >= sizeof t->album) l = sizeof t->album - 1; memcpy(t->album, start, l); t->album[l] = 0; }
    }
    for (char *q = t->title; *q; q++) if (*q == '_') *q = ' ';
    vt_trim(t->title);
}
#endif
