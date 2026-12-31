/*
 * Carmageddon Launcher
 *
 * A small cross-platform (Linux + Windows) launcher for the dethrace build of
 * Carmageddon / Splat Pack. It lives next to dethrace(.exe) and dethrace.ini and:
 *   - starts either game,
 *   - edits the most useful dethrace.ini settings as toggles,
 *   - manages save games: back up, restore, reset (start fresh), delete backups.
 *
 * Save backups are stored in  <launcher folder>/saves/<game>/<backup name>/SAVEn
 *
 * Built with SDL2 + Nuklear (public domain / MIT) and DejaVu Sans (embedded).
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#include <shellapi.h>
#include <commdlg.h>
#include <shlobj.h>
#include <objbase.h>
#define MKDIR(p) _mkdir(p)
#define ENGINE_NAME "dethrace.exe"
#else
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#define MKDIR(p) mkdir((p), 0755)
#define ENGINE_NAME "dethrace"
#endif

#include <SDL.h>

#define NK_INCLUDE_FIXED_TYPES
#define NK_INCLUDE_STANDARD_IO
#define NK_INCLUDE_STANDARD_VARARGS
#define NK_INCLUDE_DEFAULT_ALLOCATOR
#define NK_INCLUDE_VERTEX_BUFFER_OUTPUT
#define NK_INCLUDE_FONT_BAKING
#define NK_IMPLEMENTATION
#define NK_SDL_RENDERER_IMPLEMENTATION
#include "vendor/nuklear.h"
#include "vendor/nuklear_sdl_renderer.h"
#include "vendor/fonts.h"

#define MAX_PATH_LEN 1024
#define SAVE_SIZE 948
#define SAVE_SLOTS 8
#define MAX_BACKUPS 128

#include "gog_import.h"
#include "icon.h"

/* ------------------------------------------------------------------------- */
/* Games                                                                      */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char* id;       /* dethrace --game id, also the [Games] key in dethrace.ini */
    const char* title;
    const char* data_dir; /* relative to the launcher folder */
    const char* save_key; /* folder name below saves/ */
} Game;

static const Game GAMES[2] = {
    { "c1", "Carmageddon", "data/carmageddon", "carmageddon" },
    { "sp", "Splat Pack", "data/splatpack", "splatpack" },
};

static char g_root[MAX_PATH_LEN]; /* folder containing the launcher */
static int g_game = 0;

/* ------------------------------------------------------------------------- */
/* Small helpers                                                              */
/* ------------------------------------------------------------------------- */

static char g_status[512];
static int g_status_error = 0;

static void status(int is_error, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_status, sizeof(g_status), fmt, ap);
    va_end(ap);
    g_status_error = is_error;
}

static void path_join(char* out, size_t size, const char* a, const char* b) {
    snprintf(out, size, "%s/%s", a, b);
}

static int is_dir(const char* p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static int file_exists(const char* p) {
    struct stat st;
    return stat(p, &st) == 0;
}

static int mkdirs(const char* path) {
    char tmp[MAX_PATH_LEN];
    size_t i;
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (i = 1; tmp[i]; i++) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            char c = tmp[i];
            if (i == 2 && tmp[1] == ':') {
                continue; /* "C:/" */
            }
            tmp[i] = '\0';
            if (!is_dir(tmp) && MKDIR(tmp) != 0 && errno != EEXIST) {
                return -1;
            }
            tmp[i] = c;
        }
    }
    if (!is_dir(tmp) && MKDIR(tmp) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

static int copy_file(const char* src, const char* dst) {
    char buf[8192];
    size_t n;
    int ok = 1;
    FILE* in = fopen(src, "rb");
    FILE* out;
    if (!in) {
        return -1;
    }
    out = fopen(dst, "wb");
    if (!out) {
        fclose(in);
        return -1;
    }
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            ok = 0;
            break;
        }
    }
    fclose(in);
    if (fclose(out) != 0) {
        ok = 0;
    }
    return ok ? 0 : -1;
}

static void find_root(const char* argv0) {
#ifdef _WIN32
    char buf[MAX_PATH_LEN];
    DWORD n = GetModuleFileNameA(NULL, buf, sizeof(buf));
    (void)argv0;
    if (n > 0 && n < sizeof(buf)) {
        char* p;
        buf[n] = '\0';
        for (p = buf; *p; p++) {
            if (*p == '\\') {
                *p = '/';
            }
        }
        p = strrchr(buf, '/');
        if (p) {
            *p = '\0';
            snprintf(g_root, sizeof(g_root), "%s", buf);
            return;
        }
    }
#else
    char buf[MAX_PATH_LEN];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        char* p;
        buf[n] = '\0';
        p = strrchr(buf, '/');
        if (p) {
            *p = '\0';
            snprintf(g_root, sizeof(g_root), "%s", buf);
            return;
        }
    }
    (void)argv0;
#endif
    snprintf(g_root, sizeof(g_root), ".");
}

static void timestamp(char* out, size_t size) {
    time_t t = time(NULL);
    struct tm* tm = localtime(&t);
    strftime(out, size, "%Y-%m-%d %H.%M", tm);
}

static void format_thousands(char* out, size_t size, unsigned v) {
    char digits[32];
    int len, i, j = 0;
    snprintf(digits, sizeof(digits), "%u", v);
    len = (int)strlen(digits);
    for (i = 0; i < len && j < (int)size - 1; i++) {
        if (i > 0 && (len - i) % 3 == 0 && j < (int)size - 1) {
            out[j++] = ',';
        }
        out[j++] = digits[i];
    }
    out[j] = '\0';
}

/* ------------------------------------------------------------------------- */
/* Save games                                                                 */
/* ------------------------------------------------------------------------- */

typedef struct {
    int valid;
    char slot_name[17];
    unsigned credits;
    unsigned rank;
    unsigned game_completed;
} SaveInfo;

static unsigned be32(const unsigned char* p) {
    return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | p[3];
}

/* Mirrors dethrace's LoadSavedGames(): exact size, version 6 and a matching checksum.
 * On disk the fields from credits (offset 652) to version (940) are big-endian;
 * the checksum is computed after converting them to little-endian. */
static int read_save(const char* path, SaveInfo* info) {
    unsigned char d[SAVE_SIZE + 1];
    unsigned char h[SAVE_SIZE];
    unsigned checksum = 0, c2, stored;
    size_t n;
    int i;
    FILE* f = fopen(path, "rb");
    memset(info, 0, sizeof(*info));
    if (!f) {
        return 0;
    }
    n = fread(d, 1, sizeof(d), f);
    fclose(f);
    if (n != SAVE_SIZE) {
        return 0;
    }
    memcpy(h, d, SAVE_SIZE);
    for (i = 652; i < 944; i += 4) {
        h[i] = d[i + 3];
        h[i + 1] = d[i + 2];
        h[i + 2] = d[i + 1];
        h[i + 3] = d[i];
    }
    for (i = 0; i < 944; i++) {
        c2 = (unsigned)(h[i] ^ 0xbd) + checksum;
        checksum ^= c2 << 25;
        checksum ^= c2 >> 7;
    }
    stored = (unsigned)h[944] | ((unsigned)h[945] << 8) | ((unsigned)h[946] << 16) | ((unsigned)h[947] << 24);
    if (be32(d + 940) != 6 || checksum != stored) {
        return 0;
    }
    memcpy(info->slot_name, d, 16);
    info->slot_name[16] = '\0';
    info->credits = be32(d + 652);
    info->rank = be32(d + 656);
    info->game_completed = be32(d + 664);
    info->valid = 1;
    return 1;
}

static void savegame_dir(char* out, size_t size, int game) {
    char tmp[MAX_PATH_LEN];
    path_join(tmp, sizeof(tmp), g_root, GAMES[game].data_dir);
    path_join(out, size, tmp, "DATA/SAVEGAME");
}

static void backups_dir(char* out, size_t size, int game) {
    char tmp[MAX_PATH_LEN];
    path_join(tmp, sizeof(tmp), g_root, "saves");
    path_join(out, size, tmp, GAMES[game].save_key);
}

typedef struct {
    char name[128];
    int saves;
    unsigned best_rank;
    time_t mtime;
} Backup;

static SaveInfo g_current[SAVE_SLOTS];
static int g_current_valid = 0;
static Backup g_backups[MAX_BACKUPS];
static int g_backup_count = 0;

static int scan_slots(const char* dir, SaveInfo* slots) {
    char p[MAX_PATH_LEN];
    int i, count = 0;
    for (i = 0; i < SAVE_SLOTS; i++) {
        snprintf(p, sizeof(p), "%s/SAVE%d", dir, i);
        if (read_save(p, &slots[i])) {
            count++;
        }
    }
    return count;
}

static int backup_cmp(const void* a, const void* b) {
    const Backup* x = a;
    const Backup* y = b;
    return (y->mtime > x->mtime) - (y->mtime < x->mtime);
}

static void refresh(void) {
    char dir[MAX_PATH_LEN], p[MAX_PATH_LEN];
    DIR* d;
    struct dirent* e;

    savegame_dir(dir, sizeof(dir), g_game);
    g_current_valid = scan_slots(dir, g_current);

    g_backup_count = 0;
    backups_dir(dir, sizeof(dir), g_game);
    d = opendir(dir);
    if (!d) {
        return;
    }
    while ((e = readdir(d)) != NULL && g_backup_count < MAX_BACKUPS) {
        SaveInfo slots[SAVE_SLOTS];
        struct stat st;
        Backup* b;
        int i;
        if (e->d_name[0] == '.') {
            continue;
        }
        path_join(p, sizeof(p), dir, e->d_name);
        if (stat(p, &st) != 0 || !S_ISDIR(st.st_mode)) {
            continue;
        }
        b = &g_backups[g_backup_count++];
        snprintf(b->name, sizeof(b->name), "%s", e->d_name);
        b->mtime = st.st_mtime;
        b->saves = scan_slots(p, slots);
        b->best_rank = 0;
        for (i = 0; i < SAVE_SLOTS; i++) {
            if (slots[i].valid && (b->best_rank == 0 || slots[i].rank < b->best_rank)) {
                b->best_rank = slots[i].rank;
            }
        }
    }
    closedir(d);
    qsort(g_backups, g_backup_count, sizeof(Backup), backup_cmp);
}

static void sanitize_name(char* out, size_t size, const char* in) {
    size_t j = 0;
    const char* s = in;
    while (*s == ' ' || *s == '.') {
        s++;
    }
    for (; *s && j < size - 1; s++) {
        unsigned char c = (unsigned char)*s;
        out[j++] = (isalnum(c) || c == ' ' || c == '-' || c == '_' || c == '.' || c == '(' || c == ')') ? (char)c : '_';
    }
    while (j > 0 && (out[j - 1] == ' ' || out[j - 1] == '.')) {
        j--;
    }
    out[j] = '\0';
}

/* Creates saves/<game>/<name> (made unique) and copies or moves all valid saves into it.
 * With move=1, the save game folder is emptied afterwards (invalid leftovers are deleted). */
static int make_backup(int game, const char* wanted_name, int move, char* made_name, size_t made_size) {
    char base[MAX_PATH_LEN], target[MAX_PATH_LEN], sdir[MAX_PATH_LEN], src[MAX_PATH_LEN], dst[MAX_PATH_LEN];
    char name[128];
    int i, n = 2, copied = 0;
    SaveInfo slots[SAVE_SLOTS];

    sanitize_name(name, sizeof(name), wanted_name);
    if (name[0] == '\0') {
        char ts[64];
        timestamp(ts, sizeof(ts));
        snprintf(name, sizeof(name), "Backup %s", ts);
    }
    backups_dir(base, sizeof(base), game);
    if (mkdirs(base) != 0) {
        return -1;
    }
    path_join(target, sizeof(target), base, name);
    while (file_exists(target)) {
        char numbered[160];
        snprintf(numbered, sizeof(numbered), "%s (%d)", name, n++);
        path_join(target, sizeof(target), base, numbered);
        if (n > 999) {
            return -1;
        }
    }
    if (MKDIR(target) != 0) {
        return -1;
    }
    if (made_name) {
        const char* last = strrchr(target, '/');
        snprintf(made_name, made_size, "%s", last ? last + 1 : target);
    }

    savegame_dir(sdir, sizeof(sdir), game);
    scan_slots(sdir, slots);
    for (i = 0; i < SAVE_SLOTS; i++) {
        if (!slots[i].valid) {
            continue;
        }
        snprintf(src, sizeof(src), "%s/SAVE%d", sdir, i);
        snprintf(dst, sizeof(dst), "%s/SAVE%d", target, i);
        if (copy_file(src, dst) != 0) {
            return -1;
        }
        copied++;
    }
    if (move) {
        for (i = 0; i < 10; i++) {
            snprintf(src, sizeof(src), "%s/SAVE%d", sdir, i);
            remove(src);
        }
    }
    return copied;
}

static void clear_saves(int game) {
    char sdir[MAX_PATH_LEN], p[MAX_PATH_LEN];
    int i;
    savegame_dir(sdir, sizeof(sdir), game);
    for (i = 0; i < 10; i++) {
        snprintf(p, sizeof(p), "%s/SAVE%d", sdir, i);
        remove(p);
    }
}

static void do_reset(int game) {
    char made[160], ts[64], name[128];
    if (g_current_valid == 0) {
        clear_saves(game);
        status(0, "%s: there were no saved games; the save folder is now empty.", GAMES[game].title);
        return;
    }
    timestamp(ts, sizeof(ts));
    snprintf(name, sizeof(name), "Before reset %s", ts);
    if (make_backup(game, name, 1, made, sizeof(made)) < 0) {
        status(1, "Reset failed: could not create the backup (nothing was deleted).");
        return;
    }
    status(0, "%s reset. Your previous saves were kept as backup \"%s\".", GAMES[game].title, made);
}

static void do_backup(int game, const char* name) {
    char made[160];
    int n;
    if (g_current_valid == 0) {
        status(1, "There are no saved games to back up.");
        return;
    }
    n = make_backup(game, name, 0, made, sizeof(made));
    if (n < 0) {
        status(1, "Backup failed.");
        return;
    }
    status(0, "Backed up %d save%s as \"%s\".", n, n == 1 ? "" : "s", made);
}

static void do_restore(int game, const char* backup) {
    char base[MAX_PATH_LEN], bdir[MAX_PATH_LEN], sdir[MAX_PATH_LEN], src[MAX_PATH_LEN], dst[MAX_PATH_LEN];
    char made[160] = "", ts[64], name[128];
    SaveInfo slots[SAVE_SLOTS];
    int i, restored = 0;

    backups_dir(base, sizeof(base), game);
    path_join(bdir, sizeof(bdir), base, backup);
    if (scan_slots(bdir, slots) == 0) {
        status(1, "Backup \"%s\" contains no valid saves.", backup);
        return;
    }
    if (g_current_valid > 0) {
        timestamp(ts, sizeof(ts));
        snprintf(name, sizeof(name), "Before restore %s", ts);
        if (make_backup(game, name, 1, made, sizeof(made)) < 0) {
            status(1, "Restore failed: could not back up the current saves (nothing was changed).");
            return;
        }
    } else {
        clear_saves(game);
    }
    savegame_dir(sdir, sizeof(sdir), game);
    mkdirs(sdir);
    for (i = 0; i < SAVE_SLOTS; i++) {
        if (!slots[i].valid) {
            continue;
        }
        snprintf(src, sizeof(src), "%s/SAVE%d", bdir, i);
        snprintf(dst, sizeof(dst), "%s/SAVE%d", sdir, i);
        if (copy_file(src, dst) == 0) {
            restored++;
        }
    }
    if (made[0]) {
        status(0, "Restored \"%s\" (%d save%s). The saves you had before are in backup \"%s\".", backup, restored,
            restored == 1 ? "" : "s", made);
    } else {
        status(0, "Restored \"%s\" (%d save%s).", backup, restored, restored == 1 ? "" : "s");
    }
}

static void do_delete_backup(int game, const char* backup) {
    char base[MAX_PATH_LEN], bdir[MAX_PATH_LEN], p[MAX_PATH_LEN];
    DIR* d;
    struct dirent* e;
    backups_dir(base, sizeof(base), game);
    path_join(bdir, sizeof(bdir), base, backup);
    d = opendir(bdir);
    if (d) {
        while ((e = readdir(d)) != NULL) {
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
                continue;
            }
            path_join(p, sizeof(p), bdir, e->d_name);
            remove(p);
        }
        closedir(d);
    }
    if (rmdir(bdir) != 0) {
        status(1, "Could not delete backup \"%s\".", backup);
        return;
    }
    status(0, "Deleted backup \"%s\".", backup);
}

/* ------------------------------------------------------------------------- */
/* dethrace.ini                                                               */
/* ------------------------------------------------------------------------- */

#define INI_MAX_LINES 512
static char* g_ini[INI_MAX_LINES];
static int g_ini_lines = 0;

static void ini_free(void) {
    int i;
    for (i = 0; i < g_ini_lines; i++) {
        free(g_ini[i]);
    }
    g_ini_lines = 0;
}

static int ini_load(void) {
    char path[MAX_PATH_LEN], line[1024];
    FILE* f;
    ini_free();
    path_join(path, sizeof(path), g_root, "dethrace.ini");
    f = fopen(path, "r");
    if (!f) {
        return -1;
    }
    while (fgets(line, sizeof(line), f) && g_ini_lines < INI_MAX_LINES) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
            line[--n] = '\0';
        }
        g_ini[g_ini_lines++] = strdup(line);
    }
    fclose(f);
    return 0;
}

static int ini_save(void) {
    char path[MAX_PATH_LEN], tmp[MAX_PATH_LEN];
    FILE* f;
    int i;
    path_join(path, sizeof(path), g_root, "dethrace.ini");
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "wb"); /* keep LF line endings on every OS */
    if (!f) {
        return -1;
    }
    for (i = 0; i < g_ini_lines; i++) {
        fprintf(f, "%s\n", g_ini[i]);
    }
    if (fclose(f) != 0) {
        remove(tmp);
        return -1;
    }
#ifdef _WIN32
    remove(path);
#endif
    return rename(tmp, path);
}

/* Returns the line index of key in section, or -1. *section_end receives the index where a new key may be inserted. */
static int ini_find(const char* section, const char* key, int* section_end) {
    int i, in_section = 0;
    size_t klen = strlen(key);
    *section_end = -1;
    for (i = 0; i < g_ini_lines; i++) {
        const char* s = g_ini[i];
        while (*s == ' ' || *s == '\t') {
            s++;
        }
        if (*s == '[') {
            char name[64];
            const char* close = strchr(s, ']');
            size_t n = close ? (size_t)(close - s - 1) : 0;
            if (n >= sizeof(name)) {
                n = sizeof(name) - 1;
            }
            memcpy(name, s + 1, n);
            name[n] = '\0';
            if (in_section) {
                break;
            }
            in_section = strcmp(name, section) == 0;
            if (in_section) {
                *section_end = i + 1;
            }
            continue;
        }
        if (in_section) {
            if (*s && *s != ';' && *s != '#') {
                *section_end = i + 1;
            }
            if (strncmp(s, key, klen) == 0) {
                const char* r = s + klen;
                while (*r == ' ' || *r == '\t') {
                    r++;
                }
                if (*r == '=') {
                    return i;
                }
            }
        }
    }
    return -1;
}

/* Copies the trimmed value of key into out; returns 0 if the key is missing. */
static int ini_get_str(const char* section, const char* key, char* out, size_t size) {
    int end;
    const char* v;
    size_t n;
    int i = ini_find(section, key, &end);
    if (i < 0) {
        return 0;
    }
    v = strchr(g_ini[i], '=') + 1;
    while (*v == ' ' || *v == '\t') {
        v++;
    }
    snprintf(out, size, "%s", v);
    n = strlen(out);
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\t')) {
        out[--n] = '\0';
    }
    return 1;
}

static int ini_get_int(const char* section, const char* key, int def) {
    int end;
    int i = ini_find(section, key, &end);
    if (i < 0) {
        return def;
    }
    return atoi(strchr(g_ini[i], '=') + 1);
}

static double ini_get_float(const char* section, const char* key, double def) {
    int end;
    int i = ini_find(section, key, &end);
    if (i < 0) {
        return def;
    }
    return atof(strchr(g_ini[i], '=') + 1);
}

static void ini_set_str(const char* section, const char* key, const char* value) {
    char line[256];
    int end, i;
    snprintf(line, sizeof(line), "%s = %s", key, value);
    i = ini_find(section, key, &end);
    if (i >= 0) {
        free(g_ini[i]);
        g_ini[i] = strdup(line);
    } else if (g_ini_lines + 2 < INI_MAX_LINES) {
        if (end < 0) {
            char hdr[80];
            snprintf(hdr, sizeof(hdr), "[%s]", section);
            g_ini[g_ini_lines++] = strdup(hdr);
            end = g_ini_lines;
        }
        memmove(&g_ini[end + 1], &g_ini[end], sizeof(char*) * (size_t)(g_ini_lines - end));
        g_ini[end] = strdup(line);
        g_ini_lines++;
    }
    if (ini_save() != 0) {
        status(1, "Could not write dethrace.ini.");
    }
}

static void ini_set_int(const char* section, const char* key, int value) {
    char v[32];
    snprintf(v, sizeof(v), "%d", value);
    ini_set_str(section, key, v);
}

/* ------------------------------------------------------------------------- */
/* Starting the game                                                          */
/* ------------------------------------------------------------------------- */

static int launch_game(int game, int display) {
    char engine[MAX_PATH_LEN];
    path_join(engine, sizeof(engine), g_root, ENGINE_NAME);
    if (!file_exists(engine)) {
        status(1, "%s was not found next to the launcher.", ENGINE_NAME);
        return 0;
    }
#ifdef _WIN32
    {
        char cmd[MAX_PATH_LEN * 2], root[MAX_PATH_LEN];
        char* p;
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        for (p = engine; *p; p++) {
            if (*p == '/') {
                *p = '\\';
            }
        }
        snprintf(root, sizeof(root), "%s", g_root);
        for (p = root; *p; p++) {
            if (*p == '/') {
                *p = '\\';
            }
        }
        if (display >= 0) {
            snprintf(cmd, sizeof(cmd), "\"%s\" --game %s --display=%d", engine, GAMES[game].id, display);
        } else {
            snprintf(cmd, sizeof(cmd), "\"%s\" --game %s", engine, GAMES[game].id);
        }
        memset(&si, 0, sizeof(si));
        si.cb = sizeof(si);
        memset(&pi, 0, sizeof(pi));
        if (!CreateProcessA(engine, cmd, NULL, NULL, FALSE, 0, NULL, root, &si, &pi)) {
            status(1, "Could not start %s (error %lu).", ENGINE_NAME, (unsigned long)GetLastError());
            return 0;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 1;
    }
#else
    {
        pid_t pid;
        signal(SIGCHLD, SIG_IGN);
        pid = fork();
        if (pid < 0) {
            status(1, "Could not start the game (fork failed).");
            return 0;
        }
        if (pid == 0) {
            setsid();
            if (chdir(g_root) != 0) {
                _exit(127);
            }
            if (display >= 0) {
                char display_arg[32];
                snprintf(display_arg, sizeof(display_arg), "--display=%d", display);
                execl(engine, engine, "--game", GAMES[game].id, display_arg, (char*)NULL);
            } else {
                execl(engine, engine, "--game", GAMES[game].id, (char*)NULL);
            }
            _exit(127);
        }
        return 1;
    }
#endif
}

/* Run by the host's /bin/sh with a percent-encoded file:// URI as $1. It asks the desktop's file
 * manager directly first: xdg-open follows the "folder" file association, which other programs (Wine,
 * editors) sometimes take over. No quotes are needed because the URI has no special characters. */
#define OPEN_FOLDER_SCRIPT \
    "dbus-send --session --print-reply --dest=org.freedesktop.FileManager1 /org/freedesktop/FileManager1 " \
    "org.freedesktop.FileManager1.ShowFolders array:string:$1 string: >/dev/null 2>&1 || exec xdg-open $1"

#define FILE_URI_LEN (MAX_PATH_LEN * 3 + 8)

/* Absolute Unix path -> file:// URI. */
static void file_uri(const char* path, char* out, size_t size) {
    static const char hex[] = "0123456789ABCDEF";
    size_t n = (size_t)snprintf(out, size, "file://");
    for (; *path && n + 4 <= size; path++) {
        unsigned char c = (unsigned char)*path;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("/-._", c)) {
            out[n++] = (char)c;
        } else {
            out[n++] = '%';
            out[n++] = hex[c >> 4];
            out[n++] = hex[c & 15];
        }
    }
    out[n] = '\0';
}

#ifdef _WIN32
/* Under Wine, "open" would show Wine's own Explorer: use the host's file manager instead.
 * Returns 0 on real Windows, or if the host command could not be started. */
static int open_folder_wine_host(const char* path) {
    typedef char*(CDECL * UnixFileNameFn)(const WCHAR*);
    UnixFileNameFn unix_file_name = (UnixFileNameFn)(void*)GetProcAddress(GetModuleHandleA("kernel32.dll"), "wine_get_unix_file_name");
    WCHAR wide[MAX_PATH_LEN];
    char uri[FILE_URI_LEN];
    char cmd[FILE_URI_LEN + 512];
    char* unix_path;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;

    if (!unix_file_name || !MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH_LEN)) {
        return 0;
    }
    unix_path = unix_file_name(wide);
    if (!unix_path) {
        return 0;
    }
    file_uri(unix_path, uri, sizeof(uri));
    HeapFree(GetProcessHeap(), 0, unix_path);
    snprintf(cmd, sizeof(cmd), "sh -c \"%s\" sh %s", OPEN_FOLDER_SCRIPT, uri);
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    if (!CreateProcessA("\\\\?\\unix\\bin\\sh", cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        return 0;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}
#endif

static void open_folder(const char* path) {
#ifdef _WIN32
    char p[MAX_PATH_LEN];
    char* c;
    snprintf(p, sizeof(p), "%s", path);
    for (c = p; *c; c++) {
        if (*c == '/') {
            *c = '\\';
        }
    }
    if (!open_folder_wine_host(p)) {
        ShellExecuteA(NULL, "open", p, NULL, NULL, SW_SHOWNORMAL);
    }
#else
    char full[PATH_MAX];
    char uri[FILE_URI_LEN];
    pid_t pid;
    if (!realpath(path, full)) {
        status(1, "Could not open %s.", path);
        return;
    }
    file_uri(full, uri, sizeof(uri));
    signal(SIGCHLD, SIG_IGN);
    pid = fork();
    if (pid == 0) {
        signal(SIGCHLD, SIG_DFL); /* the shell needs its children's exit codes */
        setsid();
        execl("/bin/sh", "sh", "-c", OPEN_FOLDER_SCRIPT, "sh", uri, (char*)NULL);
        _exit(127);
    }
#endif
}

/* ------------------------------------------------------------------------- */
/* Native folder / file pickers & background GOG importer                     */
/* ------------------------------------------------------------------------- */

#ifndef _WIN32
/* Runs a command with argv[] and captures its first stdout line into out.
 * Returns 1 if command exited 0 with non-empty output, 0 if cancelled, -1 if not found. */
static int run_picker_cmd(char* const argv[], char* out, size_t out_size) {
    int pipefd[2];
    pid_t pid;
    int st = 0;
    size_t total = 0;
    ssize_t n;
    if (pipe(pipefd) != 0) {
        return -1;
    }
    signal(SIGCHLD, SIG_DFL);
    pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        FILE* devnull;
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        devnull = fopen("/dev/null", "w");
        if (devnull) {
            dup2(fileno(devnull), STDERR_FILENO);
            fclose(devnull);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pipefd[1]);
    while (total + 1 < out_size && (n = read(pipefd[0], out + total, out_size - 1 - total)) > 0) {
        total += (size_t)n;
    }
    close(pipefd[0]);
    out[total] = '\0';
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) {
            break;
        }
    }
    if (!WIFEXITED(st) || WEXITSTATUS(st) == 127) {
        return -1;
    }
    if (WEXITSTATUS(st) != 0) {
        return 0;
    }
    while (total > 0 && (out[total - 1] == '\n' || out[total - 1] == '\r')) {
        out[--total] = '\0';
    }
    return total > 0 ? 1 : 0;
}
#endif

/* Returns 1 if a path was picked, 0 if cancelled, -1 if no native picker is available. */
static int pick_gog_source(int pick_file, char* out, size_t out_size) {
    char initial[MAX_PATH_LEN] = ".";
    if (pick_file && gog_is_file(out)) {
        char previous[MAX_PATH_LEN];
        snprintf(previous, sizeof(previous), "%s", out);
        gog_normalize_slashes(previous);
        gog_parent(previous, initial);
    }
#ifdef _WIN32
    if (pick_file) {
        OPENFILENAMEA ofn;
        char buf[MAX_PATH_LEN] = "";
        memset(&ofn, 0, sizeof(ofn));
        ofn.lStructSize = sizeof(ofn);
        ofn.lpstrFilter = "GOG installer or CD image\0*.exe;*.iso;*.bin;*.cue;*.gog\0All files (*.*)\0*.*\0";
        ofn.lpstrInitialDir = initial;
        ofn.lpstrFile = buf;
        ofn.nMaxFile = (DWORD)sizeof(buf);
        ofn.lpstrTitle = "Select GOG installer or CD image";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameA(&ofn)) {
            snprintf(out, out_size, "%s", buf);
            return 1;
        }
        return 0;
    } else {
        BROWSEINFOA bi;
        LPITEMIDLIST pidl;
        char buf[MAX_PATH] = "";
        CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        memset(&bi, 0, sizeof(bi));
        bi.lpszTitle = "Select CD drive or installed game folder";
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        pidl = SHBrowseForFolderA(&bi);
        if (pidl) {
            int ok = SHGetPathFromIDListA(pidl, buf) != 0;
            CoTaskMemFree(pidl);
            if (ok && buf[0]) {
                snprintf(out, out_size, "%s", buf);
                return 1;
            }
        }
        return 0;
    }
#else
    char tmp[MAX_PATH_LEN] = "";
    int r;
    if (pick_file) {
        char start[MAX_PATH_LEN + 16];
        snprintf(start, sizeof(start), "--filename=%s/", initial);
        char* z_argv[] = {
            "zenity", "--file-selection", start, "--title=Select GOG installer or CD image",
            "--file-filter=GOG installer or CD image | *.exe *.EXE *.iso *.ISO *.bin *.BIN *.cue *.CUE *.gog *.GOG", "--file-filter=All files | *", NULL
        };
        char* k_argv[] = {
            "kdialog", "--title", "Select GOG installer or CD image",
            "--getopenfilename", initial, "*.exe *.EXE *.iso *.ISO *.bin *.BIN *.cue *.CUE *.gog *.GOG|GOG installer or CD image", NULL
        };
        r = run_picker_cmd(z_argv, tmp, sizeof(tmp));
        if (r == -1) {
            r = run_picker_cmd(k_argv, tmp, sizeof(tmp));
        }
    } else {
        char* z_argv[] = {
            "zenity", "--file-selection", "--directory",
            "--title=Select CD mount or installed game folder", NULL
        };
        char* k_argv[] = {
            "kdialog", "--title", "Select CD mount or installed game folder",
            "--getexistingdirectory", ".", NULL
        };
        r = run_picker_cmd(z_argv, tmp, sizeof(tmp));
        if (r == -1) {
            r = run_picker_cmd(k_argv, tmp, sizeof(tmp));
        }
    }
    if (r == 1) {
        snprintf(out, out_size, "%s", tmp);
    }
    return r;
#endif
}

typedef struct {
    SDL_mutex* lock;
    SDL_Thread* thread;
    int open;
    int running;
    int done;
    int ok;
    float progress;
    nk_bool apply_wasd;
    nk_bool fill_splat_music;
    int no_picker_hint;
    char source_path[MAX_PATH_LEN];
    char stage[256];
    char result_msg[512];
} GogUi;

static void gog_ui_progress_cb(void* user, float progress, const char* stage) {
    GogUi* ui = (GogUi*)user;
    SDL_LockMutex(ui->lock);
    ui->progress = progress;
    snprintf(ui->stage, sizeof(ui->stage), "%s", stage ? stage : "");
    SDL_UnlockMutex(ui->lock);
}

static int gog_ui_worker(void* user) {
    GogUi* ui = (GogUi*)user;
    GogImportOptions opt;
    GogImportResult res;
    char src_copy[MAX_PATH_LEN];

    SDL_LockMutex(ui->lock);
    snprintf(src_copy, sizeof(src_copy), "%s", ui->source_path);
    opt.apply_wasd = ui->apply_wasd ? 1 : 0;
    opt.fill_splat_music = ui->fill_splat_music ? 1 : 0;
    SDL_UnlockMutex(ui->lock);

    opt.source = src_copy;
    opt.dest_root = g_root;
    opt.progress_cb = gog_ui_progress_cb;
    opt.progress_user = ui;

    gog_import_run(&opt, &res);

    SDL_LockMutex(ui->lock);
    ui->ok = res.ok;
    ui->progress = res.ok ? 1.0f : ui->progress;
    snprintf(ui->result_msg, sizeof(ui->result_msg), "%s", res.message);
    ui->running = 0;
    ui->done = 1;
    SDL_UnlockMutex(ui->lock);
    return 0;
}

static void gog_cli_progress_cb(void* user, float progress, const char* stage) {
    (void)user;
    printf("[%3d%%] %s\n", (int)(progress * 100.0f + 0.5f), stage ? stage : "");
    fflush(stdout);
}

static int run_cli_import(int argc, char** argv) {
    GogImportOptions opt;
    GogImportResult res;
    const char* source = NULL;
    const char* dest = g_root;
    int apply_wasd = 1;
    int fill_splat = 1;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--import-gog") == 0 && i + 1 < argc) {
            source = argv[++i];
        } else if (strcmp(argv[i], "--dest") == 0 && i + 1 < argc) {
            dest = argv[++i];
        } else if (strcmp(argv[i], "--no-wasd") == 0) {
            apply_wasd = 0;
        } else if (strcmp(argv[i], "--no-fill-splat-music") == 0) {
            fill_splat = 0;
        } else {
            fprintf(stderr, "Usage: %s --import-gog SOURCE [--dest DIR] [--no-wasd] [--no-fill-splat-music]\n", argv[0]);
            return 2;
        }
    }
    if (!source) {
        fprintf(stderr, "Usage: %s --import-gog SOURCE [--dest DIR] [--no-wasd] [--no-fill-splat-music]\n", argv[0]);
        return 2;
    }
    opt.source = source;
    opt.dest_root = dest;
    opt.apply_wasd = apply_wasd;
    opt.fill_splat_music = fill_splat;
    opt.progress_cb = gog_cli_progress_cb;
    opt.progress_user = NULL;
    gog_import_run(&opt, &res);
    if (res.ok) {
        printf("%s\n", res.message);
        return 0;
    }
    fprintf(stderr, "Error: %s\n", res.message);
    return 1;
}

static void check_data_ok(char data_ok[2]) {
    int i;
    for (i = 0; i < 2; i++) {
        char base[MAX_PATH_LEN], probe[MAX_PATH_LEN];
        path_join(base, sizeof(base), g_root, GAMES[i].data_dir);
        path_join(probe, sizeof(probe), base, "DATA/GENERAL.TXT");
        data_ok[i] = (char)file_exists(probe);
    }
}

/* dethrace falls back to the software renderer for game data without the 3dfx files (same probe) */
static int has_3dfx_assets(int game) {
    char base[MAX_PATH_LEN], probe[MAX_PATH_LEN];
    path_join(base, sizeof(base), g_root, GAMES[game].data_dir);
    path_join(probe, sizeof(probe), base, "DATA/PIXELMAP/SMOKE.PIX");
    return file_exists(probe);
}

/* ------------------------------------------------------------------------- */
/* UI                                                                         */
/* ------------------------------------------------------------------------- */

static struct nk_font* g_font_text;
static struct nk_font* g_font_small;
static struct nk_font* g_font_title;
static struct nk_font* g_font_button;

static const struct nk_color COL_RED = { 220, 48, 40, 255 };
static const struct nk_color COL_GREY = { 150, 150, 155, 255 };
static const struct nk_color COL_GREEN = { 110, 200, 110, 255 };
static const struct nk_color COL_TEXT = { 225, 225, 225, 255 };

static void set_style(struct nk_context* ctx) {
    struct nk_color t[NK_COLOR_COUNT];
    t[NK_COLOR_TEXT] = COL_TEXT;
    t[NK_COLOR_WINDOW] = nk_rgba(26, 26, 30, 255);
    t[NK_COLOR_HEADER] = nk_rgba(40, 40, 46, 255);
    t[NK_COLOR_BORDER] = nk_rgba(60, 60, 68, 255);
    t[NK_COLOR_BUTTON] = nk_rgba(52, 52, 60, 255);
    t[NK_COLOR_BUTTON_HOVER] = nk_rgba(72, 72, 82, 255);
    t[NK_COLOR_BUTTON_ACTIVE] = nk_rgba(150, 30, 26, 255);
    t[NK_COLOR_TOGGLE] = nk_rgba(55, 55, 62, 255);
    t[NK_COLOR_TOGGLE_HOVER] = nk_rgba(75, 75, 85, 255);
    t[NK_COLOR_TOGGLE_CURSOR] = COL_RED;
    t[NK_COLOR_SELECT] = nk_rgba(55, 55, 62, 255);
    t[NK_COLOR_SELECT_ACTIVE] = COL_RED;
    t[NK_COLOR_SLIDER] = nk_rgba(38, 38, 42, 255);
    t[NK_COLOR_SLIDER_CURSOR] = COL_RED;
    t[NK_COLOR_SLIDER_CURSOR_HOVER] = nk_rgba(240, 70, 60, 255);
    t[NK_COLOR_SLIDER_CURSOR_ACTIVE] = nk_rgba(255, 90, 80, 255);
    t[NK_COLOR_PROPERTY] = nk_rgba(38, 38, 42, 255);
    t[NK_COLOR_EDIT] = nk_rgba(38, 38, 44, 255);
    t[NK_COLOR_EDIT_CURSOR] = COL_TEXT;
    t[NK_COLOR_COMBO] = nk_rgba(52, 52, 60, 255);
    t[NK_COLOR_CHART] = nk_rgba(38, 38, 42, 255);
    t[NK_COLOR_CHART_COLOR] = COL_RED;
    t[NK_COLOR_CHART_COLOR_HIGHLIGHT] = nk_rgba(255, 0, 0, 255);
    t[NK_COLOR_SCROLLBAR] = nk_rgba(34, 34, 38, 255);
    t[NK_COLOR_SCROLLBAR_CURSOR] = nk_rgba(80, 80, 90, 255);
    t[NK_COLOR_SCROLLBAR_CURSOR_HOVER] = nk_rgba(100, 100, 110, 255);
    t[NK_COLOR_SCROLLBAR_CURSOR_ACTIVE] = nk_rgba(120, 120, 130, 255);
    t[NK_COLOR_TAB_HEADER] = nk_rgba(40, 40, 46, 255);
    t[NK_COLOR_KNOB] = t[NK_COLOR_SLIDER];
    t[NK_COLOR_KNOB_CURSOR] = COL_RED;
    t[NK_COLOR_KNOB_CURSOR_HOVER] = t[NK_COLOR_SLIDER_CURSOR_HOVER];
    t[NK_COLOR_KNOB_CURSOR_ACTIVE] = t[NK_COLOR_SLIDER_CURSOR_ACTIVE];
    nk_style_from_table(ctx, t);
    ctx->style.window.padding = nk_vec2(14, 10);
    ctx->style.window.group_padding = nk_vec2(10, 8);
    ctx->style.window.spacing = nk_vec2(8, 6);
    ctx->style.button.rounding = 4;
    ctx->style.window.group_border_color = nk_rgba(60, 60, 68, 255);
}

static int play_button(struct nk_context* ctx, const char* label) {
    struct nk_style_button style = ctx->style.button;
    int pressed;
    style.normal = nk_style_item_color(nk_rgba(170, 28, 22, 255));
    style.hover = nk_style_item_color(nk_rgba(205, 40, 32, 255));
    style.active = nk_style_item_color(nk_rgba(130, 20, 16, 255));
    style.text_normal = nk_rgba(255, 255, 255, 255);
    style.text_hover = nk_rgba(255, 255, 255, 255);
    style.text_active = nk_rgba(255, 255, 255, 255);
    style.rounding = 6;
    nk_style_push_font(ctx, &g_font_button->handle);
    pressed = nk_button_label_styled(ctx, &style, label);
    nk_style_pop_font(ctx);
    return pressed;
}

static void small_label(struct nk_context* ctx, const char* text, struct nk_color col) {
    nk_style_push_font(ctx, &g_font_small->handle);
    nk_label_colored(ctx, text, NK_TEXT_LEFT, col);
    nk_style_pop_font(ctx);
}

typedef struct {
    nk_bool fullscreen, emulate3dfx, hires, cutscenes, physics, smooth_camera, sound, far_peds, widescreen;
    int fps_index;
    int scale_index;
    int idle_index;
    int aa_index;
} Settings;

static const char* SCALE_LABELS[] = { "1x", "1.5x", "2x", "3x" };
static const char* SCALE_VALUES[] = { "1", "1.5", "2", "3" };
static const char* SCALE_SIZES[] = { "640 x 480", "960 x 720", "1280 x 960", "1920 x 1440" };
/* Widescreen with the 3dfx renderer: 16:9 at the same heights (as dethrace's scaled_window_size) */
static const char* SCALE_SIZES_WIDE[] = { "854 x 480", "1280 x 720", "1708 x 960", "2560 x 1440" };
#define SCALE_COUNT 4

static const char* FPS_LABELS[] = { "30", "60", "120", "144", "240", "Monitor" };
static const int FPS_VALUES[] = { 30, 60, 120, 144, 240, 0 };
#define FPS_COUNT 6

/* MenuIdleTimeout: seconds the start-up main menu waits before replaying the intro (0 = never) */
static const char* IDLE_LABELS[] = { "30 s", "1 min", "2 min", "5 min", "Never" };
static const int IDLE_VALUES[] = { 30, 60, 120, 300, 0 };
#define IDLE_COUNT 5

/* Antialiasing: OpenGL multisample anti-aliasing samples (3dfx renderer only, 0 = off) */
static const char* AA_LABELS[] = { "Off", "2x", "4x", "8x" };
static const int AA_VALUES[] = { 0, 2, 4, 8 };
#define AA_COUNT 4

static void settings_load(Settings* s) {
    int fps, i;
    ini_load();
    s->fullscreen = ini_get_int("General", "Windowed", 1) == 0;
    s->emulate3dfx = ini_get_int("General", "Emulate3DFX", 0) != 0;
    s->hires = ini_get_int("General", "Hires", 1) != 0;
    s->widescreen = ini_get_int("General", "Widescreen", 1) != 0;
    s->cutscenes = ini_get_int("General", "Cutscenes", 0) != 0;
    s->physics = ini_get_int("General", "PhysicsPerFrame", 0) != 0;
    s->smooth_camera = ini_get_int("General", "SmoothCamera", 1) != 0;
    s->sound = ini_get_int("Sound", "Enabled", 1) != 0;
    {
        double sc = ini_get_float("General", "WindowScale", 2.0);
        s->scale_index = sc < 1.25 ? 0 : sc < 1.75 ? 1 : sc < 2.5 ? 2 : 3;
    }
    fps = ini_get_int("General", "FPSLimit", 60);
    s->fps_index = 1;
    for (i = 0; i < FPS_COUNT; i++) {
        if (FPS_VALUES[i] == fps) {
            s->fps_index = i;
        }
    }
    {
        int aa = ini_get_int("General", "Antialiasing", 4);
        s->aa_index = -1; /* a value set by hand that has no button: highlight none */
        for (i = 0; i < AA_COUNT; i++) {
            if (AA_VALUES[i] == aa) {
                s->aa_index = i;
            }
        }
        int idle = ini_get_int("General", "MenuIdleTimeout", 120);
        s->idle_index = -1; /* a value set by hand that has no button: highlight none */
        for (i = 0; i < IDLE_COUNT; i++) {
            if (IDLE_VALUES[i] == idle) {
                s->idle_index = i;
            }
        }
    }
    {
        /* PedestrianDistance: auto (default) / original / a number */
        char v[32];
        s->far_peds = 1;
        if (ini_get_str("General", "PedestrianDistance", v, sizeof(v))) {
            s->far_peds = !(strcmp(v, "original") == 0 || strcmp(v, "0") == 0);
        }
    }
}

/* Returns whether the mouse is over the setting (checkbox, label or hint). */
static nk_bool toggle(struct nk_context* ctx, const char* label, const char* hint, nk_bool* value, const char* section,
    const char* key, int invert) {
    nk_bool before = *value;
    struct nk_rect area;
    nk_layout_row_dynamic(ctx, 24, 1);
    area = nk_widget_bounds(ctx);
    nk_checkbox_label(ctx, label, value);
    if (hint) {
        struct nk_rect hint_area;
        nk_layout_row_dynamic(ctx, 14, 1);
        hint_area = nk_widget_bounds(ctx);
        area.h = hint_area.y + hint_area.h - area.y;
        small_label(ctx, hint, COL_GREY);
    }
    if (before != *value && key != NULL) {
        ini_set_int(section, key, invert ? !*value : !!*value);
    }
    /* Not where the setting is scrolled out of the panel. */
    return nk_input_is_mouse_hovering_rect(&ctx->input, area)
        && nk_input_is_mouse_hovering_rect(&ctx->input, ctx->current->layout->clip);
}

/* Like nk_tooltip, but with several lines, and moved to stay inside the window. Call it last: Nuklear ignores the
   mouse and keyboard in everything that comes after a tooltip. */
static void tooltip_lines(struct nk_context* ctx, const char* const* lines, int count, float window_w, float window_h) {
    const struct nk_style_window* style = &ctx->style.window;
    const struct nk_user_font* font = &g_font_small->handle;
    const struct nk_vec2 mouse = ctx->input.mouse.pos;
    const float row_h = 17;
    struct nk_vec2 offset = nk_vec2(14, 18);
    float w = 0, h;
    int i;
    for (i = 0; i < count; i++) {
        float line_w = font->width(font->userdata, font->height, lines[i], nk_strlen(lines[i]));
        w = NK_MAX(w, line_w);
    }
    w += 2 * (style->popup_padding.x + style->popup_border) + 2;
    h = count * (row_h + style->spacing.y) + 2 * (style->popup_padding.y + style->popup_border);
    offset.x = NK_MIN(offset.x, window_w - 8 - w - mouse.x);
    if (mouse.y + offset.y + h > window_h - 8) {
        offset.y = -h - 8;
    }
    if (nk_tooltip_begin_offset(ctx, w, NK_TOP_LEFT, offset)) {
        nk_layout_row_dynamic(ctx, row_h, 1);
        for (i = 0; i < count; i++) {
            small_label(ctx, lines[i], COL_TEXT);
        }
        nk_tooltip_end(ctx);
    }
}

enum { CONFIRM_NONE, CONFIRM_RESET, CONFIRM_RESTORE, CONFIRM_DELETE };

int main(int argc, char** argv) {
    SDL_Window* win;
    int win_h;
    SDL_Renderer* renderer;
    struct nk_context* ctx;
    float font_scale = 1.0f;
    int running = 1;
    Settings settings;
    char backup_name[96] = "";
    int naming = 0;
    int confirm = CONFIRM_NONE;
    char confirm_target[128] = "";
    nk_bool camera_hovered = nk_false;
    char data_ok[2];
    GogUi gog;
    int i;

    find_root(argv[0]);
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--import-gog") == 0) {
            return run_cli_import(argc, argv);
        }
    }

    memset(&gog, 0, sizeof(gog));
    gog.apply_wasd = nk_true;
    gog.fill_splat_music = nk_true;

    settings_load(&settings);
    check_data_ok(data_ok);
    if (!data_ok[0] && data_ok[1]) {
        g_game = 1;
    }
    refresh();

    SDL_SetHint(SDL_HINT_VIDEO_HIGHDPI_DISABLED, "0");
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    gog.lock = SDL_CreateMutex();
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
    {
        /* Tall enough for every setting without scrolling, but never taller than the usable screen
           (the settings panel scrolls if it has to). */
        SDL_Rect usable;
        win_h = 1000;
        if (SDL_GetDisplayUsableBounds(0, &usable) == 0 && usable.h > 0 && usable.h - 40 < win_h) {
            win_h = usable.h - 40 < 560 ? 560 : usable.h - 40;
        }
    }
    win = SDL_CreateWindow("Carmageddon Launcher", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 940, win_h,
        SDL_WINDOW_SHOWN | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE);
    if (!win) {
        fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Surface *icon_surf = SDL_CreateRGBSurfaceWithFormatFrom(
        launcher_icon_rgba, LAUNCHER_ICON_SIZE, LAUNCHER_ICON_SIZE, 32,
        LAUNCHER_ICON_SIZE * 4, SDL_PIXELFORMAT_RGBA32);
    if (icon_surf) {
        SDL_SetWindowIcon(win, icon_surf);
        SDL_FreeSurface(icon_surf);
    }
    SDL_SetWindowMinimumSize(win, 760, 560);
    renderer = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) {
        renderer = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!renderer) {
        fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
        return 1;
    }
    {
        int rw, rh, ww, wh;
        SDL_GetRendererOutputSize(renderer, &rw, &rh);
        SDL_GetWindowSize(win, &ww, &wh);
        if (ww > 0 && rw != ww) {
            float sx = (float)rw / (float)ww, sy = (float)rh / (float)wh;
            SDL_RenderSetScale(renderer, sx, sy);
            font_scale = sy;
        }
    }

    ctx = nk_sdl_init(win, renderer);
    {
        struct nk_font_atlas* atlas;
        struct nk_font_config cfg = nk_font_config(0);
        cfg.oversample_h = 2;
        cfg.oversample_v = 2;
        nk_sdl_font_stash_begin(&atlas);
        g_font_text = nk_font_atlas_add_from_memory(atlas, (void*)font_regular, sizeof(font_regular), 17 * font_scale, &cfg);
        g_font_small = nk_font_atlas_add_from_memory(atlas, (void*)font_regular, sizeof(font_regular), 13.5f * font_scale, &cfg);
        g_font_title = nk_font_atlas_add_from_memory(atlas, (void*)font_bold, sizeof(font_bold), 34 * font_scale, &cfg);
        g_font_button = nk_font_atlas_add_from_memory(atlas, (void*)font_bold, sizeof(font_bold), 22 * font_scale, &cfg);
        nk_sdl_font_stash_end();
        g_font_text->handle.height /= font_scale;
        g_font_small->handle.height /= font_scale;
        g_font_title->handle.height /= font_scale;
        g_font_button->handle.height /= font_scale;
        nk_style_set_font(ctx, &g_font_text->handle);
    }
    set_style(ctx);

    while (running) {
        SDL_Event evt;
        int ww, wh;
        int imp_running, imp_done, imp_ok;
        float imp_progress;
        char imp_stage[256], imp_result[512];

        SDL_LockMutex(gog.lock);
        imp_running = gog.running;
        imp_done = gog.done;
        imp_ok = gog.ok;
        imp_progress = gog.progress;
        snprintf(imp_stage, sizeof(imp_stage), "%s", gog.stage);
        snprintf(imp_result, sizeof(imp_result), "%s", gog.result_msg);
        if (gog.done) {
            gog.done = 0;
        }
        SDL_UnlockMutex(gog.lock);

        if (imp_done && gog.thread) {
            SDL_WaitThread(gog.thread, NULL);
            gog.thread = NULL;
            ini_load(); /* Import can change General settings on disk. */
            check_data_ok(data_ok);
            if (!data_ok[g_game] && data_ok[1 - g_game]) {
                g_game = 1 - g_game;
            }
            refresh();
            /* The popup wraps the full result. Keep the one-line footer short. */
            status(!imp_ok, "%s", imp_ok ? "Game data imported." : "Import failed. See the import dialog for details.");
        }

        nk_input_begin(ctx);
        /* Process events, but end the frame after a mouse button change so a quick
         * press+release is not merged into one frame (Nuklear would miss the click). */
        if (SDL_WaitEventTimeout(&evt, imp_running ? 50 : 250)) {
            do {
                if (evt.type == SDL_QUIT) {
                    running = 0;
                }
                if (evt.type == SDL_WINDOWEVENT && evt.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
                    refresh(); /* backups may have been added or removed in the file manager */
                }
                if (evt.type == SDL_DROPFILE && evt.drop.file) {
                    if (!imp_running) {
                        snprintf(gog.source_path, sizeof(gog.source_path), "%s", evt.drop.file);
                        gog.result_msg[0] = '\0';
                        gog.no_picker_hint = 0;
                        gog.open = 1;
                    }
                    SDL_free(evt.drop.file);
                }
                if (evt.type == SDL_KEYDOWN && evt.key.keysym.sym == SDLK_ESCAPE && confirm == CONFIRM_NONE && !naming) {
                    if (gog.open) {
                        if (!imp_running) {
                            gog.open = 0;
                        }
                    } else {
                        running = 0;
                    }
                }
                nk_sdl_handle_event(&evt);
                if (evt.type == SDL_MOUSEBUTTONDOWN || evt.type == SDL_MOUSEBUTTONUP) {
                    break;
                }
            } while (SDL_PollEvent(&evt));
        }
        nk_input_end(ctx);
        SDL_GetWindowSize(win, &ww, &wh);

        if (nk_begin(ctx, "main", nk_rect(0, 0, (float)ww, (float)wh), NK_WINDOW_NO_SCROLLBAR | NK_WINDOW_BACKGROUND)) {
            struct nk_rect region = nk_window_get_content_region(ctx);
            float used;
            static const float hdr_ratio[] = { 0.72f, 0.28f };
            static const float top_ratio[] = { 0.25f, 0.25f, 0.5f };
            float col_w[2];

            /* Header */
            nk_layout_row(ctx, NK_DYNAMIC, 42, 2, hdr_ratio);
            nk_style_push_font(ctx, &g_font_title->handle);
            nk_label_colored(ctx, "CARMAGEDDON", NK_TEXT_LEFT, COL_RED);
            nk_style_pop_font(ctx);
            {
                struct nk_style_button bstyle = ctx->style.button;
                const char* imp_label = (!data_ok[0] || !data_ok[1]) ? "Import game data..." : "Re-import data...";
                if (!data_ok[0] || !data_ok[1]) {
                    bstyle.normal = nk_style_item_color(nk_rgba(170, 28, 22, 255));
                    bstyle.hover = nk_style_item_color(nk_rgba(205, 40, 32, 255));
                    bstyle.active = nk_style_item_color(nk_rgba(130, 20, 16, 255));
                    bstyle.text_normal = nk_rgba(255, 255, 255, 255);
                    bstyle.text_hover = nk_rgba(255, 255, 255, 255);
                }
                if (nk_button_label_styled(ctx, &bstyle, imp_label)) {
                    gog.open = 1;
                    gog.no_picker_hint = 0;
                }
            }
            nk_layout_row_dynamic(ctx, 18, 1);
            if (!data_ok[0] && !data_ok[1]) {
                small_label(ctx, "Drag in a CD folder, disc image, GOG Max Pack folder or GOG installer to get started.",
                    COL_RED);
            } else {
                small_label(ctx, "Max Pack  -  native launcher (dethrace)", COL_GREY);
            }
            nk_layout_row_dynamic(ctx, 6, 1);
            nk_spacing(ctx, 1);

            /* Game choice + play */
            nk_layout_row(ctx, NK_DYNAMIC, 52, 3, top_ratio);
            for (i = 0; i < 2; i++) {
                if (nk_option_label(ctx, GAMES[i].title, g_game == i) && g_game != i) {
                    g_game = i;
                    naming = 0;
                    g_status[0] = '\0';
                    refresh();
                }
            }
            {
                char label[64];
                snprintf(label, sizeof(label), "PLAY %s", g_game == 0 ? "CARMAGEDDON" : "SPLAT PACK");
                if (play_button(ctx, label)) {
                    if (!data_ok[g_game]) {
                        status(1, "Game data folder %s is missing. Import it from CD or GOG Max Pack.", GAMES[g_game].data_dir);
                        gog.open = 1;
                    } else if (launch_game(g_game, SDL_GetWindowDisplayIndex(win))) {
                        running = 0;
                    }
                }
            }
            nk_layout_row_dynamic(ctx, 8, 1);
            {
                /* Fill the remaining height, leaving room for the status line below. */
                struct nk_rect gap = nk_widget_bounds(ctx);
                float sp = ctx->style.window.spacing.y;
                used = (gap.y + gap.h + sp) - region.y + (24 + sp) + ctx->style.window.padding.y;
            }
            nk_spacing(ctx, 1);
            /* Whole pixels: Nuklear rounds rows in a panel of fractional width up to a pixel too wide, and then
               shows a horizontal scrollbar. */
            col_w[0] = (float)(int)((region.w - ctx->style.window.spacing.x) * 0.44f);
            col_w[1] = (float)(int)(region.w - ctx->style.window.spacing.x - col_w[0]);
            nk_layout_row(ctx, NK_STATIC, region.h - used, 2, col_w);

            /* Settings column */
            camera_hovered = nk_false;
            if (nk_group_begin(ctx, "Settings (both games)", NK_WINDOW_BORDER | NK_WINDOW_TITLE)) {
                toggle(ctx, "Start in fullscreen", "Alt+Enter switches in-game; never exclusive", &settings.fullscreen, "General",
                    "Windowed", 1);
                toggle(ctx, "3dfx renderer", "Smooth, filtered textures (OpenGL)", &settings.emulate3dfx, "General",
                    "Emulate3DFX", 0);
                toggle(ctx, "Widescreen", "3D fills wide screens; dashboard stays 4:3", &settings.widescreen, "General",
                    "Widescreen", 0);
                toggle(ctx, "High resolution", "640 x 480 instead of 320 x 200", &settings.hires, "General", "Hires", 0);
                toggle(ctx, "Videos", "Intro and in-between cutscenes", &settings.cutscenes, "General", "Cutscenes", 0);
                toggle(ctx, "Smooth physics", "Physics every frame (less judder)", &settings.physics, "General",
                    "PhysicsPerFrame", 0);
                camera_hovered = toggle(ctx, "Smooth camera", "Smooth chase view, no cockpit shake (off = 1997)",
                    &settings.smooth_camera, "General", "SmoothCamera", 0);
                toggle(ctx, "Sound and music", NULL, &settings.sound, "Sound", "Enabled", 0);
                {
                    nk_bool before = settings.far_peds;
                    toggle(ctx, "Far pedestrians", "Drawn as far as the scenery, not just nearby", &settings.far_peds,
                        NULL, NULL, 0);
                    if (before != settings.far_peds) {
                        ini_set_str("General", "PedestrianDistance", settings.far_peds ? "auto" : "original");
                    }
                }
                nk_layout_row_dynamic(ctx, 6, 1);
                nk_spacing(ctx, 1);
                {
                    int k;
                    char hint[96];
                    static const float rl[] = { 0.36f, 0.64f };
                    nk_layout_row(ctx, NK_DYNAMIC, 22, 2, rl);
                    nk_label(ctx, "Window size", NK_TEXT_LEFT);
                    /* Hires does not matter here: the 3dfx renderer always runs at 640x480. */
                    snprintf(hint, sizeof(hint), "%s pixels",
                        (settings.widescreen && settings.emulate3dfx && has_3dfx_assets(g_game) ? SCALE_SIZES_WIDE
                                                                                                : SCALE_SIZES)[settings.scale_index]);
                    small_label(ctx, hint, COL_GREY);
                    nk_layout_row_dynamic(ctx, 28, SCALE_COUNT);
                    for (k = 0; k < SCALE_COUNT; k++) {
                        nk_bool sel = settings.scale_index == k;
                        if (nk_selectable_label(ctx, SCALE_LABELS[k], NK_TEXT_CENTERED, &sel) && sel && settings.scale_index != k) {
                            settings.scale_index = k;
                            ini_set_str("General", "WindowScale", SCALE_VALUES[k]);
                        }
                    }
                    nk_layout_row_dynamic(ctx, 16, 1);
                    small_label(ctx, "In-game: Ctrl+Alt+1 / 2 / 3 = 1x / 1.5x / 2x", COL_GREY);
                    nk_layout_row(ctx, NK_DYNAMIC, 22, 2, rl);
                    nk_label(ctx, "Frame-rate limit", NK_TEXT_LEFT);
                    small_label(ctx, "Monitor = your screen's refresh rate", COL_GREY);
                    {
                        static const float fps_ratio[] = { 0.14f, 0.14f, 0.15f, 0.15f, 0.15f, 0.27f };
                        nk_layout_row(ctx, NK_DYNAMIC, 28, FPS_COUNT, fps_ratio);
                    }
                    for (k = 0; k < FPS_COUNT; k++) {
                        nk_bool sel = settings.fps_index == k;
                        if (nk_selectable_label(ctx, FPS_LABELS[k], NK_TEXT_CENTERED, &sel) && sel && settings.fps_index != k) {
                            settings.fps_index = k;
                            ini_set_int("General", "FPSLimit", FPS_VALUES[k]);
                        }
                    }
                    nk_layout_row(ctx, NK_DYNAMIC, 22, 2, rl);
                    nk_label(ctx, "Anti-aliasing", NK_TEXT_LEFT);
                    small_label(ctx, "Smooth edges (3dfx renderer)", COL_GREY);
                    nk_layout_row_dynamic(ctx, 28, AA_COUNT);
                    for (k = 0; k < AA_COUNT; k++) {
                        nk_bool sel = settings.aa_index == k;
                        if (nk_selectable_label(ctx, AA_LABELS[k], NK_TEXT_CENTERED, &sel) && sel && settings.aa_index != k) {
                            settings.aa_index = k;
                            ini_set_int("General", "Antialiasing", AA_VALUES[k]);
                        }
                    }
                    nk_layout_row_dynamic(ctx, 22, 1);
                    nk_label(ctx, "Idle main menu replays the intro after", NK_TEXT_LEFT);
                    nk_layout_row_dynamic(ctx, 28, IDLE_COUNT);
                    for (k = 0; k < IDLE_COUNT; k++) {
                        nk_bool sel = settings.idle_index == k;
                        if (nk_selectable_label(ctx, IDLE_LABELS[k], NK_TEXT_CENTERED, &sel) && sel && settings.idle_index != k) {
                            settings.idle_index = k;
                            ini_set_int("General", "MenuIdleTimeout", IDLE_VALUES[k]);
                        }
                    }
                }
                nk_group_end(ctx);
            }

            /* Save games column */
            {
                char title[96];
                snprintf(title, sizeof(title), "Saved games - %s", GAMES[g_game].title);
                if (nk_group_begin(ctx, title, NK_WINDOW_BORDER | NK_WINDOW_TITLE)) {
                    static const float r2[] = { 0.5f, 0.5f };
                    static const float r3[] = { 0.56f, 0.22f, 0.22f };
                    char line[256], money[32];

                    nk_layout_row_dynamic(ctx, 22, 1);
                    nk_label(ctx, "Current saves", NK_TEXT_LEFT);
                    if (g_current_valid == 0) {
                        nk_layout_row_dynamic(ctx, 20, 1);
                        small_label(ctx, "None - choose New Game in the game to start fresh.", COL_GREY);
                    }
                    for (i = 0; i < SAVE_SLOTS; i++) {
                        if (!g_current[i].valid) {
                            continue;
                        }
                        format_thousands(money, sizeof(money), g_current[i].credits);
                        snprintf(line, sizeof(line), "Slot %d:  %s   -   rank %u   -   %s credits%s", i + 1,
                            g_current[i].slot_name, g_current[i].rank, money,
                            g_current[i].game_completed ? "   -   completed" : "");
                        nk_layout_row_dynamic(ctx, 20, 1);
                        small_label(ctx, line, COL_TEXT);
                    }
                    nk_layout_row_dynamic(ctx, 4, 1);
                    nk_spacing(ctx, 1);

                    if (!naming) {
                        nk_layout_row(ctx, NK_DYNAMIC, 30, 2, r2);
                        if (nk_button_label(ctx, "Back up current saves")) {
                            if (g_current_valid == 0) {
                                status(1, "There are no saved games to back up.");
                            } else {
                                char ts[64];
                                timestamp(ts, sizeof(ts));
                                snprintf(backup_name, sizeof(backup_name), "Backup %s", ts);
                                naming = 1;
                            }
                        }
                        if (nk_button_label(ctx, "Reset (start fresh)")) {
                            confirm = CONFIRM_RESET;
                        }
                    } else {
                        static const float rn[] = { 0.6f, 0.2f, 0.2f };
                        nk_layout_row_dynamic(ctx, 18, 1);
                        small_label(ctx, "Name for the backup:", COL_GREY);
                        nk_layout_row(ctx, NK_DYNAMIC, 30, 3, rn);
                        nk_flags edit_state = nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER,
                            backup_name, sizeof(backup_name), nk_filter_default);
                        if (nk_button_label(ctx, "Save") || (edit_state & NK_EDIT_COMMITED)) {
                            do_backup(g_game, backup_name);
                            naming = 0;
                            refresh();
                        }
                        if (nk_button_label(ctx, "Cancel")) {
                            naming = 0;
                        }
                    }

                    nk_layout_row_dynamic(ctx, 10, 1);
                    nk_spacing(ctx, 1);
                    {
                        static const float rb[] = { 0.38f, 0.22f, 0.4f };
                        nk_layout_row(ctx, NK_DYNAMIC, 26, 3, rb);
                        nk_label(ctx, "Backups", NK_TEXT_LEFT);
                        if (nk_button_label(ctx, "Refresh")) {
                            refresh();
                            status(0, "Backup list refreshed.");
                        }
                        if (nk_button_label(ctx, "Open backups folder")) {
                            char dir[MAX_PATH_LEN];
                            backups_dir(dir, sizeof(dir), g_game);
                            mkdirs(dir);
                            open_folder(dir);
                        }
                    }
                    if (g_backup_count == 0) {
                        nk_layout_row_dynamic(ctx, 20, 1);
                        small_label(ctx, "No backups yet.", COL_GREY);
                    }
                    for (i = 0; i < g_backup_count; i++) {
                        char info[96], when[40];
                        struct tm* tm = localtime(&g_backups[i].mtime);
                        strftime(when, sizeof(when), "%Y-%m-%d %H:%M", tm);
                        if (g_backups[i].saves > 0) {
                            snprintf(info, sizeof(info), "%d save%s, best rank %u  -  %s", g_backups[i].saves,
                                g_backups[i].saves == 1 ? "" : "s", g_backups[i].best_rank, when);
                        } else {
                            snprintf(info, sizeof(info), "no valid saves  -  %s", when);
                        }
                        nk_layout_row(ctx, NK_DYNAMIC, 22, 3, r3);
                        nk_label(ctx, g_backups[i].name, NK_TEXT_LEFT);
                        if (nk_button_label(ctx, "Restore")) {
                            confirm = CONFIRM_RESTORE;
                            snprintf(confirm_target, sizeof(confirm_target), "%s", g_backups[i].name);
                        }
                        if (nk_button_label(ctx, "Delete")) {
                            confirm = CONFIRM_DELETE;
                            snprintf(confirm_target, sizeof(confirm_target), "%s", g_backups[i].name);
                        }
                        nk_layout_row_dynamic(ctx, 18, 1);
                        small_label(ctx, info, COL_GREY);
                    }
                    nk_group_end(ctx);
                }
            }

            /* Status line */
            nk_layout_row_dynamic(ctx, 24, 1);
            if (g_status[0]) {
                small_label(ctx, g_status, g_status_error ? COL_RED : COL_GREEN);
            } else {
                small_label(ctx, "Settings are saved immediately to dethrace.ini.  Esc closes the launcher.", COL_GREY);
            }

            /* Tooltip, not over a dialog and not while the mouse is outside the window */
            if (camera_hovered && confirm == CONFIRM_NONE && !gog.open && SDL_GetMouseFocus() == win) {
                static const char* const camera_tip[] = {
                    "On: smooths the chase camera at all speeds, so bumps, bends,",
                    "knocks, walls and being stuck or rammed do not shake the view.",
                    "In the cockpit, impacts no longer shake the dashboard.",
                    "Off: restores the original 1997 style for both, 1:1.",
                };
                tooltip_lines(ctx, camera_tip, (int)(sizeof(camera_tip) / sizeof(camera_tip[0])), (float)ww, (float)wh);
            }

            /* Confirmation dialog */
            if (confirm != CONFIRM_NONE) {
                float pw = 520, ph = 200;
                struct nk_rect r = nk_rect((ww - pw) / 2 - ctx->style.window.padding.x, (wh - ph) / 2 - ctx->style.window.padding.y, pw, ph);
                if (nk_popup_begin(ctx, NK_POPUP_STATIC, "Please confirm", NK_WINDOW_BORDER | NK_WINDOW_TITLE | NK_WINDOW_NO_SCROLLBAR, r)) {
                    char msg1[256], msg2[256];
                    static const float rr[] = { 0.5f, 0.5f };
                    const char* yes = "OK";
                    msg2[0] = '\0';
                    if (confirm == CONFIRM_RESET) {
                        snprintf(msg1, sizeof(msg1), "Reset %s and start fresh?", GAMES[g_game].title);
                        snprintf(msg2, sizeof(msg2), g_current_valid ? "Your current saves are moved into a backup first."
                                                                     : "There are no saves to keep.");
                        yes = "Reset";
                    } else if (confirm == CONFIRM_RESTORE) {
                        snprintf(msg1, sizeof(msg1), "Restore backup \"%s\"?", confirm_target);
                        snprintf(msg2, sizeof(msg2), g_current_valid ? "Your current saves are moved into a backup first."
                                                                     : "It replaces the (empty) current saves.");
                        yes = "Restore";
                    } else {
                        snprintf(msg1, sizeof(msg1), "Delete backup \"%s\"?", confirm_target);
                        snprintf(msg2, sizeof(msg2), "This cannot be undone.");
                        yes = "Delete";
                    }
                    nk_layout_row_dynamic(ctx, 26, 1);
                    nk_label(ctx, msg1, NK_TEXT_LEFT);
                    nk_layout_row_dynamic(ctx, 22, 1);
                    small_label(ctx, msg2, COL_GREY);
                    nk_layout_row_dynamic(ctx, 16, 1);
                    nk_spacing(ctx, 1);
                    nk_layout_row(ctx, NK_DYNAMIC, 32, 2, rr);
                    if (nk_button_label(ctx, yes)) {
                        if (confirm == CONFIRM_RESET) {
                            do_reset(g_game);
                        } else if (confirm == CONFIRM_RESTORE) {
                            do_restore(g_game, confirm_target);
                        } else {
                            do_delete_backup(g_game, confirm_target);
                        }
                        confirm = CONFIRM_NONE;
                        refresh();
                        nk_popup_close(ctx);
                    }
                    if (nk_button_label(ctx, "Cancel")) {
                        confirm = CONFIRM_NONE;
                        nk_popup_close(ctx);
                    }
                    nk_popup_end(ctx);
                } else {
                    confirm = CONFIRM_NONE;
                }
            }

            /* GOG Import dialog */
            if (gog.open && confirm == CONFIRM_NONE) {
                float pw = (float)(ww - 60 < 640 ? ww - 60 : 640);
                float ph = (float)(wh - 40 < 495 ? wh - 40 : 495);
                struct nk_rect r = nk_rect((ww - pw) / 2 - ctx->style.window.padding.x,
                    (wh - ph) / 2 - ctx->style.window.padding.y, pw, ph);
                if (nk_popup_begin(ctx, NK_POPUP_STATIC, "Import Carmageddon or Splat Pack",
                        NK_WINDOW_BORDER | NK_WINDOW_TITLE | NK_WINDOW_NO_SCROLLBAR, r)) {
                    static const float r_browse[] = { 0.5f, 0.5f };
                    static const float r_btns[] = { 0.65f, 0.35f };
                    nk_size prog_val = (nk_size)(imp_progress * 1000.0f);

                    nk_layout_row_dynamic(ctx, 18, 1);
                    small_label(ctx, "Choose an original CD-ROM, installed game folder or GOG Max Pack installer (.exe).", COL_TEXT);
                    nk_layout_row_dynamic(ctx, 18, 1);
                    small_label(ctx, "For CD music, select the .cue with its .bin files. You can also drag & drop.", COL_GREY);

                    nk_layout_row_dynamic(ctx, 6, 1);
                    nk_spacing(ctx, 1);
                    nk_layout_row_dynamic(ctx, 30, 1);
                    nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD, gog.source_path, sizeof(gog.source_path),
                        nk_filter_default);

                    nk_layout_row(ctx, NK_DYNAMIC, 28, 2, r_browse);
                    if (nk_button_label(ctx, "Browse folder or CD...") && !imp_running) {
                        int picked = pick_gog_source(0, gog.source_path, sizeof(gog.source_path));
                        gog.no_picker_hint = (picked == -1);
                        if (picked == 1) {
                            gog.result_msg[0] = '\0';
                        }
                    }
                    if (nk_button_label(ctx, "Browse image or installer...") && !imp_running) {
                        int picked = pick_gog_source(1, gog.source_path, sizeof(gog.source_path));
                        gog.no_picker_hint = (picked == -1);
                        if (picked == 1) {
                            gog.result_msg[0] = '\0';
                        }
                    }
                    if (gog.no_picker_hint) {
                        nk_layout_row_dynamic(ctx, 16, 1);
                        small_label(ctx, "No file dialog found (install zenity/kdialog), paste the path above or drag & drop here.", COL_GREY);
                    }

                    nk_layout_row_dynamic(ctx, 6, 1);
                    nk_spacing(ctx, 1);
                    nk_layout_row_dynamic(ctx, 24, 1);
                    nk_checkbox_label(ctx, "Apply WASD keyboard controls (keeps *.numpad-orig backup)", &gog.apply_wasd);
                    nk_layout_row_dynamic(ctx, 24, 1);
                    nk_checkbox_label(ctx, "Fill missing Splat Pack tracks 5-8 from Carmageddon",
                        &gog.fill_splat_music);

                    nk_layout_row_dynamic(ctx, 8, 1);
                    nk_spacing(ctx, 1);
                    if (imp_running) {
                        nk_layout_row_dynamic(ctx, 18, 1);
                        small_label(ctx, imp_stage[0] ? imp_stage : "Importing...", COL_TEXT);
                        nk_layout_row_dynamic(ctx, 20, 1);
                        nk_progress(ctx, &prog_val, 1000, NK_FIXED);
                    } else if (imp_result[0]) {
                        char* hint = imp_ok ? strchr(imp_result, '\n') : NULL;
                        if (hint) *hint++ = 0;
                        nk_layout_row_dynamic(ctx, hint ? 72 : 96, 1);
                        nk_style_push_font(ctx, &g_font_small->handle);
                        nk_label_colored_wrap(ctx, imp_result, imp_ok ? COL_GREEN : COL_RED);
                        nk_style_pop_font(ctx);
                        if (hint) {
                            nk_layout_row_dynamic(ctx, 18, 1);
                            small_label(ctx, hint, COL_TEXT);
                        }
                    } else {
                        nk_layout_row_dynamic(ctx, 36, 1);
                        small_label(ctx, "Keeps existing saves. Selects human pedestrians when available.",
                            COL_GREY);
                    }

                    nk_layout_row_dynamic(ctx, 8, 1);
                    nk_spacing(ctx, 1);
                    nk_layout_row(ctx, NK_DYNAMIC, 34, 2, r_btns);
                    if (imp_running) {
                        nk_label_colored(ctx, "Importing, please wait...", NK_TEXT_LEFT, COL_GREY);
                        nk_spacing(ctx, 1);
                    } else {
                        if (play_button(ctx, "IMPORT GAME DATA")) {
                            if (gog.source_path[0] == '\0') {
                                SDL_LockMutex(gog.lock);
                                gog.ok = 0;
                                snprintf(gog.result_msg, sizeof(gog.result_msg),
                                    "Choose a CD or GOG source first.");
                                SDL_UnlockMutex(gog.lock);
                            } else {
                                SDL_LockMutex(gog.lock);
                                gog.running = 1;
                                gog.done = 0;
                                gog.ok = 0;
                                gog.progress = 0.0f;
                                snprintf(gog.stage, sizeof(gog.stage), "Starting import...");
                                gog.result_msg[0] = '\0';
                                SDL_UnlockMutex(gog.lock);
                                gog.thread = SDL_CreateThread(gog_ui_worker, "gog_import", &gog);
                            }
                        }
                        if (nk_button_label(ctx, "Close")) {
                            gog.open = 0;
                            nk_popup_close(ctx);
                        }
                    }
                    nk_popup_end(ctx);
                } else if (!imp_running) {
                    gog.open = 0;
                }
            }
        }
        nk_end(ctx);

        SDL_SetRenderDrawColor(renderer, 26, 26, 30, 255);
        SDL_RenderClear(renderer);
        nk_sdl_render(NK_ANTI_ALIASING_ON);
        SDL_RenderPresent(renderer);
    }

    if (gog.thread) {
        SDL_WaitThread(gog.thread, NULL);
    }
    if (gog.lock) {
        SDL_DestroyMutex(gog.lock);
    }
    nk_sdl_shutdown();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(win);
    SDL_Quit();
    ini_free();
    return 0;
}
