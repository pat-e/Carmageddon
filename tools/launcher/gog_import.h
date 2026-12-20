/*
 * CD-ROM and GOG Carmageddon Max Pack importer (cross-platform Linux + Windows).
 *
 * Included by launcher.c. Imports only the game assets dethrace needs
 * (DATA/ and MUSIC/) from:
 *   - mounted or installed CD folders and ISO/BIN/CUE/GOG images,
 *   - an already-installed GOG Max Pack folder (CARMA/ and CARSPLAT/), or
 *   - the GOG offline Inno Setup .exe installer, unpacked in-process by the
 *     built-in extractor in inno_extract.h (no external innoextract needed).
 *
 * Extracts cutscenes (*.SMK) and default keymaps directly from GAME.GOG /
 * SPLAT.GOG (ISO9660 inside MODE1/2352), preserves existing DATA/SAVEGAME/,
 * imports CD audio and full Ogg Vorbis or WAV tracks (optionally filling Splat Pack's silent
 * Track05-08 stubs from Carmageddon), and optionally applies the WASD keymap.
 */
#ifndef GOG_IMPORT_H
#define GOG_IMPORT_H

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define GOG_FSEEK64(f, o) _fseeki64((f), (__int64)(o), SEEK_SET)
#else
#include <sys/types.h>
#include <unistd.h>
#define GOG_FSEEK64(f, o) fseeko((f), (off_t)(o), SEEK_SET)
#endif

#include "inno_extract.h"

#define GOG_MIN_REAL_TRACK_BYTES 65536

typedef void (*GogProgressFn)(void* user, float progress, const char* stage);

typedef struct {
    const char* source;        /* CD or GOG source path */
    const char* dest_root;     /* package root where data/ will be created */
    int apply_wasd;            /* 1 = rewrite KEYMAP_0.TXT / DKEYMAP0.TXT to WASD */
    int fill_splat_music;      /* 1 = fill Splat Pack's silent Track05-08 from Carmageddon */
    GogProgressFn progress_cb; /* optional progress callback */
    void* progress_user;
} GogImportOptions;

typedef struct {
    int ok;
    int games_imported;
    int carma_ok;
    int splat_ok;
    int files_copied;
    int iso_files;
    int music_tracks;
    int no_music, restored, censored, unconfirmed, fixed_voodoo, patch;
    char message[512];
} GogImportResult;

/* ------------------------------------------------------------------------- */
/* Internal helpers                                                           */
/* ------------------------------------------------------------------------- */

static int gog_strcasecmp(const char* a, const char* b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) {
            return ca - cb;
        }
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static void gog_upper(char* name) {
    for (; *name; ++name) *name = (char)toupper((unsigned char)*name);
}

static void gog_normalize_slashes(char* s) {
    for (; *s; s++) {
        if (*s == '\\') {
            *s = '/';
        }
    }
}

static void gog_strip_trailing_slashes(char* s) {
    size_t n = strlen(s);
    while (n > 1 && (s[n - 1] == '/' || s[n - 1] == '\\')) {
        if (n == 3 && s[1] == ':') {
            break; /* keep "C:/" */
        }
        s[--n] = '\0';
    }
}

static int gog_is_dir(const char* p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static int gog_same_path(const char* src, const char* dst) {
#ifdef _WIN32
    char a[MAX_PATH_LEN], b[MAX_PATH_LEN];
    return _fullpath(a, src, sizeof(a)) && _fullpath(b, dst, sizeof(b)) && !gog_strcasecmp(a, b);
#else
    struct stat a, b;
    return !stat(src, &a) && !stat(dst, &b) && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
#endif
}

static int gog_is_file(const char* p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int64_t gog_file_size(const char* p) {
    struct stat st;
    if (stat(p, &st) != 0) {
        return -1;
    }
    return (int64_t)st.st_size;
}

static int gog_mkdirs(const char* path) {
    char tmp[MAX_PATH_LEN];
    size_t i;
    snprintf(tmp, sizeof(tmp), "%s", path);
    gog_normalize_slashes(tmp);
    for (i = 1; tmp[i]; i++) {
        if (tmp[i] == '/') {
            if (i == 2 && tmp[1] == ':') {
                continue;
            }
            tmp[i] = '\0';
            if (!gog_is_dir(tmp) && MKDIR(tmp) != 0 && errno != EEXIST) {
                return -1;
            }
            tmp[i] = '/';
        }
    }
    if (!gog_is_dir(tmp) && MKDIR(tmp) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

static int gog_make_parent_dirs(const char* filepath) {
    char tmp[MAX_PATH_LEN];
    char* slash;
    snprintf(tmp, sizeof(tmp), "%s", filepath);
    gog_normalize_slashes(tmp);
    slash = strrchr(tmp, '/');
    if (!slash || slash == tmp) {
        return 0;
    }
    *slash = '\0';
    return gog_mkdirs(tmp);
}

static int gog_find_ci(const char* dir, const char* wanted, char* out, size_t out_size) {
    DIR* d;
    struct dirent* e;
    if (!dir || !dir[0] || !gog_is_dir(dir)) {
        return 0;
    }
    d = opendir(dir);
    if (!d) {
        return 0;
    }
    while ((e = readdir(d)) != NULL) {
        if (gog_strcasecmp(e->d_name, wanted) == 0) {
            int n = snprintf(out, out_size, "%s/%s", dir, e->d_name);
            closedir(d);
            return n > 0 && (size_t)n < out_size;
        }
    }
    closedir(d);
    return 0;
}

static FILE* gog_fopen_write(const char* path) {
    FILE* f = fopen(path, "wb");
    if (!f) {
        /* Clear read-only permissions/attributes (e.g. files extracted from an ISO mount)
           and remove before retrying so re-importing over an existing data/ folder works. */
#ifdef _WIN32
        SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
#else
        chmod(path, 0644);
#endif
        remove(path);
        f = fopen(path, "wb");
    }
    return f;
}

static int gog_copy_file(const char* src, const char* dst, unsigned char* buf, size_t buf_size) {
    FILE* in;
    FILE* out;
    size_t n;
    int ok = 1;
    if (gog_make_parent_dirs(dst) != 0) {
        return -1;
    }
    in = fopen(src, "rb");
    if (!in) {
        return -1;
    }
    out = gog_fopen_write(dst);
    if (!out) {
        fclose(in);
        return -1;
    }
    while ((n = fread(buf, 1, buf_size, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            ok = 0;
            break;
        }
    }
    if (ferror(in)) {
        ok = 0;
    }
    fclose(in);
    if (fclose(out) != 0) {
        ok = 0;
    }
    return ok ? 0 : -1;
}

#include "cd_data.h"

static void gog_rmtree(const char* path) {
    DIR* d = opendir(path);
    struct dirent* e;
    if (!d) {
        remove(path);
        return;
    }
    while ((e = readdir(d)) != NULL) {
        char child[MAX_PATH_LEN];
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
        if (gog_is_dir(child)) {
            gog_rmtree(child);
        } else {
            remove(child);
        }
    }
    closedir(d);
    rmdir(path);
}

static void gog_report(const GogImportOptions* opt, float p, const char* fmt, ...) {
    char msg[256];
    va_list ap;
    if (!opt || !opt->progress_cb) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (p < 0.0f) {
        p = 0.0f;
    }
    if (p > 1.0f) {
        p = 1.0f;
    }
    opt->progress_cb(opt->progress_user, p, msg);
}

/* ------------------------------------------------------------------------- */
/* ISO9660 / MODE1-2352 extraction for GAME.GOG / SPLAT.GOG                   */
/* ------------------------------------------------------------------------- */

typedef struct {
    FILE* fh;
    int sector_size;
    int data_offset;
    const char* dst_game_dir;
    int extracted;
    int standalone;
    int failed;
    char err[256];
} IsoCtx;

static uint32_t gog_le32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int iso_read_sector(IsoCtx* ctx, uint32_t lba, unsigned char out[2048]) {
    int64_t off = (int64_t)lba * (int64_t)ctx->sector_size + (int64_t)ctx->data_offset;
    if (GOG_FSEEK64(ctx->fh, off) != 0) {
        return -1;
    }
    return fread(out, 1, 2048, ctx->fh) == 2048 ? 0 : -1;
}

static int iso_extract_file(IsoCtx* ctx, uint32_t lba, uint32_t len, const char* out_path) {
    unsigned char sec[2048];
    FILE* out;
    uint32_t rem = len;
    uint32_t cur = lba;
    if (gog_make_parent_dirs(out_path) != 0) {
        snprintf(ctx->err, sizeof(ctx->err), "Could not create directory for %s", out_path);
        return -1;
    }
    out = gog_fopen_write(out_path);
    if (!out) {
        snprintf(ctx->err, sizeof(ctx->err), "Could not write %s", out_path);
        return -1;
    }
    while (rem > 0) {
        uint32_t take = rem < 2048 ? rem : 2048;
        if (iso_read_sector(ctx, cur, sec) != 0) {
            fclose(out);
            snprintf(ctx->err, sizeof(ctx->err), "Unexpected EOF reading disc image");
            return -1;
        }
        if (fwrite(sec, 1, take, out) != take) {
            fclose(out);
            snprintf(ctx->err, sizeof(ctx->err), "Write failed for %s", out_path);
            return -1;
        }
        rem -= take;
        cur++;
    }
    if (fclose(out) != 0) {
        snprintf(ctx->err, sizeof(ctx->err), "Could not flush %s", out_path);
        return -1;
    }
    ctx->extracted++;
    return 0;
}

static void iso_walk(IsoCtx* ctx, uint32_t lba, uint32_t length, const char* prefix, int depth) {
    unsigned char* buf;
    uint32_t nsec, s, pos;
    if (ctx->failed || depth > 12 || length == 0 || length > 4u * 1024u * 1024u) {
        return;
    }
    nsec = (length + 2047u) / 2048u;
    buf = (unsigned char*)malloc((size_t)nsec * 2048u);
    if (!buf) {
        ctx->failed = 1;
        snprintf(ctx->err, sizeof(ctx->err), "Out of memory reading disc image");
        return;
    }
    for (s = 0; s < nsec; s++) {
        if (iso_read_sector(ctx, lba + s, buf + (size_t)s * 2048u) != 0) {
            free(buf);
            ctx->failed = 1;
            snprintf(ctx->err, sizeof(ctx->err), "Read error in disc image directory");
            return;
        }
    }
    pos = 0;
    while (pos < length && !ctx->failed) {
        uint8_t rec_len = buf[pos];
        const unsigned char* rec;
        uint32_t flba, flen;
        uint8_t flags, nlen;
        char name[256];
        char* semi;
        size_t slen;
        if (rec_len == 0) {
            pos = ((pos / 2048u) + 1u) * 2048u;
            continue;
        }
        if (pos + rec_len > length || rec_len < 34) {
            break;
        }
        rec = buf + pos;
        pos += rec_len;
        flba = gog_le32(rec + 2);
        flen = gog_le32(rec + 10);
        flags = rec[25];
        nlen = rec[32];
        if (nlen == 0 || 33 + nlen > rec_len) {
            continue;
        }
        if (nlen == 1 && (rec[33] == 0x00 || rec[33] == 0x01)) {
            continue;
        }
        if (memchr(rec + 33, 0, nlen)) continue;
        memcpy(name, rec + 33, nlen);
        name[nlen] = '\0';
        semi = strchr(name, ';');
        if (semi) {
            *semi = '\0';
        }
        slen = strlen(name);
        while (slen > 0 && name[slen - 1] == '.') {
            name[--slen] = '\0';
        }
        if (!slen || strpbrk(name, "/\\:") || name[slen - 1] == ' ') {
            ctx->failed = 1;
            snprintf(ctx->err, sizeof(ctx->err), "Invalid filename in disc image");
            break;
        }
        gog_upper(name);
        /* Keep optional game wrappers when staging a standalone image.
         * Redirect CD-root movies to the location expected by dethrace. */
        const char* inner = prefix;
        if (depth && strncmp(prefix, "DATA", 4)) {
            inner = strchr(prefix, '/');
            inner = inner ? inner + 1 : "";
        }
        if (!*inner) {
            if (!(flags & 2)) continue;
            if (!strcmp(name, "CUTSCENE")) strcpy(name, "DATA/CUTSCENE");
            else if (strcmp(name, "DATA") && !(depth == 0 && ctx->standalone &&
                     (!strcmp(name, "CARMA") || !strcmp(name, "SPLAT") || !strcmp(name, "CARSPLAT"))))
                continue;
        } else if (!strcmp(inner, "DATA") && (!strcmp(name, "SAVEGAME") || !strcmp(name, "PATHS.TXT"))) {
            continue;
        }
        if (flags & 2) {
            char next_prefix[MAX_PATH_LEN];
            snprintf(next_prefix, sizeof(next_prefix), "%s%s%s", prefix, depth ? "/" : "", name);
            iso_walk(ctx, flba, flen, next_prefix, depth + 1);
        } else {
            char out_path[MAX_PATH_LEN];
            snprintf(out_path, sizeof(out_path), "%s/%s/%s", ctx->dst_game_dir, prefix, name);
            if (iso_extract_file(ctx, flba, flen, out_path) != 0) {
                ctx->failed = 1;
            }
        }
    }
    free(buf);
}

static int gog_extract_iso_data(const char* img_path, const char* dst_game_dir, int standalone, int* out_count, char* err, size_t err_size) {
    static const int layouts[3][2] = { { 2048, 0 }, { 2352, 16 }, { 2352, 24 } };
    IsoCtx ctx;
    unsigned char pvd[2048];
    int found = 0, i;
    uint32_t root_lba, root_len;

    memset(&ctx, 0, sizeof(ctx));
    ctx.fh = fopen(img_path, "rb");
    if (!ctx.fh) {
        snprintf(err, err_size, "Could not open %s", img_path);
        return -1;
    }
    ctx.dst_game_dir = dst_game_dir;
    ctx.standalone = standalone;

    for (i = 0; i < 3; i++) {
        ctx.sector_size = layouts[i][0];
        ctx.data_offset = layouts[i][1];
        if (iso_read_sector(&ctx, 16, pvd) == 0 && pvd[0] == 1 && memcmp(pvd + 1, "CD001", 5) == 0) {
            found = 1;
            break;
        }
    }
    if (!found) {
        fclose(ctx.fh);
        snprintf(err, err_size, "%s is not a valid ISO9660 / MODE1-2352 disc image", img_path);
        return -1;
    }

    root_lba = gog_le32(pvd + 156 + 2);
    root_len = gog_le32(pvd + 156 + 10);
    iso_walk(&ctx, root_lba, root_len, "", 0);
    fclose(ctx.fh);

    if (ctx.failed) {
        snprintf(err, err_size, "%s", ctx.err[0] ? ctx.err : "Failed extracting disc image");
        return -1;
    }
    if (out_count) {
        *out_count = ctx.extracted;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Recursive DATA/ copy                                                       */
/* ------------------------------------------------------------------------- */

/* CD placeholders may contain only whitespace or empty encoded lines.
 * Preserve installed PATHS.TXT files such as the one in GOG Splat Pack. */
static int gog_blank_paths(const char* path) {
    FILE* f = fopen(path, "rb");
    int c;
    if (!f) return 0;
    do {
        c = fgetc(f);
    } while (c == 0 || c == '@' || isspace(c));
    fclose(f);
    return c == EOF;
}

static int gog_count_dir_files(const char* dir, int depth) {
    DIR* d;
    struct dirent* e;
    int total = 0;
    if (depth >= 32) return 0;
    d = opendir(dir);
    if (!d) {
        return 0;
    }
    while ((e = readdir(d)) != NULL) {
        char p[MAX_PATH_LEN];
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        if (depth == 0 && gog_strcasecmp(e->d_name, "SAVEGAME") == 0) {
            continue;
        }
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        if (gog_is_dir(p)) {
            total += gog_count_dir_files(p, depth + 1);
        } else {
            total++;
        }
    }
    closedir(d);
    return total;
}

typedef struct {
    const GogImportOptions* opt;
    const char* label;
    float p_start;
    float p_span;
    int total;
    int videos;
    int done;
    unsigned char* buf;
    size_t buf_size;
    int failed;
    char err[256];
} CopyCtx;

static void gog_copy_dir_rec(CopyCtx* ctx, const char* src_dir, const char* dst_dir, int depth) {
    DIR* d;
    struct dirent* e;
    if (ctx->failed) {
        return;
    }
    if (gog_mkdirs(dst_dir) != 0) {
        ctx->failed = 1;
        snprintf(ctx->err, sizeof(ctx->err), "Could not create %s", dst_dir);
        return;
    }
    d = opendir(src_dir);
    if (!d) {
        ctx->failed = 1;
        snprintf(ctx->err, sizeof(ctx->err), "Could not open %s", src_dir);
        return;
    }
    while ((e = readdir(d)) != NULL && !ctx->failed) {
        char sp[MAX_PATH_LEN], dp[MAX_PATH_LEN];
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        if (depth == 0 && gog_strcasecmp(e->d_name, "SAVEGAME") == 0) {
            continue;
        }
        snprintf(sp, sizeof(sp), "%s/%s", src_dir, e->d_name);
        if (depth == 0 && !gog_strcasecmp(e->d_name, "PATHS.TXT") && gog_blank_paths(sp)) continue;
        if (ctx->videos && (strlen(e->d_name) < 4 || gog_strcasecmp(e->d_name + strlen(e->d_name) - 4, ".SMK")))
            continue;
        if (strlen(e->d_name) >= 12 && !gog_strcasecmp(e->d_name + strlen(e->d_name) - 12, ".numpad-orig")) continue;
        if (snprintf(dp, sizeof(dp), "%s/%s", dst_dir, e->d_name) >= (int)sizeof(dp)) {
            ctx->failed = 1;
            snprintf(ctx->err, sizeof(ctx->err), "Destination path too long");
            break;
        }
        gog_upper(dp + strlen(dst_dir) + 1);
        if (gog_is_dir(sp)) {
            if (gog_same_path(sp, ctx->opt->dest_root) || depth >= 32) {
                ctx->failed = 1;
                snprintf(ctx->err, sizeof(ctx->err), "Recursive or excessively deep source directory");
                break;
            }
            gog_copy_dir_rec(ctx, sp, dp, depth + 1);
        } else {
            if (gog_copy_file(sp, dp, ctx->buf, ctx->buf_size) != 0) {
                ctx->failed = 1;
                snprintf(ctx->err, sizeof(ctx->err), "Failed copying %s", e->d_name);
                break;
            }
            ctx->done++;
            if ((ctx->done % 64) == 0 || ctx->done == ctx->total) {
                float frac = ctx->total > 0 ? (float)ctx->done / (float)ctx->total : 1.0f;
                gog_report(ctx->opt, ctx->p_start + ctx->p_span * frac,
                    "Copying %s data (%d / %d)...", ctx->label, ctx->done, ctx->total);
            }
        }
    }
    closedir(d);
}

/* ------------------------------------------------------------------------- */
/* Music copy & WASD keymap rewrite                                           */
/* ------------------------------------------------------------------------- */

static int gog_real_track(const char* path, int ogg) {
    int64_t size = gog_file_size(path);
    if (size >= GOG_MIN_REAL_TRACK_BYTES) return 1;
    /* A simple signal can compress below 64 KiB. Check the final Ogg
     * page's sample count before treating it as one of GOG's stubs. */
    if (!ogg || size < 27) return 0;
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    unsigned char* data = malloc((size_t)size);
    int real = 0;
    if (data && fread(data, 1, (size_t)size, f) == (size_t)size) {
        for (int i = (int)size - 27; i >= 0; --i) {
            if (!memcmp(data + i, "OggS", 4) && (data[i + 5] & 4)) {
                real = !gog_le32(data + i + 10) && gog_le32(data + i + 6) >= 441000;
                break;
            }
        }
    }
    free(data);
    fclose(f);
    return real;
}

static const char* gog_music_track(const char* dir, int num, char* path) {
    for (int i = 0; i < 2; ++i) {
        char name[32];
        const char* ext = i ? "wav" : "ogg";
        snprintf(name, sizeof(name), "Track%02d.%s", num, ext);
        if (gog_find_ci(dir, name, path, MAX_PATH_LEN) && gog_is_file(path) && gog_real_track(path, !i))
            return ext;
    }
    return NULL;
}

static int gog_copy_music(const char* src_music, const char* dst_music, int fill,
    unsigned char* buf, size_t buf_size, int* out_tracks, char* err, size_t err_size) {
    if (gog_mkdirs(dst_music) != 0) {
        snprintf(err, err_size, "Could not create %s", dst_music);
        return -1;
    }
    for (int num = fill ? 5 : 2; num <= 8; ++num) {
        char src[MAX_PATH_LEN], dst[MAX_PATH_LEN];
        if (fill && gog_music_track(dst_music, num, dst)) continue;
        const char* ext = gog_music_track(src_music, num, src);
        if (!ext) continue;
        snprintf(dst, sizeof(dst), "%s/Track%02d.%s", dst_music, num, ext);
        if (gog_copy_file(src, dst, buf, buf_size) != 0) {
            snprintf(err, err_size, "Failed copying music track %02d", num);
            return -1;
        }
        char stale[32];
        snprintf(stale, sizeof(stale), "Track%02d.%s", num, ext[0] == 'o' ? "wav" : "ogg");
        if (gog_find_ci(dst_music, stale, dst, sizeof(dst)) && gog_is_file(dst)) {
#ifdef _WIN32
            SetFileAttributesA(dst, FILE_ATTRIBUTE_NORMAL);
#endif
            if (remove(dst)) {
                snprintf(err, err_size, "Failed removing old music track %02d", num);
                return -1;
            }
        }
        ++*out_tracks;
    }
    return 0;
}

static int gog_apply_wasd_keymap(const char* dst_data_dir, unsigned char* buf, size_t buf_size, char* err, size_t err_size) {
    static const char* names[2] = { "KEYMAP_0.TXT", "DKEYMAP0.TXT" };
    static const struct {
        int slot;
        int code;
    } changes[] = {
        { 48, 43 }, /* W - Accelerate */
        { 49, 39 }, /* S - Brake/reverse */
        { 46, 21 }, /* A - Turn left */
        { 47, 24 }, /* D - Turn right */
        { 51, 26 }, /* F - Look forward */
        { 59, 38 }, /* R - Recover */
        { 57, 51 }, /* RETURN - Action replay */
        { 36, 99 }, /* F9 - Sound on/off */
        { 25, 88 }, /* KP_7 - Dev arrow toggle */
        { 12, 44 }, /* X - Hold wheel */
        { 54, 64 }, /* INSERT - Pedestrians on/off */
    };
    int k;
    for (k = 0; k < 2; k++) {
        char path[MAX_PATH_LEN], backup[MAX_PATH_LEN];
        int vals[67];
        int count = 0, v;
        size_t j;
        FILE* f;
        if (!gog_find_ci(dst_data_dir, names[k], path, sizeof(path)) || !gog_is_file(path)) {
            continue;
        }
        f = fopen(path, "r");
        if (!f) {
            snprintf(err, err_size, "Could not read %s", path);
            return -1;
        }
        while (count < 67 && fscanf(f, "%d", &v) == 1) {
            vals[count++] = v;
        }
        fclose(f);
        if (count != 67) {
            snprintf(err, err_size, "%s: expected 67 keymap entries, got %d", names[k], count);
            return -1;
        }
        snprintf(backup, sizeof(backup), "%s.numpad-orig", path);
        if (!gog_is_file(backup)) {
            gog_copy_file(path, backup, buf, buf_size);
        }
        for (j = 0; j < sizeof(changes) / sizeof(changes[0]); j++) {
            vals[changes[j].slot] = changes[j].code;
        }
        f = gog_fopen_write(path);
        if (!f) {
            snprintf(err, err_size, "Could not write %s", path);
            return -1;
        }
        for (count = 0; count < 67; count++) {
            fprintf(f, "%d\r\n", vals[count]);
        }
        if (fclose(f) != 0) {
            snprintf(err, err_size, "Could not flush %s", path);
            return -1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Locating CARMA/CARSPLAT & unpacking the .exe installer                    */
/* ------------------------------------------------------------------------- */

static void gog_locate_games(const char* root, char* carma, char* splat) {
    static const char* wrappers[] = { "CARMA", "CARSPLAT", "SPLAT", NULL };
    char app[MAX_PATH_LEN], folder[MAX_PATH_LEN], data[MAX_PATH_LEN], races[MAX_PATH_LEN], probe[MAX_PATH_LEN];
    int i, pass;
    carma[0] = splat[0] = 0;
    for (pass = 0; pass < 2; ++pass) {
        const char* base = pass ? app : root;
        if (pass && !gog_find_ci(root, "app", app, sizeof(app))) break;
        for (i = 0; i < 4; ++i) {
            const char* name;
            char* dest;
            if (wrappers[i]) {
                if (!gog_find_ci(base, wrappers[i], folder, sizeof(folder))) continue;
            } else snprintf(folder, sizeof(folder), "%s", base);
            if (!gog_find_ci(folder, "DATA", data, sizeof(data))
                || !gog_find_ci(data, "GENERAL.TXT", probe, sizeof(probe))
                || !gog_find_ci(data, "RACES.TXT", probe, sizeof(probe))
                || !gog_find_ci(data, "RACES", races, sizeof(races)) || !gog_is_dir(races)) continue;
            name = strrchr(folder, '/');
            name = name ? name + 1 : folder;
            /* Match Harness_DetectGameMode even for renamed DOS installs. */
            dest = (gog_find_ci(races, "CASTLE.TXT", probe, sizeof(probe))
                || gog_find_ci(races, "CASTLE2.TXT", probe, sizeof(probe))
                || gog_find_ci(folder, "SPLAT.GOG", probe, sizeof(probe))
                || !gog_strcasecmp(name, "CARSPLAT") || !gog_strcasecmp(name, "SPLAT")) ? splat : carma;
            if (gog_find_ci(races, "CITYB3.TXT", probe, sizeof(probe))
                && !gog_find_ci(races, "CASTLE.TXT", probe, sizeof(probe))) dest = carma;
            if (!*dest) snprintf(dest, MAX_PATH_LEN, "%s", folder);
        }
        if (*carma || *splat) break;
    }
}

static const char* gog_parent(const char* path, char* parent) {
    const char* slash = strrchr(path, '/');
    if (!slash) strcpy(parent, ".");
    else snprintf(parent, MAX_PATH_LEN, "%.*s", (int)(slash - path + 1), path);
    gog_strip_trailing_slashes(parent);
    return slash ? slash + 1 : path;
}

#include "cd_audio.h"

/* Case-insensitive match of the path component p[0..n) against `word`. */
static int gog_comp_is(const char* p, size_t n, const char* word) {
    size_t i;
    if (strlen(word) != n) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (toupper((unsigned char)p[i]) != (unsigned char)word[i]) {
            return 0;
        }
    }
    return 1;
}

/* Only the parts of the installer the import needs: CARMA/ and CARSPLAT/ DATA/,
 * MUSIC/ and the *.GOG disc images (also when stored under app/). */
static int gog_inno_want(void* user, const char* rel) {
    const char* p = rel;
    const char* slash;
    (void)user;
    if (strncmp(p, "app/", 4) == 0) {
        p += 4;
    }
    slash = strchr(p, '/');
    if (!slash || !(gog_comp_is(p, (size_t)(slash - p), "CARMA") || gog_comp_is(p, (size_t)(slash - p), "CARSPLAT"))) {
        return 0;
    }
    p = slash + 1;
    slash = strchr(p, '/');
    if (slash) {
        size_t n = (size_t)(slash - p);
        return gog_comp_is(p, n, "DATA") || gog_comp_is(p, n, "MUSIC");
    }
    return strlen(p) > 4 && gog_strcasecmp(p + strlen(p) - 4, ".GOG") == 0;
}

typedef struct {
    const GogImportOptions* opt;
    float p_start, p_span;
    int last_pct;
} GogInnoProgress;

static void gog_inno_progress(void* user, uint64_t done, uint64_t total) {
    GogInnoProgress* gp = (GogInnoProgress*)user;
    float frac = total ? (float)((double)done / (double)total) : 1.0f;
    int pct = (int)(frac * 100.0f);
    if (pct == gp->last_pct) {
        return;
    }
    gp->last_pct = pct;
    gog_report(gp->opt, gp->p_start + gp->p_span * frac, "Unpacking GOG installer (%d%%)...", pct);
}

static int gog_temp_dir(char* tmp_out, size_t tmp_size, char* err, size_t err_size) {
#ifdef _WIN32
    char temp_base[MAX_PATH_LEN];
    DWORD n = GetTempPathA((DWORD)sizeof(temp_base), temp_base);
    if (n == 0 || n >= sizeof(temp_base)) {
        snprintf(temp_base, sizeof(temp_base), ".");
    }
    gog_normalize_slashes(temp_base);
    gog_strip_trailing_slashes(temp_base);
    snprintf(tmp_out, tmp_size, "%s/carma-gog-%lu", temp_base, (unsigned long)GetCurrentProcessId());
    if (gog_is_dir(tmp_out)) {
        gog_rmtree(tmp_out); /* leftover from an interrupted import */
    }
    if (gog_mkdirs(tmp_out) != 0) {
        snprintf(err, err_size, "Could not create temporary directory %s", tmp_out);
        tmp_out[0] = '\0';
        return -1;
    }
#else
    const char* tmpdir = getenv("TMPDIR");
    if (!tmpdir || !tmpdir[0]) {
        tmpdir = "/tmp";
    }
    snprintf(tmp_out, tmp_size, "%s/carma-gog-XXXXXX", tmpdir);
    if (!mkdtemp(tmp_out)) {
        tmp_out[0] = '\0';
        snprintf(err, err_size, "Could not create temporary directory in %s", tmpdir);
        return -1;
    }
#endif
    return 0;
}

/* Unpack the needed files of a GOG .exe installer into a fresh temporary folder. */
static int gog_unpack_installer(const GogImportOptions* opt, const char* exe_path, float p_start, float p_span,
    char* tmp_out, size_t tmp_size, char* err, size_t err_size) {
    InnoExtractOptions io;
    GogInnoProgress gp;
    if (gog_temp_dir(tmp_out, tmp_size, err, err_size)) return -1;
    memset(&io, 0, sizeof(io));
    memset(&gp, 0, sizeof(gp));
    gp.opt = opt;
    gp.p_start = p_start;
    gp.p_span = p_span;
    gp.last_pct = -1;
    io.installer = exe_path;
    io.out_dir = tmp_out;
    io.want = gog_inno_want;
    io.progress = gog_inno_progress;
    io.progress_user = &gp;
    if (inno_extract(&io, err, err_size) != 0) {
        gog_rmtree(tmp_out);
        tmp_out[0] = '\0';
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Verification & main entry point                                            */
/* ------------------------------------------------------------------------- */

static int gog_verify_game(const char* game_dir) {
    static const char* req[] = { "DATA/GENERAL.TXT", "DATA/RACES.TXT", "DATA/KEYMAP_0.TXT", "DATA/PEDESTRN.TXT" };
    size_t i;
    char p[MAX_PATH_LEN];
    for (i = 0; i < sizeof(req) / sizeof(req[0]); i++) {
        snprintf(p, sizeof(p), "%s/%s", game_dir, req[i]);
        if (!gog_is_file(p) || gog_file_size(p) <= 0) {
            return 0;
        }
    }
    snprintf(p, sizeof(p), "%s/DATA/SAVEGAME", game_dir);
    return gog_is_dir(p);
}

static int gog_import_one(const GogImportOptions* opt, const char* label, const char* src_dir, const char* iso_name,
    const char* disc_root, const char* dst_dir, float p_start, float p_span, unsigned char* buf, size_t buf_size,
    GogImportResult* res) {
    char iso_path[MAX_PATH_LEN], src_data[MAX_PATH_LEN], src_music[MAX_PATH_LEN];
    char dst_data[MAX_PATH_LEN], dst_music[MAX_PATH_LEN], save_dir[MAX_PATH_LEN];
    char err[256] = "";
    int iso_n = 0, tracks = 0;
    CopyCtx cctx;

    if (gog_mkdirs(dst_dir) != 0) {
        snprintf(res->message, sizeof(res->message), "Could not create %s", dst_dir);
        return -1;
    }

    if (!gog_find_ci(src_dir, "DATA", src_data, sizeof(src_data)) || !gog_is_dir(src_data)) {
        snprintf(res->message, sizeof(res->message), "%s: DATA/ folder missing", label);
        return -1;
    }
    snprintf(dst_data, sizeof(dst_data), "%s/DATA", dst_dir);
    if (gog_same_path(src_data, dst_data) || gog_same_path(src_data, opt->dest_root)) {
        snprintf(res->message, sizeof(res->message), "Select a source separate from the destination DATA folder.");
        return -1;
    }

    /* 1. Extract DATA/ files (cutscenes + default keymaps) from GAME.GOG / SPLAT.GOG */
    if (gog_find_ci(src_dir, iso_name, iso_path, sizeof(iso_path)) && gog_is_file(iso_path)) {
        gog_report(opt, p_start, "Extracting %s cutscenes & defaults (%s)...", label, iso_name);
        if (gog_extract_iso_data(iso_path, dst_dir, 0, &iso_n, err, sizeof(err)) != 0) {
            snprintf(res->message, sizeof(res->message), "%s: %s", label, err);
            return -1;
        }
        res->iso_files += iso_n;
    }

    /* 2. Copy loose DATA/ on top (never overwriting DATA/SAVEGAME/) */
    memset(&cctx, 0, sizeof(cctx));
    cctx.opt = opt;
    cctx.label = label;
    cctx.p_start = p_start + p_span * 0.15f;
    cctx.p_span = p_span * 0.70f;
    cctx.total = gog_count_dir_files(src_data, 0);
    cctx.buf = buf;
    cctx.buf_size = buf_size;
    gog_report(opt, cctx.p_start, "Copying %s data (%d files)...", label, cctx.total);
    gog_copy_dir_rec(&cctx, src_data, dst_data, 0);
    char patch[MAX_PATH_LEN], probe[MAX_PATH_LEN];
    if (gog_find_ci(src_dir, "BLOODPATCH", patch, sizeof(patch))
        && gog_find_ci(patch, "DATA", src_data, sizeof(src_data))
        && gog_find_ci(src_data, "PEDESTRN.TXT", probe, sizeof(probe))) {
        gog_copy_dir_rec(&cctx, src_data, dst_data, 0);
        res->patch = 1;
    }
    if (gog_find_ci(src_dir, "CUTSCENE", src_data, sizeof(src_data))
        || (disc_root && (gog_find_ci(disc_root, "CUTSCENE", src_data, sizeof(src_data))
                || (gog_find_ci(disc_root, "DATA", probe, sizeof(probe))
                    && gog_find_ci(probe, "CUTSCENE", src_data, sizeof(src_data)))))) {
        char videos[MAX_PATH_LEN];
        snprintf(videos, sizeof(videos), "%s/CUTSCENE", dst_data);
        cctx.videos = 1;
        gog_copy_dir_rec(&cctx, src_data, videos, 0);
    }
    if (cctx.failed) {
        snprintf(res->message, sizeof(res->message), "%s: %s", label, cctx.err);
        return -1;
    }
    res->files_copied += cctx.done;

    /* 3. Copy the game's own music. Fill missing slots after both imports. */
    gog_report(opt, p_start + p_span * 0.88f, "Copying %s music tracks...", label);
    src_music[0] = '\0';
    gog_find_ci(src_dir, "MUSIC", src_music, sizeof(src_music));
    snprintf(dst_music, sizeof(dst_music), "%s/MUSIC", dst_dir);
    if (gog_copy_music(src_music, dst_music, 0, buf, buf_size, &tracks, err, sizeof(err)) != 0) {
        snprintf(res->message, sizeof(res->message), "%s: %s", label, err);
        return -1;
    }
    res->music_tracks += tracks;
    if (!tracks) res->no_music = 1;
    {
        int method = cd_method(dst_data);
        int fixed = cd_fix_voodoo(dst_data, method);
        if (fixed < 0 || cd_select_peds(dst_data, method, buf, buf_size, res)) {
            snprintf(res->message, sizeof(res->message), "Could not update %s CD data.", label);
            return -1;
        }
        res->fixed_voodoo |= fixed;
    }

    /* 4. Ensure DATA/SAVEGAME/ exists */
    snprintf(save_dir, sizeof(save_dir), "%s/SAVEGAME", dst_data);
    gog_mkdirs(save_dir);

    /* 5. Optional WASD keymap rewrite */
    if (opt->apply_wasd) {
        gog_report(opt, p_start + p_span * 0.96f, "Applying WASD keymap for %s...", label);
        if (gog_apply_wasd_keymap(dst_data, buf, buf_size, err, sizeof(err)) != 0) {
            snprintf(res->message, sizeof(res->message), "%s: %s", label, err);
            return -1;
        }
    }
    return 0;
}

static void gog_import_run(const GogImportOptions* opt, GogImportResult* res) {
    char src[MAX_PATH_LEN];
    char work_dir[MAX_PATH_LEN];
    char tmp_dir[MAX_PATH_LEN] = "";
    char carma_src[MAX_PATH_LEN], splat_src[MAX_PATH_LEN];
    CdDisc disc = {0};
    char dst_carma[MAX_PATH_LEN], dst_splat[MAX_PATH_LEN];
    unsigned char* buf = NULL;
    const size_t buf_size = 65536;
    float base_p = 0.0f;
    float game_span = 0.5f;

    memset(res, 0, sizeof(*res));
    if (!opt || !opt->source || !opt->source[0]) {
        snprintf(res->message, sizeof(res->message), "Select a CD or GOG source first.");
        return;
    }

    snprintf(src, sizeof(src), "%s", opt->source);
    gog_normalize_slashes(src);
    gog_strip_trailing_slashes(src);

    if (!gog_is_dir(src) && !gog_is_file(src)) {
        snprintf(res->message, sizeof(res->message), "Source path not found: %s", src);
        return;
    }

    buf = (unsigned char*)malloc(buf_size);
    if (!buf) {
        snprintf(res->message, sizeof(res->message), "Out of memory.");
        return;
    }

    if (gog_is_file(src) && strlen(src) >= 4 && !gog_strcasecmp(src + strlen(src) - 4, ".exe")) {
        gog_report(opt, 0.01f, "Unpacking GOG installer...");
        if (gog_unpack_installer(opt, src, 0.01f, 0.44f, tmp_dir, sizeof(tmp_dir), res->message,
                sizeof(res->message)) != 0) {
            goto cleanup;
        }
        snprintf(work_dir, sizeof(work_dir), "%s", tmp_dir);
        base_p = 0.45f;
    } else if (gog_is_file(src)) {
        char image[MAX_PATH_LEN], probe[MAX_PATH_LEN], races[MAX_PATH_LEN];
        const char* name;
        if (strlen(src) >= 4 && !gog_strcasecmp(src + strlen(src) - 4, ".cue")) {
            if (!cd_parse_cue(src, &disc)) {
                snprintf(res->message, sizeof(res->message), "Select the data BIN directly or put it beside the CUE.");
                goto cleanup;
            }
            snprintf(image, sizeof(image), "%s", disc.image);
        } else {
            snprintf(image, sizeof(image), "%s", src);
            if (strlen(src) >= 4 && !gog_strcasecmp(src + strlen(src) - 4, ".bin"))
                cd_sibling_cue(src, &disc);
        }
        name = gog_parent(image, work_dir);
        /* GOG images omit tracks and sprites. Import their installed siblings too. */
        if ((gog_strcasecmp(name, "GAME.GOG") && gog_strcasecmp(name, "SPLAT.GOG"))
            || !gog_find_ci(work_dir, "DATA", probe, sizeof(probe))
            || !gog_find_ci(probe, "RACES", races, sizeof(races))) {
            gog_report(opt, 0.02f, "Reading disc image...");
            if (gog_temp_dir(tmp_dir, sizeof(tmp_dir), res->message, sizeof(res->message))
                || gog_extract_iso_data(image, tmp_dir, 1, &res->iso_files, res->message, sizeof(res->message)))
                goto cleanup;
            snprintf(work_dir, sizeof(work_dir), "%s", tmp_dir);
        }
        base_p = 0.35f;
    } else {
        snprintf(work_dir, sizeof(work_dir), "%s", src);
        base_p = 0.02f;
    }

    gog_locate_games(work_dir, carma_src, splat_src);
    if (!carma_src[0] && !splat_src[0]) {
        snprintf(res->message, sizeof(res->message),
            "Select a CD or installation with DATA/GENERAL.TXT, RACES.TXT and RACES/. "
            "GOG images need their installed game folder.");
        goto cleanup;
    }

    if (tmp_dir[0] && disc.image[0] && (!carma_src[0] || !splat_src[0])
        && cd_extract_audio(opt, &disc, carma_src[0] ? carma_src : splat_src, buf, buf_size, &base_p)) {
        snprintf(res->message, sizeof(res->message), "Could not extract CD audio. Check the BIN files and free space.");
        goto cleanup;
    }
    const char* disc_root = NULL;
    if (carma_src[0] && splat_src[0]) {
        game_span = (0.98f - base_p) * 0.5f;
    } else {
        game_span = 0.98f - base_p;
        if (strcmp(work_dir, carma_src[0] ? carma_src : splat_src)) disc_root = work_dir;
    }

    snprintf(dst_carma, sizeof(dst_carma), "%s/data/carmageddon", opt->dest_root);
    snprintf(dst_splat, sizeof(dst_splat), "%s/data/splatpack", opt->dest_root);
    if (carma_src[0]) {
        if (gog_import_one(opt, "Carmageddon", carma_src, "GAME.GOG", disc_root, dst_carma,
                base_p, game_span, buf, buf_size, res) != 0) {
            goto cleanup;
        }
        res->carma_ok = gog_verify_game(dst_carma);
        res->games_imported++;
        base_p += game_span;
    }

    if (splat_src[0]) {
        if (gog_import_one(opt, "Splat Pack", splat_src, "SPLAT.GOG", disc_root, dst_splat,
                base_p, game_span, buf, buf_size, res) != 0) {
            goto cleanup;
        }
        res->splat_ok = gog_verify_game(dst_splat);
        res->games_imported++;
    }

    if ((carma_src[0] && !res->carma_ok) || (splat_src[0] && !res->splat_ok)) {
        snprintf(res->message, sizeof(res->message),
            "Incomplete game. Check DATA/KEYMAP_0.TXT and PEDESTRN.TXT. Try a full CD, blood-patched install or GOG.");
        goto cleanup;
    }
    char probe[MAX_PATH_LEN];
    snprintf(probe, sizeof(probe), "%s/DATA/GENERAL.TXT", dst_splat);
    int has_splat = gog_is_file(probe);
    snprintf(probe, sizeof(probe), "%s/DATA/GENERAL.TXT", dst_carma);
    int has_carma = gog_is_file(probe);
    int filled = 0;
    if (opt->fill_splat_music && has_splat) {
        char from[MAX_PATH_LEN], to[MAX_PATH_LEN];
        snprintf(from, sizeof(from), "%s/MUSIC", dst_carma);
        snprintf(to, sizeof(to), "%s/MUSIC", dst_splat);
        gog_report(opt, 0.99f, "Checking Splat Pack music...");
        if (gog_copy_music(from, to, 1, buf, buf_size, &filled, res->message, sizeof(res->message)))
            goto cleanup;
        if (splat_src[0]) res->music_tracks += filled;
    }
    if (cd_normal_mode(opt->dest_root)) {
        snprintf(res->message, sizeof(res->message), "Data copied but could not disable BoringMode and GoreCheck in dethrace.ini.");
        goto cleanup;
    }
    gog_report(opt, 1.0f, "Import complete.");
    res->ok = 1;
    snprintf(res->message, sizeof(res->message),
        "Imported %s (%d music tracks). BoringMode and GoreCheck off.%s%s%s%s%s%s%s",
        carma_src[0] ? (splat_src[0] ? "Carmageddon + Splat Pack" : "Carmageddon") : "Splat Pack",
        res->music_tracks, res->fixed_voodoo ? " Fixed VOODOO.TXT." : "",
        res->patch ? " Applied BLOODPATCH." : "",
        res->restored ? " Selected humans from BORING.TXT." : "",
        res->unconfirmed ? (res->censored ? " Robot/zombie data. For humans import a blood-patched copy or GOG."
                                         : " Humans unconfirmed. If missing, import a blood-patched copy or GOG.") : "",
        filled && !splat_src[0] ? " Filled missing Splat Pack tracks." : "",
        res->no_music ? " For CD music select a CUE with its BIN files." : "",
        !has_splat ? "\nNext: select your Splat Pack CD/image to complete the set."
                   : !has_carma ? "\nNext: select your Carmageddon CD/image to complete the set." : "");

cleanup:
    free(buf);
    if (tmp_dir[0]) {
        gog_report(opt, res->ok ? 1.0f : 0.0f, "Cleaning up temporary files...");
        gog_rmtree(tmp_dir);
    }
}

#endif /* GOG_IMPORT_H */
