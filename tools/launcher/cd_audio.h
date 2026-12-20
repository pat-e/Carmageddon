/* Mixed-mode CD audio support, included by gog_import.h. */
#ifndef CD_AUDIO_H
#define CD_AUDIO_H

#include <vorbis/vorbisenc.h>

#ifndef _WIN32
#include <spawn.h>
#include <sys/socket.h>
extern char** environ;
#endif

#define CD_SECTOR 2352

typedef struct {
    char path[MAX_PATH_LEN];
    int64_t offset, length;
} CdTrack;

typedef struct {
    char image[MAX_PATH_LEN];
    CdTrack tracks[9];
} CdDisc;

/* INDEX 00 ends the previous track before the recorded gap. PREGAP has
 * no bytes in the file. Sector offsets restart for each FILE. */
static void cd_finish_track(CdTrack* t, int64_t end) {
    if (t && end <= gog_file_size(t->path) && end - t->offset >= 10 * 75 * CD_SECTOR)
        t->length = end - t->offset;
}

static int cd_parse_cue(const char* cue, CdDisc* disc) {
    char dir[MAX_PATH_LEN], line[MAX_PATH_LEN + 64], file[MAX_PATH_LEN] = "";
    CdTrack* pending = NULL;
    int slot = 0;
    FILE* f = fopen(cue, "rb");
    memset(disc, 0, sizeof(*disc));
    if (!f) return 0;
    gog_parent(cue, dir);
    while (fgets(line, sizeof(line), f)) {
        char keyword[16], mode[16];
        int n, pos, m, s, frame;
        char* start = !strncmp(line, "\xef\xbb\xbf", 3) ? line + 3 : line;
        if (sscanf(start, " %15s %n", keyword, &pos) != 1) continue;
        char* arg = start + pos;
        if (!gog_strcasecmp(keyword, "FILE")) {
            if (pending) cd_finish_track(pending, gog_file_size(file) / CD_SECTOR * CD_SECTOR);
            pending = NULL;
            slot = 0;
            file[0] = 0;
            char* end = arg + strlen(arg);
            while (end > arg && isspace((unsigned char)end[-1])) *--end = 0;
            if (end - arg <= 7 || gog_strcasecmp(end - 6, "BINARY") || !isspace((unsigned char)end[-7])) continue;
            end -= 6;
            while (end > arg && isspace((unsigned char)end[-1])) --end;
            if (end - arg >= 2 && *arg == '"' && end[-1] == '"') { ++arg; --end; }
            *end = 0;
            if (strpbrk(arg, "/\\:") || !gog_find_ci(dir, arg, file, sizeof(file)) || !gog_is_file(file)) {
                if (!disc->image[0]) break;
                file[0] = 0;
            } else if (!disc->image[0]) {
                snprintf(disc->image, sizeof(disc->image), "%s", file);
            }
        } else if (!gog_strcasecmp(keyword, "TRACK")) {
            slot = sscanf(arg, "%2d %15s", &n, mode) == 2 && !gog_strcasecmp(mode, "AUDIO")
                && n >= 2 && n <= 8 ? n : 0;
        } else if (!gog_strcasecmp(keyword, "INDEX") && file[0]
            && sscanf(arg, "%2d %3d:%2d:%2d", &n, &m, &s, &frame) == 4 && (n == 0 || n == 1)
            && m >= 0 && s >= 0 && s < 60 && frame >= 0 && frame < 75) {
            int64_t offset = ((m * 60LL + s) * 75 + frame) * CD_SECTOR;
            cd_finish_track(pending, offset);
            pending = NULL;
            if (slot && n == 1) {
                pending = &disc->tracks[slot];
                snprintf(pending->path, sizeof(pending->path), "%s", file);
                pending->offset = offset;
                pending->length = 0;
            }
        }
    }
    if (pending) cd_finish_track(pending, gog_file_size(file) / CD_SECTOR * CD_SECTOR);
    fclose(f);
    return disc->image[0] != 0;
}

static void cd_sibling_cue(const char* bin, CdDisc* disc) {
    char dir[MAX_PATH_LEN], cue[MAX_PATH_LEN], preferred[MAX_PATH_LEN];
    const char* name = gog_parent(bin, dir);
    snprintf(preferred, sizeof(preferred), "%.*s.cue", (int)strlen(name) - 4, name);
    if (gog_find_ci(dir, preferred, cue, sizeof(cue)) && gog_is_file(cue)
        && cd_parse_cue(cue, disc) && gog_same_path(bin, disc->image)) return;
    /* The CUE and Track 01 BIN may have different names in split sets. */
    DIR* d = opendir(dir);
    struct dirent* e;
    if (d) {
        while ((e = readdir(d))) {
            size_t len = strlen(e->d_name);
            if (len <= 4 || gog_strcasecmp(e->d_name + len - 4, ".cue")) continue;
            if (snprintf(cue, sizeof(cue), "%s/%s", dir, e->d_name) >= (int)sizeof(cue)) continue;
            if (gog_is_file(cue) && cd_parse_cue(cue, disc) && gog_same_path(bin, disc->image)) {
                closedir(d);
                return;
            }
        }
        closedir(d);
    }
    memset(disc, 0, sizeof(*disc));
}

/* Stream raw stereo s16le to the encoder without a shell. Backpressure
 * keeps the progress bar in step with encoding. */
#ifdef _WIN32
typedef struct { HANDLE input, process; } CdEncoder;

static int cd_start(CdEncoder* enc, int ffmpeg, char* ogg) {
    char exe[MAX_PATH_LEN], cmd[3 * MAX_PATH_LEN];
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    STARTUPINFOA si = {0};
    PROCESS_INFORMATION pi;
    const char* name = ffmpeg ? "ffmpeg.exe" : "oggenc.exe";
    char* path = getenv("PATH");
    DWORD len = path && *path ? SearchPathA(path, name, NULL, sizeof(exe), exe, NULL) : 0;
    if (!len || len >= sizeof(exe)) return 0;
    snprintf(cmd, sizeof(cmd), "\"%s\" %s \"%s\"%s", exe,
        ffmpeg ? "-loglevel error -y -f s16le -ar 44100 -ac 2 -i - -c:a libvorbis -q:a 6" : "-Q -r -q 6 -o",
        ogg, ffmpeg ? "" : " -");
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    if (!CreatePipe(&si.hStdInput, &enc->input, &sa, 0)) return 0;
    si.hStdOutput = si.hStdError = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    int ok = SetHandleInformation(enc->input, HANDLE_FLAG_INHERIT, 0)
        && CreateProcessA(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(si.hStdInput);
    CloseHandle(si.hStdOutput);
    if (!ok) { CloseHandle(enc->input); return 0; }
    CloseHandle(pi.hThread);
    enc->process = pi.hProcess;
    return 1;
}

static int cd_send(CdEncoder* enc, unsigned char* buf, size_t n) {
    DWORD sent;
    return WriteFile(enc->input, buf, (DWORD)n, &sent, NULL) && sent == n;
}

static int cd_close(CdEncoder* enc) {
    DWORD status = 1;
    CloseHandle(enc->input);
    WaitForSingleObject(enc->process, INFINITE);
    GetExitCodeProcess(enc->process, &status);
    CloseHandle(enc->process);
    return status == 0;
}
#else
typedef struct { int input; pid_t pid; } CdEncoder;

static int cd_start(CdEncoder* enc, int ffmpeg, char* ogg) {
    char* ff[] = {"ffmpeg", "-loglevel", "error", "-y", "-f", "s16le", "-ar", "44100", "-ac", "2",
        "-i", "-", "-c:a", "libvorbis", "-q:a", "6", ogg, NULL};
    char* oe[] = {"oggenc", "-Q", "-r", "-q", "6", "-o", ogg, "-", NULL};
    char** args = ffmpeg ? ff : oe;
    int fd[2];
    posix_spawn_file_actions_t actions;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fd)) return 0;
    signal(SIGCHLD, SIG_DFL); /* game launches may have set SIG_IGN */
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fd[0], STDIN_FILENO);
    if (fd[0] != STDIN_FILENO) posix_spawn_file_actions_addclose(&actions, fd[0]);
    posix_spawn_file_actions_addclose(&actions, fd[1]);
    int rc = posix_spawnp(&enc->pid, args[0], &actions, NULL, args, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(fd[0]);
    if (rc) { close(fd[1]); return 0; }
    enc->input = fd[1];
    return 1;
}

static int cd_send(CdEncoder* enc, unsigned char* buf, size_t n) {
    while (n) {
        ssize_t sent = send(enc->input, buf, n, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return 0;
        buf += sent;
        n -= sent;
    }
    return 1;
}

static int cd_close(CdEncoder* enc) {
    int status;
    close(enc->input);
    while (waitpid(enc->pid, &status, 0) < 0) if (errno != EINTR) return 0;
    return WIFEXITED(status) && !WEXITSTATUS(status);
}
#endif

/* A successful exit alone doesn't guarantee a usable track. Check Ogg page
 * checksums and sequence, the Vorbis identification header and the final
 * sample count. Keep the looser GOG stub heuristic for pre-existing files. */
static int cd_valid_ogg(const char* path, int64_t frames) {
    FILE* f = fopen(path, "rb");
    ogg_sync_state sync;
    ogg_page page;
    int serial = 0, valid = 0;
    long seq = 0;
    if (!f) return 0;
    ogg_sync_init(&sync);
    for (;;) {
        int rc = ogg_sync_pageout(&sync, &page);
        if (rc < 0) break;
        if (!rc) {
            char* buf = ogg_sync_buffer(&sync, 8192);
            if (!buf) break;
            size_t n = fread(buf, 1, 8192, f);
            if (!n || ogg_sync_wrote(&sync, (long)n)) break;
            continue;
        }
        if (!seq) {
            if (!ogg_page_bos(&page) || page.body_len < 30 || memcmp(page.body, "\x01vorbis", 7)
                || page.body[11] != 2 || gog_le32(page.body + 12) != 44100) break;
            serial = ogg_page_serialno(&page);
        }
        if (ogg_page_serialno(&page) != serial || ogg_page_pageno(&page) != seq++) break;
        if (ogg_page_eos(&page)) {
            valid = seq >= 3 && ogg_page_granulepos(&page) == frames;
            break;
        }
    }
    ogg_sync_clear(&sync);
    fclose(f);
    return valid;
}

typedef struct {
    vorbis_info info;
    vorbis_dsp_state dsp;
    vorbis_block block;
    ogg_stream_state stream;
    int eos;
} CdVorbis;

static int cd_vorbis_pages(CdVorbis* v, FILE* out, int flush) {
    ogg_page page;
    while (flush ? ogg_stream_flush(&v->stream, &page) : ogg_stream_pageout(&v->stream, &page)) {
        if (fwrite(page.header, 1, page.header_len, out) != (size_t)page.header_len
            || fwrite(page.body, 1, page.body_len, out) != (size_t)page.body_len) return 0;
        if (ogg_page_eos(&page)) v->eos = 1;
    }
    return 1;
}

static int cd_vorbis_start(CdVorbis* v, FILE* out, int track) {
    vorbis_comment comment;
    ogg_packet id, tags, setup;
    vorbis_info_init(&v->info);
    if (vorbis_encode_init_vbr(&v->info, 2, 44100, 0.5f)
        || vorbis_analysis_init(&v->dsp, &v->info)
        || vorbis_block_init(&v->dsp, &v->block)
        || ogg_stream_init(&v->stream, track)) return 0;
    vorbis_comment_init(&comment);
    vorbis_comment_add_tag(&comment, "ENCODER", "Carmageddon-Launcher");
    int rc = vorbis_analysis_headerout(&v->dsp, &comment, &id, &tags, &setup);
    vorbis_comment_clear(&comment);
    return !rc && !ogg_stream_packetin(&v->stream, &id)
        && !ogg_stream_packetin(&v->stream, &tags)
        && !ogg_stream_packetin(&v->stream, &setup) && cd_vorbis_pages(v, out, 1);
}

/* Zero frames signals end of input. Unmanaged VBR provides one packet
 * directly from each analysis block, including the final EOS packet. */
static int cd_vorbis_write(CdVorbis* v, FILE* out, const unsigned char* buf, int frames) {
    if (frames) {
        float** pcm = vorbis_analysis_buffer(&v->dsp, frames);
        if (!pcm) return 0;
        for (int i = 0; i < frames; ++i) {
            for (int ch = 0; ch < 2; ++ch, buf += 2) {
                int16_t sample = (int16_t)(buf[0] | (buf[1] << 8));
                pcm[ch][i] = sample / 32768.0f;
            }
        }
    }
    if (vorbis_analysis_wrote(&v->dsp, frames)) return 0;
    int rc;
    while ((rc = vorbis_analysis_blockout(&v->dsp, &v->block)) == 1) {
        ogg_packet packet;
        if (vorbis_analysis(&v->block, &packet) || ogg_stream_packetin(&v->stream, &packet)
            || !cd_vorbis_pages(v, out, packet.e_o_s != 0)) return 0;
    }
    return !rc && (frames || v->eos);
}

static void cd_vorbis_clear(CdVorbis* v) {
    ogg_stream_clear(&v->stream);
    vorbis_block_clear(&v->block);
    vorbis_dsp_clear(&v->dsp);
    vorbis_info_clear(&v->info);
}

static int cd_wav_header(FILE* f, uint32_t length) {
    /* PCM, 2 channels, 44100 Hz, 176400 bytes/sec, 4 bytes/frame, 16 bits/sample. */
    unsigned char header[44] = "RIFF....WAVEfmt \x10\0\0\0\x01\0\x02\0"
        "\x44\xac\0\0\x10\xb1\x02\0\x04\0\x10\0" "data....";
    for (int i = 0; i < 4; ++i) {
        header[4 + i] = (unsigned char)((length + 36) >> (8 * i));
        header[40 + i] = (unsigned char)(length >> (8 * i));
    }
    return fwrite(header, 1, sizeof(header), f) == sizeof(header);
}

static int cd_extract_audio(const GogImportOptions* opt, CdDisc* disc, const char* game,
    unsigned char* buf, size_t buf_size, float* progress) {
    enum { CD_FFMPEG, CD_OGGENC, CD_VORBIS, CD_WAV };
    /* Allow regression tests to exercise the final WAV fallback. */
    const char* disable_builtin = getenv("CARMAGEDDON_DISABLE_BUILTIN_VORBIS");
    int64_t total = 0, done = 0;
    float start = *progress;
    char music[MAX_PATH_LEN], dst[MAX_PATH_LEN];
    for (int i = 2; i <= 8; ++i) total += disc->tracks[i].length;
    if (!total) return 0;
    if (snprintf(music, sizeof(music), "%s/MUSIC", game) >= (int)sizeof(music)) return -1;
    if (gog_mkdirs(music)) return -1;
    for (int i = 2; i <= 8; ++i) {
        CdTrack* t = &disc->tracks[i];
        if (!t->length) continue;
        FILE* in = fopen(t->path, "rb");
        if (!in) return -1;
        int ok = 0;
        for (int encoder = CD_FFMPEG; encoder <= CD_WAV && !ok; ++encoder) {
            CdEncoder enc;
            CdVorbis vorbis = {0};
            FILE* out = NULL;
            int external = encoder == CD_FFMPEG || encoder == CD_OGGENC;
            int wav = encoder == CD_WAV;
            if (encoder == CD_VORBIS && disable_builtin && !strcmp(disable_builtin, "1")) continue;
            if (snprintf(dst, sizeof(dst), "%s/Track%02d.%s", music, i, wav ? "wav" : "ogg")
                >= (int)sizeof(dst)) break;
            if (GOG_FSEEK64(in, t->offset)) break;
            if (external) {
                if (!cd_start(&enc, encoder == CD_FFMPEG, dst)) continue;
                ok = 1;
            } else {
                out = fopen(dst, "wb");
                if (!out) continue;
                ok = wav ? cd_wav_header(out, (uint32_t)t->length) : cd_vorbis_start(&vorbis, out, i);
            }
            int last = -1;
            for (int64_t pos = 0; ok && pos < t->length;) {
                size_t n = t->length - pos < (int64_t)buf_size ? (size_t)(t->length - pos) : buf_size;
                if (encoder == CD_VORBIS && n > 4096 * 4) n = 4096 * 4;
                if (fread(buf, 1, n, in) != n) { ok = 0; break; }
                if (wav) ok = fwrite(buf, 1, n, out) == n;
                else if (encoder == CD_VORBIS) ok = cd_vorbis_write(&vorbis, out, buf, (int)(n / 4));
                else ok = cd_send(&enc, buf, n);
                pos += n;
                int percent = (int)(pos * 100 / t->length);
                if (percent != last) {
                    float p = start + (0.85f - start) * (float)(done + pos) / total;
                    if (p > *progress) *progress = p;
                    gog_report(opt, *progress, "%s CD track %02d (%d%%)...", wav ? "Extracting" : "Encoding", i, percent);
                    last = percent;
                }
            }
            if (encoder == CD_VORBIS) {
                if (ok) ok = cd_vorbis_write(&vorbis, out, NULL, 0);
                cd_vorbis_clear(&vorbis);
            }
            if (external) {
                if (!cd_close(&enc)) ok = 0;
                if (ok) ok = cd_valid_ogg(dst, t->length / 4);
            } else if (fclose(out)) ok = 0;
            if (!ok) remove(dst);
        }
        fclose(in);
        if (!ok) return -1;
        done += t->length;
    }
    return 0;
}
#endif
