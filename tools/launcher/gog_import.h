/*
 * GOG Carmageddon Max Pack importer (cross-platform Linux + Windows).
 *
 * Included by launcher.c. Imports only the game assets dethrace needs
 * (DATA/ and MUSIC/) from either:
 *   - an already-installed GOG Max Pack folder (CARMA/ and CARSPLAT/), or
 *   - the GOG offline Inno Setup .exe installer (unpacked via `innoextract`).
 *
 * Extracts cutscenes (*.SMK) and default keymaps directly from GAME.GOG /
 * SPLAT.GOG (ISO9660 inside MODE1/2352), preserves existing DATA/SAVEGAME/,
 * keeps all full Ogg Vorbis tracks (optionally filling Splat Pack's silent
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
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#define GOG_FSEEK64(f, o) fseeko((f), (off_t)(o), SEEK_SET)
#endif

#define GOG_MIN_REAL_TRACK_BYTES 65536

typedef void (*GogProgressFn)(void* user, float progress, const char* stage);

typedef struct {
    const char* source;        /* path to GOG .exe or installed folder */
    const char* dest_root;     /* package root where data/ will be created */
    const char* app_root;      /* folder containing the launcher (for local innoextract) */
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

static void gog_normalize_slashes(char* s) {
    for (; *s; s++) {
        if (*s == '\\') {
            *s = '/';
        }
    }
    /* Strip trailing slashes (except root "/" or "C:/") */
    {
        size_t n = strlen(s);
        (void)n;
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
            snprintf(out, out_size, "%s/%s", dir, e->d_name);
            closedir(d);
            return 1;
        }
    }
    closedir(d);
    return 0;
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
    out = fopen(dst, "wb");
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
    out = fopen(out_path, "wb");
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
        if (nlen >= sizeof(name)) {
            nlen = (uint8_t)(sizeof(name) - 1);
        }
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
        if (name[0] == '\0') {
            continue;
        }
        if (flags & 2) {
            /* Directory */
            if (depth == 0) {
                if (gog_strcasecmp(name, "DATA") != 0) {
                    continue;
                }
                iso_walk(ctx, flba, flen, "DATA", depth + 1);
            } else {
                char next_prefix[MAX_PATH_LEN];
                if (depth == 1 && gog_strcasecmp(name, "SAVEGAME") == 0) {
                    continue;
                }
                snprintf(next_prefix, sizeof(next_prefix), "%s/%s", prefix, name);
                iso_walk(ctx, flba, flen, next_prefix, depth + 1);
            }
        } else {
            /* Regular file under DATA/ */
            char out_path[MAX_PATH_LEN];
            if (depth == 0) {
                continue;
            }
            /* GAME.GOG contains a blank CD-only PATHS.TXT placeholder that makes
             * dethrace think the game isn't fully installed ("Can't find the CD"). */
            if (depth == 1 && gog_strcasecmp(name, "PATHS.TXT") == 0) {
                continue;
            }
            snprintf(out_path, sizeof(out_path), "%s/%s/%s", ctx->dst_game_dir, prefix, name);
            if (iso_extract_file(ctx, flba, flen, out_path) != 0) {
                ctx->failed = 1;
            }
        }
    }
    free(buf);
}

static int gog_extract_iso_data(const char* img_path, const char* dst_game_dir, int* out_count, char* err, size_t err_size) {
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

static int gog_count_dir_files(const char* dir, int depth) {
    DIR* d = opendir(dir);
    struct dirent* e;
    int total = 0;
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
        snprintf(dp, sizeof(dp), "%s/%s", dst_dir, e->d_name);
        if (gog_is_dir(sp)) {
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

static int gog_copy_music(const char* src_music, const char* dst_music, const char* fallback_music,
    unsigned char* buf, size_t buf_size, int* out_tracks, char* err, size_t err_size) {
    int num, count = 0;
    if (gog_mkdirs(dst_music) != 0) {
        snprintf(err, err_size, "Could not create %s", dst_music);
        return -1;
    }
    for (num = 2; num <= 8; num++) {
        char canon[32], src[MAX_PATH_LEN], dst[MAX_PATH_LEN];
        int have = 0;
        snprintf(canon, sizeof(canon), "Track%02d.ogg", num);
        if (src_music && src_music[0] && gog_find_ci(src_music, canon, src, sizeof(src))
            && gog_is_file(src) && gog_file_size(src) >= GOG_MIN_REAL_TRACK_BYTES) {
            have = 1;
        } else if (fallback_music && fallback_music[0] && gog_find_ci(fallback_music, canon, src, sizeof(src))
            && gog_is_file(src) && gog_file_size(src) >= GOG_MIN_REAL_TRACK_BYTES) {
            have = 1;
        }
        if (have) {
            snprintf(dst, sizeof(dst), "%s/%s", dst_music, canon);
            if (gog_copy_file(src, dst, buf, buf_size) != 0) {
                snprintf(err, err_size, "Failed copying music %s", canon);
                return -1;
            }
            count++;
        }
    }
    if (out_tracks) {
        *out_tracks = count;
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
        f = fopen(path, "wb");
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
/* Locating CARMA/CARSPLAT & running innoextract for .exe                     */
/* ------------------------------------------------------------------------- */

static void gog_locate_games(const char* root_dir, char* carma_out, size_t csz, char* splat_out, size_t ssz) {
    char cand[2][MAX_PATH_LEN];
    int ncand = 1, i;
    char app[MAX_PATH_LEN];
    carma_out[0] = '\0';
    splat_out[0] = '\0';

    snprintf(cand[0], sizeof(cand[0]), "%s", root_dir);
    if (gog_find_ci(root_dir, "app", app, sizeof(app)) && gog_is_dir(app)) {
        snprintf(cand[ncand++], sizeof(cand[0]), "%s", app);
    }

    for (i = 0; i < ncand; i++) {
        char c[MAX_PATH_LEN], s[MAX_PATH_LEN], d[MAX_PATH_LEN];
        if (!carma_out[0] && gog_find_ci(cand[i], "CARMA", c, sizeof(c)) && gog_is_dir(c)
            && gog_find_ci(c, "DATA", d, sizeof(d)) && gog_is_dir(d)) {
            snprintf(carma_out, csz, "%s", c);
        }
        if (!splat_out[0] && gog_find_ci(cand[i], "CARSPLAT", s, sizeof(s)) && gog_is_dir(s)
            && gog_find_ci(s, "DATA", d, sizeof(d)) && gog_is_dir(d)) {
            snprintf(splat_out, ssz, "%s", s);
        }
        if (carma_out[0] || splat_out[0]) {
            break;
        }
    }

    /* Also accept pointing directly at a single CARMA/ or CARSPLAT/ directory */
    if (!carma_out[0] && !splat_out[0]) {
        char d[MAX_PATH_LEN], probe[MAX_PATH_LEN];
        if (gog_find_ci(root_dir, "DATA", d, sizeof(d)) && gog_is_dir(d)) {
            const char* base = strrchr(root_dir, '/');
            base = base ? base + 1 : root_dir;
            if (gog_find_ci(root_dir, "SPLAT.GOG", probe, sizeof(probe)) || gog_strcasecmp(base, "CARSPLAT") == 0) {
                snprintf(splat_out, ssz, "%s", root_dir);
            } else if (gog_find_ci(root_dir, "GAME.GOG", probe, sizeof(probe)) || gog_strcasecmp(base, "CARMA") == 0) {
                snprintf(carma_out, csz, "%s", root_dir);
            }
        }
    }
}

static int gog_run_innoextract(const char* app_root, const char* exe_path, char* tmp_out, size_t tmp_size,
    char* err, size_t err_size) {
    char local_inno[MAX_PATH_LEN];
    const char* inno_cmd = "innoextract";
#ifdef _WIN32
    char temp_base[MAX_PATH_LEN];
    char cmd[MAX_PATH_LEN * 3];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD exit_code = 1;
    DWORD n;

    snprintf(local_inno, sizeof(local_inno), "%s/innoextract.exe", app_root ? app_root : ".");
    if (gog_is_file(local_inno)) {
        inno_cmd = local_inno;
    } else {
        inno_cmd = "innoextract.exe";
    }
    n = GetTempPathA((DWORD)sizeof(temp_base), temp_base);
    if (n == 0 || n >= sizeof(temp_base)) {
        snprintf(temp_base, sizeof(temp_base), ".");
    }
    gog_normalize_slashes(temp_base);
    gog_strip_trailing_slashes(temp_base);
    snprintf(tmp_out, tmp_size, "%s/carma-gog-%lu", temp_base, (unsigned long)GetCurrentProcessId());
    if (gog_mkdirs(tmp_out) != 0) {
        snprintf(err, err_size, "Could not create temporary directory %s", tmp_out);
        return -1;
    }
    snprintf(cmd, sizeof(cmd), "\"%s\" --gog --silent -d \"%s\" \"%s\"", inno_cmd, tmp_out, exe_path);
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        gog_rmtree(tmp_out);
        tmp_out[0] = '\0';
        snprintf(err, err_size,
            "innoextract.exe was not found. Install the game via GOG / GOG Galaxy and select the installed folder instead, "
            "or place innoextract.exe next to Carmageddon-Launcher.exe.");
        return -1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exit_code != 0) {
        gog_rmtree(tmp_out);
        tmp_out[0] = '\0';
        snprintf(err, err_size, "innoextract failed (exit %lu). Check that the file is a valid GOG installer.",
            (unsigned long)exit_code);
        return -1;
    }
    return 0;
#else
    const char* tmpdir = getenv("TMPDIR");
    pid_t pid;
    int st = 0;
    if (!tmpdir || !tmpdir[0]) {
        tmpdir = "/tmp";
    }
    snprintf(local_inno, sizeof(local_inno), "%s/innoextract", app_root ? app_root : ".");
    if (gog_is_file(local_inno)) {
        inno_cmd = local_inno;
    }
    snprintf(tmp_out, tmp_size, "%s/carma-gog-XXXXXX", tmpdir);
    if (!mkdtemp(tmp_out)) {
        tmp_out[0] = '\0';
        snprintf(err, err_size, "Could not create temporary directory in %s", tmpdir);
        return -1;
    }
    signal(SIGCHLD, SIG_DFL);
    pid = fork();
    if (pid < 0) {
        gog_rmtree(tmp_out);
        tmp_out[0] = '\0';
        snprintf(err, err_size, "Could not launch innoextract (fork failed)");
        return -1;
    }
    if (pid == 0) {
        /* Silence innoextract output in GUI mode */
        FILE* devnull = fopen("/dev/null", "w");
        if (devnull) {
            dup2(fileno(devnull), STDOUT_FILENO);
            dup2(fileno(devnull), STDERR_FILENO);
            fclose(devnull);
        }
        execlp(inno_cmd, inno_cmd, "--gog", "--silent", "-d", tmp_out, exe_path, (char*)NULL);
        _exit(127);
    }
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) {
            break;
        }
    }
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        gog_rmtree(tmp_out);
        tmp_out[0] = '\0';
        if (code == 127) {
            snprintf(err, err_size,
                "`innoextract` is not installed. Install it (e.g. apt/pacman install innoextract), "
                "or select an already-installed GOG folder instead.");
        } else {
            snprintf(err, err_size, "innoextract failed (exit %d). Check that the file is a valid GOG installer.", code);
        }
        return -1;
    }
    return 0;
#endif
}

/* ------------------------------------------------------------------------- */
/* Verification & main entry point                                            */
/* ------------------------------------------------------------------------- */

static int gog_verify_game(const char* game_dir) {
    static const char* req[] = {
        "DATA/GENERAL.TXT",
        "DATA/RACES.TXT",
        "DATA/KEYMAP_0.TXT",
        "DATA/DKEYMAP0.TXT",
        "DATA/OPTIONS.TXT",
        "DATA/CUTSCENE/MIX_INTR.SMK",
        "MUSIC/Track02.ogg",
    };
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
    const char* dst_dir, const char* fallback_music, float p_start, float p_span, unsigned char* buf, size_t buf_size,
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

    /* 1. Extract DATA/ files (cutscenes + default keymaps) from GAME.GOG / SPLAT.GOG */
    if (gog_find_ci(src_dir, iso_name, iso_path, sizeof(iso_path)) && gog_is_file(iso_path)) {
        gog_report(opt, p_start, "Extracting %s cutscenes & defaults (%s)...", label, iso_name);
        if (gog_extract_iso_data(iso_path, dst_dir, &iso_n, err, sizeof(err)) != 0) {
            snprintf(res->message, sizeof(res->message), "%s: %s", label, err);
            return -1;
        }
        res->iso_files += iso_n;
    }

    /* 2. Copy loose DATA/ on top (never overwriting DATA/SAVEGAME/) */
    if (!gog_find_ci(src_dir, "DATA", src_data, sizeof(src_data)) || !gog_is_dir(src_data)) {
        snprintf(res->message, sizeof(res->message), "%s: DATA/ folder missing in %s", label, src_dir);
        return -1;
    }
    snprintf(dst_data, sizeof(dst_data), "%s/DATA", dst_dir);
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
    if (cctx.failed) {
        snprintf(res->message, sizeof(res->message), "%s: %s", label, cctx.err);
        return -1;
    }
    res->files_copied += cctx.done;

    /* 3. Copy MUSIC/ tracks (skipping silent stubs, filling Splat Pack 5-8 if requested) */
    gog_report(opt, p_start + p_span * 0.88f, "Copying %s music tracks...", label);
    src_music[0] = '\0';
    gog_find_ci(src_dir, "MUSIC", src_music, sizeof(src_music));
    snprintf(dst_music, sizeof(dst_music), "%s/MUSIC", dst_dir);
    if (gog_copy_music(src_music, dst_music, fallback_music, buf, buf_size, &tracks, err, sizeof(err)) != 0) {
        snprintf(res->message, sizeof(res->message), "%s: %s", label, err);
        return -1;
    }
    res->music_tracks += tracks;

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
    char carma_music[MAX_PATH_LEN] = "";
    char dst_carma[MAX_PATH_LEN], dst_splat[MAX_PATH_LEN];
    unsigned char* buf = NULL;
    const size_t buf_size = 65536;
    float base_p = 0.0f;
    float game_span = 0.5f;

    memset(res, 0, sizeof(*res));
    if (!opt || !opt->source || !opt->source[0]) {
        snprintf(res->message, sizeof(res->message), "Please select a GOG folder or .exe installer first.");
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

    if (gog_is_file(src)) {
        gog_report(opt, 0.05f, "Unpacking GOG installer with innoextract...");
        if (gog_run_innoextract(opt->app_root, src, tmp_dir, sizeof(tmp_dir), res->message, sizeof(res->message)) != 0) {
            goto cleanup;
        }
        snprintf(work_dir, sizeof(work_dir), "%s", tmp_dir);
        base_p = 0.25f;
    } else {
        snprintf(work_dir, sizeof(work_dir), "%s", src);
        base_p = 0.02f;
    }

    gog_locate_games(work_dir, carma_src, sizeof(carma_src), splat_src, sizeof(splat_src));
    if (!carma_src[0] && !splat_src[0]) {
        snprintf(res->message, sizeof(res->message),
            "Could not find CARMA/ or CARSPLAT/ inside the selected source. "
            "Pick the GOG Carmageddon Max Pack folder or setup_*.exe installer.");
        goto cleanup;
    }

    if (carma_src[0] && splat_src[0]) {
        game_span = (0.98f - base_p) * 0.5f;
    } else {
        game_span = 0.98f - base_p;
    }

    if (carma_src[0]) {
        gog_find_ci(carma_src, "MUSIC", carma_music, sizeof(carma_music));
        snprintf(dst_carma, sizeof(dst_carma), "%s/data/carmageddon", opt->dest_root);
        if (gog_import_one(opt, "Carmageddon", carma_src, "GAME.GOG", dst_carma, NULL,
                base_p, game_span, buf, buf_size, res) != 0) {
            goto cleanup;
        }
        res->carma_ok = gog_verify_game(dst_carma);
        res->games_imported++;
        base_p += game_span;
    }

    if (splat_src[0]) {
        snprintf(dst_splat, sizeof(dst_splat), "%s/data/splatpack", opt->dest_root);
        if (gog_import_one(opt, "Splat Pack", splat_src, "SPLAT.GOG", dst_splat,
                opt->fill_splat_music ? carma_music : NULL, base_p, game_span, buf, buf_size, res) != 0) {
            goto cleanup;
        }
        res->splat_ok = gog_verify_game(dst_splat);
        res->games_imported++;
    }

    gog_report(opt, 1.0f, "Import complete.");
    res->ok = 1;
    snprintf(res->message, sizeof(res->message),
        "Imported %s (%d files, %d disc-image files, %d music tracks%s).",
        (carma_src[0] && splat_src[0]) ? "Carmageddon + Splat Pack"
                                       : (carma_src[0] ? "Carmageddon" : "Splat Pack"),
        res->files_copied, res->iso_files, res->music_tracks,
        opt->apply_wasd ? ", WASD controls" : "");

cleanup:
    free(buf);
    if (tmp_dir[0]) {
        gog_report(opt, res->ok ? 1.0f : 0.0f, "Cleaning up temporary files...");
        gog_rmtree(tmp_dir);
    }
}

#endif /* GOG_IMPORT_H */
