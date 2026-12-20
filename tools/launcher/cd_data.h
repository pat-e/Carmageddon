/* CD-specific data handling shared by the launcher's GUI and CLI.
 * Included by gog_import.h after the file helpers. */
#ifndef CD_DATA_H
#define CD_DATA_H

/* Equivalent to carma_txt.py. The key changes after a decoded comment
 * delimiter, so encoding must look at the input, decoding at the output. */
static void cd_transform(char* line, int method, int encode) {
    static const unsigned char keys[2][16] = {
        { 0x6c,0x1b,0x99,0x5f,0xb9,0xcd,0x5f,0x13,0xcb,0x04,0x20,0x0e,0x5e,0x1c,0xa1,0x0e },
        { 0x67,0xa8,0xd6,0x26,0xb6,0xdd,0x45,0x1b,0x32,0x7e,0x22,0x13,0x15,0xc2,0x94,0x37 }
    };
    unsigned tab = method == 1 ? 0x9f : 0x80;
    size_t i, n = strlen(line);
    int comment = 0, slash = 0;
    for (i = 0; i < n; ++i) {
        unsigned ch = (unsigned char)line[i];
        unsigned value = ch == '\t' ? tab : ch;
        if (method == 1 || (value >= 32 && value < 160))
            value = (((value - 32) ^ keys[comment][(n + 7 * i) % 16]) & 127) + 32;
        line[i] = value == tab ? '\t' : (char)value;
        if (!encode) ch = (unsigned char)line[i];
        if (slash && ch == '/') comment = 1;
        slash = ch == '/';
    }
}

static int cd_method(const char* data) {
    char path[MAX_PATH_LEN], line[256];
    FILE* f;
    int method = 2;
    snprintf(path, sizeof(path), "%s/GENERAL.TXT", data);
    f = fopen(path, "rb");
    if (f) {
        if (fgets(line, sizeof(line), f) && line[0] == '@') {
            line[strcspn(line, "\r\n")] = 0;
            cd_transform(line + 1, 1, 0);
            if (!strncmp(line + 1, "0.01\t\t", 6)) method = 1;
        }
        fclose(f);
    }
    return method;
}

/* "version 1" looks the same either way. Check the tab separators in
 * texture rules before comments, leaving ambiguous/plain files untouched. */
static int cd_fix_voodoo(const char* data, int method) {
    char path[MAX_PATH_LEN], line[1024], decoded[1024];
    int tabs[3] = {0}, m, ok = 1;
    FILE* f;
    snprintf(path, sizeof(path), "%s/RACES/VOODOO.TXT", data);
    f = fopen(path, "rb");
    if (!f) return 0;
    while (fgets(line, sizeof(line), f)) {
        if (strlen(line) == sizeof(line) - 1) {
            fclose(f);
            return 0;
        }
        if (line[0] != '@') continue;
        line[strcspn(line, "\r\n")] = 0;
        for (m = 1; m <= 2; ++m) {
            char* p;
            strcpy(decoded, line + 1);
            cd_transform(decoded, m, 0);
            for (p = decoded; *p && !(p[0] == '/' && p[1] == '/'); ++p)
                tabs[m] += *p == '\t';
        }
    }
    if (tabs[3 - method] <= tabs[method]) {
        fclose(f);
        return 0;
    }
    fclose(f);
    /* Both representations have the same length. Leave unencoded lines
     * and original line endings intact. Only the imported copy is edited. */
    f = fopen(path, "r+b");
    if (!f) return -1;
    while (fgets(line, sizeof(line), f)) {
        size_t n, len = strlen(line);
        if (line[0] != '@') continue;
        n = strcspn(line, "\r\n");
        line[n] = 0;
        cd_transform(line + 1, 3 - method, 0);
        cd_transform(line + 1, method, 1);
        if (fseek(f, -(long)len, SEEK_CUR) || fwrite(line, 1, n, f) != n || fseek(f, (long)(len - n), SEEK_CUR)) {
            ok = 0;
            break;
        }
    }
    if (ferror(f)) ok = 0;
    if (fclose(f)) ok = 0;
    return ok ? 1 : -1;
}

enum CdPedType { CD_UNKNOWN, CD_NORMAL, CD_CENSORED };

static enum CdPedType cd_ped_type(const char* path, int method) {
    FILE* f = fopen(path, "rb");
    char line[1024];
    enum CdPedType result = CD_UNKNOWN;
    if (!f) return result;
    /* Normal PEDESTRN also contains RO1 later in the file. */
    while (result == CD_UNKNOWN && fgets(line, sizeof(line), f)) {
        char* p = line + (line[0] == '@');
        char* q;
        line[strcspn(line, "\r\n")] = 0;
        if (p != line) cd_transform(p, method, 0);
        p += strspn(p, " \t");
        for (q = p; *q; ++q) *q = (char)toupper((unsigned char)*q);
        if (strstr(p, "ZOMB") || strstr(p, "ROBOT")
            || (!strncmp(p, "RO", 2) && p[2] >= '1' && p[2] <= '8' && !strncmp(p + 3, ".PIX", 4)))
            result = CD_CENSORED;
        else if (!strncmp(p, "NIK.PIX", 7)) result = CD_NORMAL;
    }
    fclose(f);
    return result;
}

static int cd_select_peds(const char* data, int method, unsigned char* buf, size_t size, GogImportResult* res) {
    char active[MAX_PATH_LEN], alternate[MAX_PATH_LEN], nik[MAX_PATH_LEN], sound[MAX_PATH_LEN];
    enum CdPedType type;
    snprintf(active, sizeof(active), "%s/PEDESTRN.TXT", data);
    snprintf(alternate, sizeof(alternate), "%s/BORING.TXT", data);
    snprintf(nik, sizeof(nik), "%s/PIXELMAP/NIK.PIX", data);
    snprintf(sound, sizeof(sound), "%s/SOUND/SOUND.TXT", data);
    type = cd_ped_type(active, method);
    if ((type == CD_CENSORED || !gog_is_file(active)) && gog_is_file(nik)
        && cd_ped_type(alternate, method) == CD_NORMAL) {
        if (gog_copy_file(alternate, active, buf, size)) return -1;
        type = CD_NORMAL;
        res->restored = 1;
    }
    if (type == CD_CENSORED) res->censored = 1;
    /* Use the standard sound bank, including on German media. A missing
     * scream sample is a warning, not proof of censorship. */
    char sample[MAX_PATH_LEN];
    snprintf(sample, sizeof(sample), "%s/SOUND/SCREAM1.WAV", data);
    if (!gog_is_file(sample)) res->unconfirmed = 1;
    if (type != CD_NORMAL || !gog_is_file(nik) || !gog_is_file(sound)) res->unconfirmed = 1;
    return 0;
}

/* Missing options already default to zero in dethrace. Change only enabled
 * overrides, preserving comments, other sections and original line endings. */
static int cd_normal_mode(const char* root) {
    char path[MAX_PATH_LEN], line[1024];
    int general = 0, ok = 1;
    FILE* f;
    snprintf(path, sizeof(path), "%s/dethrace.ini", root);
    f = fopen(path, "r+b");
    if (!f && errno == ENOENT) {
        f = fopen(path, "wb");
        if (!f) return -1;
        if (fputs("[General]\nBoringMode = 0\nGoreCheck = 0\n\n[Games]\nc1 = data/carmageddon\nsp = data/splatpack\n", f) < 0)
            ok = 0;
        return fclose(f) || !ok ? -1 : 0;
    }
    if (!f) return -1;
    while (ok && fgets(line, sizeof(line), f)) {
        char* p = line + strspn(line, " \t");
        if (*p == '[') general = !strncmp(p, "[General]", 9);
        if (general && (!strncmp(p, "GoreCheck", 9) || !strncmp(p, "BoringMode", 10))) {
            p += *p == 'G' ? 9 : 10;
            p += strspn(p, " \t");
            if (*p != '=' && *p != ':') continue;
            ++p;
            p += strspn(p, " \t");
            if (*p == '1') {
                long remaining = (long)strlen(p);
                if (fseek(f, -remaining, SEEK_CUR) || fputc('0', f) == EOF || fseek(f, remaining - 1, SEEK_CUR))
                    ok = 0;
            }
        }
    }
    if (ferror(f)) ok = 0;
    return fclose(f) || !ok ? -1 : 0;
}
#endif
