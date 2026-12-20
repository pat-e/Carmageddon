/*
 * inno_extract.h - minimal, self-contained Inno Setup 5.x extractor (C99).
 *
 * Built into the Carmageddon launcher so that the GOG offline installer
 * (setup_carmageddon_max_pack_*.exe) can be unpacked without any external
 * tool, library or DLL. Only the C standard library is used.
 *
 * Supported: Inno Setup data versions 5.2.5 - 5.6.x (ANSI and Unicode), as used by
 * GOG.com offline installers; single-file installers and external setup-N.bin
 * slices; Stored / LZMA1 / LZMA2 chunk compression; GOG Galaxy style split +
 * zlib-deflated files (original names recovered like innoextract does); the
 * 5.2.0+ x86 call/jump instruction filter; SHA-1 (5.3.9+) or MD5 per-file checksum verification;
 * CRC32 verification of the setup header blocks.
 * Not supported (clean error instead): zlib / bzip2 compressed chunks,
 * encrypted (password protected) installers, Inno Setup 6.x data.
 *
 * The on-disk format was implemented from the documentation and source of
 * innoextract by Daniel Scharrer (https://constexpr.org/innoextract/,
 * https://github.com/dscharrer/innoextract, zlib license) and the public-domain
 * LZMA specification by Igor Pavlov. No code is copied from either; see
 * README.md ("Legal") for credits.
 *
 * API:
 *   int inno_extract(const InnoExtractOptions* opt, char* err, size_t err_size);
 * returns 0 on success, -1 on failure (with a message in err).
 */
#ifndef INNO_EXTRACT_H
#define INNO_EXTRACT_H

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#define INNO_MKDIR(p) _mkdir(p)
#define INNO_FSEEK(f, o) _fseeki64((f), (__int64)(o), SEEK_SET)
#define INNO_FSEEK_END(f) _fseeki64((f), 0, SEEK_END)
#define INNO_FTELL(f) ((int64_t)_ftelli64(f))
#else
#include <sys/types.h>
#define INNO_MKDIR(p) mkdir((p), 0755)
#define INNO_FSEEK(f, o) fseeko((f), (off_t)(o), SEEK_SET)
#define INNO_FSEEK_END(f) fseeko((f), 0, SEEK_END)
#define INNO_FTELL(f) ((int64_t)ftello(f))
#endif

#define INNO_PATH_MAX 1024

/* Return 1 to extract the file at `relpath` ('/'-separated, using innoextract's
 * layout: GOG Galaxy files under their real name, other files under "app/"). */
typedef int (*InnoWantFn)(void* user, const char* relpath);
/* Progress in compressed bytes processed so far out of the total to process. */
typedef void (*InnoProgressFn)(void* user, uint64_t done, uint64_t total);

typedef struct {
    const char* installer;     /* path to setup_*.exe */
    const char* out_dir;       /* files are written to out_dir/<relpath> */
    InnoWantFn want;           /* optional filter (NULL = everything) */
    void* want_user;
    InnoProgressFn progress;   /* optional */
    void* progress_user;
    int files_written;         /* out: number of files written */
} InnoExtractOptions;

/* ------------------------------------------------------------------------- */
/* Errors                                                                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    int failed;
    char msg[256];
} InnoErr;

static void inno_fail(InnoErr* e, const char* fmt, ...) {
    va_list ap;
    if (e->failed) {
        return;
    }
    e->failed = 1;
    va_start(ap, fmt);
    vsnprintf(e->msg, sizeof(e->msg), fmt, ap);
    va_end(ap);
}

static uint32_t inno_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t inno_le16(const uint8_t* p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

/* ------------------------------------------------------------------------- */
/* CRC32, SHA-1, MD5                                                          */
/* ------------------------------------------------------------------------- */

static uint32_t inno_crc_table[256];

static void inno_crc_init(void) {
    uint32_t i, j, c;
    if (inno_crc_table[1]) {
        return;
    }
    for (i = 0; i < 256; i++) {
        c = i;
        for (j = 0; j < 8; j++) {
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        inno_crc_table[i] = c;
    }
}

static uint32_t inno_crc32(uint32_t crc, const uint8_t* p, size_t n) {
    crc = ~crc;
    while (n--) {
        crc = inno_crc_table[(crc ^ *p++) & 0xFFu] ^ (crc >> 8);
    }
    return ~crc;
}

typedef struct {
    uint32_t h[5];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
} InnoSha1;

#define INNO_ROL(x, s) (((x) << (s)) | ((x) >> (32 - (s))))

static void inno_sha1_block(InnoSha1* s, const uint8_t* p) {
    uint32_t w[80], a, b, c, d, e, t;
    int i;
    for (i = 0; i < 16; i++) {
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) | ((uint32_t)p[i * 4 + 2] << 8) | p[i * 4 + 3];
    }
    for (i = 16; i < 80; i++) {
        t = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16];
        w[i] = INNO_ROL(t, 1);
    }
    a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | (~b & d), k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d, k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d, k = 0xCA62C1D6u;
        }
        t = INNO_ROL(a, 5) + f + e + k + w[i];
        e = d, d = c, c = INNO_ROL(b, 30), b = a, a = t;
    }
    s->h[0] += a, s->h[1] += b, s->h[2] += c, s->h[3] += d, s->h[4] += e;
}

static void inno_sha1_init(InnoSha1* s) {
    s->h[0] = 0x67452301u, s->h[1] = 0xEFCDAB89u, s->h[2] = 0x98BADCFEu;
    s->h[3] = 0x10325476u, s->h[4] = 0xC3D2E1F0u;
    s->len = 0, s->n = 0;
}

static void inno_sha1_update(InnoSha1* s, const uint8_t* p, size_t n) {
    s->len += n;
    while (n) {
        size_t take = 64 - s->n;
        if (take > n) {
            take = n;
        }
        if (s->n == 0 && n >= 64) {
            inno_sha1_block(s, p);
            p += 64, n -= 64;
            continue;
        }
        memcpy(s->buf + s->n, p, take);
        s->n += take, p += take, n -= take;
        if (s->n == 64) {
            inno_sha1_block(s, s->buf);
            s->n = 0;
        }
    }
}

static void inno_sha1_final(InnoSha1* s, uint8_t out[20]) {
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80, zero = 0, lenb[8];
    int i;
    inno_sha1_update(s, &pad, 1);
    while (s->n != 56) {
        inno_sha1_update(s, &zero, 1);
    }
    for (i = 0; i < 8; i++) {
        lenb[i] = (uint8_t)(bits >> (56 - 8 * i));
    }
    inno_sha1_update(s, lenb, 8);
    for (i = 0; i < 20; i++) {
        out[i] = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));
    }
}

typedef struct {
    uint32_t h[4];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
} InnoMd5;

static void inno_md5_block(InnoMd5* s, const uint8_t* p) {
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391
    };
    static const uint8_t R[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
    };
    uint32_t w[16], a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3];
    int i;
    for (i = 0; i < 16; i++) {
        w[i] = inno_le32(p + i * 4);
    }
    for (i = 0; i < 64; i++) {
        uint32_t f, t;
        int g;
        if (i < 16) {
            f = (b & c) | (~b & d), g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c), g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ c ^ d, g = (3 * i + 5) & 15;
        } else {
            f = c ^ (b | ~d), g = (7 * i) & 15;
        }
        t = d, d = c, c = b;
        f = a + f + K[i] + w[g];
        b = b + INNO_ROL(f, R[i]);
        a = t;
    }
    s->h[0] += a, s->h[1] += b, s->h[2] += c, s->h[3] += d;
}

static void inno_md5_init(InnoMd5* s) {
    s->h[0] = 0x67452301u, s->h[1] = 0xefcdab89u, s->h[2] = 0x98badcfeu, s->h[3] = 0x10325476u;
    s->len = 0, s->n = 0;
}

static void inno_md5_update(InnoMd5* s, const uint8_t* p, size_t n) {
    s->len += n;
    while (n) {
        size_t take = 64 - s->n;
        if (take > n) {
            take = n;
        }
        memcpy(s->buf + s->n, p, take);
        s->n += take, p += take, n -= take;
        if (s->n == 64) {
            inno_md5_block(s, s->buf);
            s->n = 0;
        }
    }
}

static void inno_md5_final(InnoMd5* s, uint8_t out[16]) {
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80, zero = 0, lenb[8];
    int i;
    inno_md5_update(s, &pad, 1);
    while (s->n != 56) {
        inno_md5_update(s, &zero, 1);
    }
    for (i = 0; i < 8; i++) {
        lenb[i] = (uint8_t)(bits >> (8 * i));
    }
    inno_md5_update(s, lenb, 8);
    for (i = 0; i < 16; i++) {
        out[i] = (uint8_t)(s->h[i / 4] >> (8 * (i % 4)));
    }
}

/* ------------------------------------------------------------------------- */
/* Pull-stream interface                                                      */
/* ------------------------------------------------------------------------- */

typedef struct InnoIn InnoIn;
struct InnoIn {
    /* Read up to n bytes; returns 0 at end of stream or on error. */
    size_t (*read)(InnoIn* self, uint8_t* buf, size_t n);
};

/* Read exactly n bytes, failing with an error otherwise. */
static int inno_read_full(InnoIn* in, InnoErr* e, uint8_t* buf, size_t n) {
    while (n) {
        size_t got = in->read(in, buf, n);
        if (got == 0) {
            inno_fail(e, "Unexpected end of installer data (file truncated or corrupt)");
            return -1;
        }
        buf += got, n -= got;
    }
    return e->failed ? -1 : 0;
}

static int inno_skip(InnoIn* in, InnoErr* e, uint64_t n) {
    uint8_t tmp[16384];
    while (n) {
        size_t take = n > sizeof(tmp) ? sizeof(tmp) : (size_t)n;
        if (inno_read_full(in, e, tmp, take) != 0) {
            return -1;
        }
        n -= take;
    }
    return 0;
}

/* --- Header block reader: 4 KiB sub-blocks, each prefixed by a CRC32 ------ */

typedef struct {
    InnoIn base;
    InnoErr* e;
    FILE* f;
    uint32_t left; /* stored bytes left (including CRCs) */
    uint8_t buf[4096];
    size_t pos, len;
} InnoBlockIn;

static size_t inno_block_read(InnoIn* self, uint8_t* out, size_t n) {
    InnoBlockIn* b = (InnoBlockIn*)self;
    size_t got = 0;
    while (got < n && !b->e->failed) {
        if (b->pos == b->len) {
            uint8_t crc[4];
            size_t take;
            if (b->left == 0) {
                break;
            }
            if (b->left < 5 || fread(crc, 1, 4, b->f) != 4) {
                inno_fail(b->e, "Installer header block truncated");
                break;
            }
            take = b->left - 4 > 4096 ? 4096 : b->left - 4;
            if (fread(b->buf, 1, take, b->f) != take) {
                inno_fail(b->e, "Installer header block truncated");
                break;
            }
            if (inno_crc32(0, b->buf, take) != inno_le32(crc)) {
                inno_fail(b->e, "Installer header CRC32 mismatch (file corrupt)");
                break;
            }
            b->left -= (uint32_t)(4 + take);
            b->pos = 0, b->len = take;
        }
        {
            size_t take = b->len - b->pos;
            if (take > n - got) {
                take = n - got;
            }
            memcpy(out + got, b->buf + b->pos, take);
            b->pos += take, got += take;
        }
    }
    return got;
}

/* --- Raw data reader for chunks (single file or setup-N.bin slices) -------- */

typedef struct {
    InnoIn base;
    InnoErr* e;
    FILE* f;            /* currently open file */
    int own;            /* f is a slice file opened by us */
    uint64_t file_left; /* bytes left in the current file/slice */
    uint64_t limit;     /* bytes left in the current chunk */
    uint64_t consumed;  /* total bytes delivered (for progress) */
    /* slice handling (external setup-N.bin files) */
    int multi;
    uint32_t cur_slice;
    uint32_t slices_per_disk;
    char dir[INNO_PATH_MAX];
    char base1[256];
    char base2[256];
} InnoRawIn;

static int inno_raw_open_slice(InnoRawIn* r, uint32_t slice) {
    static const char ids[2][8] = { { 'i', 'd', 's', 'k', 'a', '1', '6', 0x1a }, { 'i', 'd', 's', 'k', 'a', '3', '2', 0x1a } };
    const char* bases[2];
    int bi;
    if (r->own && r->f) {
        fclose(r->f);
    }
    r->f = NULL, r->own = 0;
    bases[0] = r->base1, bases[1] = r->base2;
    for (bi = 0; bi < 2; bi++) {
        char path[INNO_PATH_MAX + 300], suffix[32];
        uint8_t hdr[12];
        FILE* f;
        if (!bases[bi][0]) {
            continue;
        }
        if (r->slices_per_disk <= 1) {
            snprintf(suffix, sizeof(suffix), "-%u.bin", (unsigned)(slice + 1));
        } else {
            snprintf(suffix, sizeof(suffix), "-%u%c.bin", (unsigned)(slice / r->slices_per_disk + 1),
                (char)('a' + slice % r->slices_per_disk));
        }
        snprintf(path, sizeof(path), "%s/%s%s", r->dir, bases[bi], suffix);
        f = fopen(path, "rb");
        if (!f) {
            continue;
        }
        if (fread(hdr, 1, 12, f) != 12 || (memcmp(hdr, ids[0], 8) != 0 && memcmp(hdr, ids[1], 8) != 0)) {
            fclose(f);
            inno_fail(r->e, "Bad installer data file %s", path);
            return -1;
        }
        r->f = f, r->own = 1, r->cur_slice = slice;
        r->file_left = inno_le32(hdr + 8); /* total slice size incl. header */
        return 0;
    }
    inno_fail(r->e, "Missing installer data file %s-%u.bin (keep all setup files together)", r->base1,
        (unsigned)(slice + 1));
    return -1;
}

/* Position at `offset` within `slice` (single-file: offset relative to data_offset). */
static int inno_raw_seek(InnoRawIn* r, uint32_t slice, uint64_t offset, uint64_t data_offset, uint64_t file_size) {
    if (!r->multi) {
        if (offset + data_offset > file_size) {
            inno_fail(r->e, "Installer data offset out of range (file truncated?)");
            return -1;
        }
        r->file_left = file_size - (offset + data_offset);
        if (INNO_FSEEK(r->f, offset + data_offset) != 0) {
            inno_fail(r->e, "Seek failed in installer");
            return -1;
        }
        return 0;
    }
    if (!r->f || r->cur_slice != slice) {
        if (inno_raw_open_slice(r, slice) != 0) {
            return -1;
        }
    } else {
        /* re-derive slice size from header */
        uint8_t hdr[12];
        if (INNO_FSEEK(r->f, 0) != 0 || fread(hdr, 1, 12, r->f) != 12) {
            inno_fail(r->e, "Read error in installer data file");
            return -1;
        }
        r->file_left = inno_le32(hdr + 8);
    }
    if (offset > r->file_left) {
        inno_fail(r->e, "Installer data offset out of range");
        return -1;
    }
    r->file_left -= offset;
    if (INNO_FSEEK(r->f, offset) != 0) {
        inno_fail(r->e, "Seek failed in installer data file");
        return -1;
    }
    return 0;
}

static size_t inno_raw_read(InnoIn* self, uint8_t* out, size_t n) {
    InnoRawIn* r = (InnoRawIn*)self;
    size_t got = 0;
    while (got < n && r->limit > 0 && !r->e->failed) {
        size_t take = n - got, rd;
        if (r->file_left == 0) {
            if (!r->multi || inno_raw_open_slice(r, r->cur_slice + 1) != 0) {
                inno_fail(r->e, "Unexpected end of installer data");
                break;
            }
            if (INNO_FSEEK(r->f, 12) != 0) {
                inno_fail(r->e, "Seek failed in installer data file");
                break;
            }
            r->file_left -= r->file_left >= 12 ? 12 : r->file_left;
            continue;
        }
        if (take > r->limit) {
            take = (size_t)r->limit;
        }
        if (take > r->file_left) {
            take = (size_t)r->file_left;
        }
        rd = fread(out + got, 1, take, r->f);
        if (rd == 0) {
            inno_fail(r->e, "Read error in installer (file truncated?)");
            break;
        }
        got += rd, r->limit -= rd, r->file_left -= rd, r->consumed += rd;
    }
    return got;
}

/* --- Byte-limited view --------------------------------------------------- */

typedef struct {
    InnoIn base;
    InnoIn* src;
    uint64_t left;
} InnoLimitIn;

static size_t inno_limit_read(InnoIn* self, uint8_t* out, size_t n) {
    InnoLimitIn* l = (InnoLimitIn*)self;
    size_t got;
    if (n > l->left) {
        n = (size_t)l->left;
    }
    if (n == 0) {
        return 0;
    }
    got = l->src->read(l->src, out, n);
    l->left -= got;
    return got;
}

/* --- x86 CALL/JMP address filter (Inno Setup 5.2.0+) ----------------------- */

typedef struct {
    InnoIn base;
    InnoIn* src;
    int flip_high_byte; /* 5.3.9+ */
    uint32_t offset;
    uint8_t buf[65536];
    size_t pos, len;
    uint8_t pend[4];
    size_t pend_pos, pend_len;
} InnoCallFilter;

static int inno_cf_get(InnoCallFilter* f) {
    if (f->pos == f->len) {
        f->len = f->src->read(f->src, f->buf, sizeof(f->buf));
        f->pos = 0;
        if (f->len == 0) {
            return -1;
        }
    }
    return f->buf[f->pos++];
}

static size_t inno_cf_read(InnoIn* self, uint8_t* out, size_t n) {
    InnoCallFilter* f = (InnoCallFilter*)self;
    size_t i = 0;
    while (i < n) {
        int c;
        if (f->pend_pos < f->pend_len) {
            out[i++] = f->pend[f->pend_pos++];
            continue;
        }
        c = inno_cf_get(f);
        if (c < 0) {
            break;
        }
        out[i++] = (uint8_t)c;
        f->offset++;
        if ((c == 0xE8 || c == 0xE9) && 0x10000u - ((f->offset - 1) % 0x10000u) >= 5) {
            size_t k = 0;
            while (k < 4) {
                int d = inno_cf_get(f);
                if (d < 0) {
                    break;
                }
                f->pend[k++] = (uint8_t)d;
            }
            f->offset += (uint32_t)k;
            if (k == 4 && (f->pend[3] == 0x00 || f->pend[3] == 0xFF)) {
                uint32_t addr = f->offset & 0xFFFFFFu;
                uint32_t rel = f->pend[0] | ((uint32_t)f->pend[1] << 8) | ((uint32_t)f->pend[2] << 16);
                rel -= addr;
                f->pend[0] = (uint8_t)rel;
                f->pend[1] = (uint8_t)(rel >> 8);
                f->pend[2] = (uint8_t)(rel >> 16);
                if (f->flip_high_byte && (rel & 0x800000u)) {
                    f->pend[3] = (uint8_t)~f->pend[3];
                }
            }
            f->pend_pos = 0, f->pend_len = k;
        }
    }
    return i;
}

/* ------------------------------------------------------------------------- */
/* LZMA1 / LZMA2 decoder (written from the public-domain LZMA specification)  */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint16_t choice, choice2;
    uint16_t low[16][8];
    uint16_t mid[16][8];
    uint16_t high[256];
} InnoLzLen;

typedef struct {
    InnoIn base;
    InnoErr* e;
    InnoIn* src;
    int lzma2;
    /* input */
    uint8_t in[65536];
    size_t in_pos, in_len;
    int in_eof;
    uint64_t in_count;
    /* range coder */
    uint32_t range, code;
    /* dictionary */
    uint8_t* dict;
    uint32_t dict_size, dict_pos;
    int dict_full;
    uint64_t total; /* bytes since last dictionary reset */
    /* model */
    unsigned lc, lp, pb;
    uint16_t* lit;
    size_t lit_alloc;
    uint16_t is_match[12 << 4], is_rep[12], is_rep_g0[12], is_rep_g1[12], is_rep_g2[12], is_rep0_long[12 << 4];
    uint16_t pos_slot[4][64], pos_dec[115], align[16];
    InnoLzLen len_dec, rep_len_dec;
    uint32_t state, rep0, rep1, rep2, rep3;
    uint32_t pending; /* match bytes still to copy */
    int finished;
    /* LZMA2 chunk state */
    uint32_t chunk_left;
    int chunk_mode; /* 1 = uncompressed, 2 = LZMA */
    uint64_t packed_end;
    int have_props;
} InnoLzma;

static uint8_t inno_lz_in(InnoLzma* z) {
    if (z->in_pos == z->in_len) {
        z->in_len = z->src->read(z->src, z->in, sizeof(z->in));
        z->in_pos = 0;
        if (z->in_len == 0) {
            z->in_eof = 1;
            return 0;
        }
    }
    z->in_count++;
    return z->in[z->in_pos++];
}

static inline unsigned inno_lz_bit(InnoLzma* z, uint16_t* p) {
    uint32_t v = *p, bound = (z->range >> 11) * v;
    unsigned b;
    if (z->code < bound) {
        v += ((1u << 11) - v) >> 5;
        z->range = bound;
        b = 0;
    } else {
        v -= v >> 5;
        z->code -= bound;
        z->range -= bound;
        b = 1;
    }
    *p = (uint16_t)v;
    if (z->range < (1u << 24)) {
        z->range <<= 8;
        z->code = (z->code << 8) | inno_lz_in(z);
    }
    return b;
}

static unsigned inno_lz_tree(InnoLzma* z, uint16_t* probs, unsigned bits) {
    unsigned m = 1, i;
    for (i = 0; i < bits; i++) {
        m = (m << 1) + inno_lz_bit(z, &probs[m]);
    }
    return m - (1u << bits);
}

static unsigned inno_lz_rtree(InnoLzma* z, uint16_t* probs, unsigned bits) {
    unsigned m = 1, sym = 0, i;
    for (i = 0; i < bits; i++) {
        unsigned b = inno_lz_bit(z, &probs[m]);
        m = (m << 1) + b;
        sym |= b << i;
    }
    return sym;
}

static uint32_t inno_lz_direct(InnoLzma* z, unsigned bits) {
    uint32_t res = 0;
    do {
        uint32_t t;
        z->range >>= 1;
        z->code -= z->range;
        t = 0u - (z->code >> 31);
        z->code += z->range & t;
        if (z->code == z->range) {
            inno_fail(z->e, "LZMA data corrupt");
        }
        if (z->range < (1u << 24)) {
            z->range <<= 8;
            z->code = (z->code << 8) | inno_lz_in(z);
        }
        res = (res << 1) + (t + 1);
    } while (--bits);
    return res;
}

static unsigned inno_lz_len(InnoLzma* z, InnoLzLen* d, unsigned ps) {
    if (!inno_lz_bit(z, &d->choice)) {
        return inno_lz_tree(z, d->low[ps], 3);
    }
    if (!inno_lz_bit(z, &d->choice2)) {
        return 8 + inno_lz_tree(z, d->mid[ps], 3);
    }
    return 16 + inno_lz_tree(z, d->high, 8);
}

static void inno_lz_probs_fill(uint16_t* p, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        p[i] = 1024;
    }
}

static int inno_lz_set_props(InnoLzma* z, unsigned d) {
    size_t need;
    if (d >= 9 * 5 * 5) {
        inno_fail(z->e, "Invalid LZMA properties");
        return -1;
    }
    z->lc = d % 9;
    d /= 9;
    z->lp = d % 5;
    z->pb = d / 5;
    if (z->lzma2 && z->lc + z->lp > 4) {
        inno_fail(z->e, "Invalid LZMA2 properties");
        return -1;
    }
    need = (size_t)0x300 << (z->lc + z->lp);
    if (need > z->lit_alloc) {
        free(z->lit);
        z->lit = (uint16_t*)malloc(need * sizeof(uint16_t));
        if (!z->lit) {
            z->lit_alloc = 0;
            inno_fail(z->e, "Out of memory (LZMA)");
            return -1;
        }
        z->lit_alloc = need;
    }
    return 0;
}

static void inno_lz_reset_state(InnoLzma* z) {
    inno_lz_probs_fill(z->lit, (size_t)0x300 << (z->lc + z->lp));
    inno_lz_probs_fill(z->is_match, sizeof(z->is_match) / 2);
    inno_lz_probs_fill(z->is_rep, 12);
    inno_lz_probs_fill(z->is_rep_g0, 12);
    inno_lz_probs_fill(z->is_rep_g1, 12);
    inno_lz_probs_fill(z->is_rep_g2, 12);
    inno_lz_probs_fill(z->is_rep0_long, sizeof(z->is_rep0_long) / 2);
    inno_lz_probs_fill(&z->pos_slot[0][0], sizeof(z->pos_slot) / 2);
    inno_lz_probs_fill(z->pos_dec, sizeof(z->pos_dec) / 2);
    inno_lz_probs_fill(z->align, 16);
    inno_lz_probs_fill((uint16_t*)&z->len_dec, sizeof(z->len_dec) / 2);
    inno_lz_probs_fill((uint16_t*)&z->rep_len_dec, sizeof(z->rep_len_dec) / 2);
    z->state = 0;
    z->rep0 = z->rep1 = z->rep2 = z->rep3 = 0;
    z->pending = 0;
}

static int inno_lz_rc_init(InnoLzma* z) {
    int i;
    uint8_t b = inno_lz_in(z);
    z->range = 0xFFFFFFFFu;
    z->code = 0;
    for (i = 0; i < 4; i++) {
        z->code = (z->code << 8) | inno_lz_in(z);
    }
    if (b != 0 || z->code == z->range || z->in_eof) {
        inno_fail(z->e, "LZMA data corrupt (bad range coder init)");
        return -1;
    }
    return 0;
}

static int inno_lz_alloc_dict(InnoLzma* z, uint32_t size) {
    if (size < 4096) {
        size = 4096;
    }
    if (size > 0x60000000u) {
        inno_fail(z->e, "LZMA dictionary too large (%u bytes)", (unsigned)size);
        return -1;
    }
    z->dict = (uint8_t*)malloc(size);
    if (!z->dict) {
        inno_fail(z->e, "Out of memory (LZMA dictionary of %u MiB)", (unsigned)(size >> 20));
        return -1;
    }
    z->dict_size = size;
    return 0;
}

static inline void inno_lz_put(InnoLzma* z, uint8_t b) {
    z->dict[z->dict_pos++] = b;
    if (z->dict_pos == z->dict_size) {
        z->dict_pos = 0;
        z->dict_full = 1;
    }
    z->total++;
}

static inline uint8_t inno_lz_get(InnoLzma* z, uint32_t dist) {
    return z->dict[z->dict_pos >= dist ? z->dict_pos - dist : z->dict_size - dist + z->dict_pos];
}

/* Decode one LZMA symbol. Emits a literal into out[*got] or sets z->pending. */
static void inno_lz_symbol(InnoLzma* z, uint8_t* out, size_t* got) {
    unsigned ps = (unsigned)z->total & ((1u << z->pb) - 1);
    uint32_t len;
    if (!inno_lz_bit(z, &z->is_match[(z->state << 4) + ps])) {
        unsigned prev = (z->dict_full || z->dict_pos) ? inno_lz_get(z, 1) : 0;
        unsigned ls = (((unsigned)z->total & ((1u << z->lp) - 1)) << z->lc) + (prev >> (8 - z->lc));
        uint16_t* probs = z->lit + (size_t)0x300 * ls;
        unsigned sym = 1;
        if (z->state >= 7) {
            unsigned mb = inno_lz_get(z, z->rep0 + 1);
            do {
                unsigned mbit = (mb >> 7) & 1, bit;
                mb <<= 1;
                bit = inno_lz_bit(z, &probs[((1 + mbit) << 8) + sym]);
                sym = (sym << 1) | bit;
                if (mbit != bit) {
                    break;
                }
            } while (sym < 0x100);
        }
        while (sym < 0x100) {
            sym = (sym << 1) | inno_lz_bit(z, &probs[sym]);
        }
        out[(*got)++] = (uint8_t)sym;
        inno_lz_put(z, (uint8_t)sym);
        z->state = z->state < 4 ? 0 : (z->state < 10 ? z->state - 3 : z->state - 6);
        return;
    }
    if (inno_lz_bit(z, &z->is_rep[z->state])) {
        if (!z->dict_full && z->dict_pos == 0) {
            inno_fail(z->e, "LZMA data corrupt (rep match at start)");
            return;
        }
        if (!inno_lz_bit(z, &z->is_rep_g0[z->state])) {
            if (!inno_lz_bit(z, &z->is_rep0_long[(z->state << 4) + ps])) {
                uint8_t b = inno_lz_get(z, z->rep0 + 1);
                z->state = z->state < 7 ? 9 : 11;
                out[(*got)++] = b;
                inno_lz_put(z, b);
                return;
            }
        } else {
            uint32_t dist;
            if (!inno_lz_bit(z, &z->is_rep_g1[z->state])) {
                dist = z->rep1;
            } else {
                if (!inno_lz_bit(z, &z->is_rep_g2[z->state])) {
                    dist = z->rep2;
                } else {
                    dist = z->rep3;
                    z->rep3 = z->rep2;
                }
                z->rep2 = z->rep1;
            }
            z->rep1 = z->rep0;
            z->rep0 = dist;
        }
        len = inno_lz_len(z, &z->rep_len_dec, ps);
        z->state = z->state < 7 ? 8 : 11;
    } else {
        unsigned ls, slot;
        uint32_t dist;
        z->rep3 = z->rep2;
        z->rep2 = z->rep1;
        z->rep1 = z->rep0;
        len = inno_lz_len(z, &z->len_dec, ps);
        z->state = z->state < 7 ? 7 : 10;
        ls = len < 3 ? len : 3;
        slot = inno_lz_tree(z, z->pos_slot[ls], 6);
        if (slot < 4) {
            dist = slot;
        } else {
            unsigned nd = (slot >> 1) - 1;
            dist = (2u | (slot & 1u)) << nd;
            if (slot < 14) {
                dist += inno_lz_rtree(z, z->pos_dec + dist - slot, nd);
            } else {
                dist += inno_lz_direct(z, nd - 4) << 4;
                dist += inno_lz_rtree(z, z->align, 4);
            }
        }
        if (dist == 0xFFFFFFFFu) {
            z->finished = 1; /* end marker */
            return;
        }
        z->rep0 = dist;
        if (dist >= z->dict_size || (!z->dict_full && dist >= z->dict_pos)) {
            inno_fail(z->e, "LZMA data corrupt (distance out of range)");
            return;
        }
    }
    z->pending = len + 2;
}

static int inno_lz2_next_chunk(InnoLzma* z) {
    unsigned ctrl;
    if (z->chunk_mode == 2) {
        if (z->in_count > z->packed_end) {
            inno_fail(z->e, "LZMA2 data corrupt (chunk overrun)");
            return 0;
        }
        while (z->in_count < z->packed_end && !z->in_eof) {
            inno_lz_in(z);
        }
    }
    z->chunk_mode = 0;
    ctrl = inno_lz_in(z);
    if (z->in_eof) {
        inno_fail(z->e, "Unexpected end of LZMA2 data");
        return 0;
    }
    if (ctrl == 0) {
        z->finished = 1;
        return 0;
    }
    if (ctrl == 1 || ctrl == 2) {
        uint32_t size = ((uint32_t)inno_lz_in(z) << 8);
        size |= inno_lz_in(z);
        if (ctrl == 1) {
            z->dict_pos = 0, z->dict_full = 0, z->total = 0;
        }
        z->chunk_left = size + 1;
        z->chunk_mode = 1;
        return 1;
    }
    if (ctrl >= 0x80) {
        uint32_t unpacked = (ctrl & 0x1Fu) << 16, packed;
        unsigned reset = (ctrl >> 5) & 3;
        unpacked |= (uint32_t)inno_lz_in(z) << 8;
        unpacked |= inno_lz_in(z);
        packed = (uint32_t)inno_lz_in(z) << 8;
        packed |= inno_lz_in(z);
        if (reset == 3) {
            z->dict_pos = 0, z->dict_full = 0, z->total = 0;
        }
        if (reset >= 2) {
            if (inno_lz_set_props(z, inno_lz_in(z)) != 0) {
                return 0;
            }
            z->have_props = 1;
        }
        if (!z->have_props) {
            inno_fail(z->e, "LZMA2 data corrupt (missing properties)");
            return 0;
        }
        if (reset >= 1) {
            inno_lz_reset_state(z);
        }
        z->packed_end = z->in_count + packed + 1;
        if (inno_lz_rc_init(z) != 0) {
            return 0;
        }
        z->chunk_left = unpacked + 1;
        z->chunk_mode = 2;
        return 1;
    }
    inno_fail(z->e, "LZMA2 data corrupt (bad control byte 0x%02x)", ctrl);
    return 0;
}

static size_t inno_lz_read(InnoIn* self, uint8_t* out, size_t n) {
    InnoLzma* z = (InnoLzma*)self;
    size_t got = 0;
    while (got < n && !z->finished && !z->e->failed) {
        size_t want = n - got, before = got;
        if (z->lzma2 && z->chunk_left == 0) {
            if (z->pending) {
                inno_fail(z->e, "LZMA2 data corrupt (match crosses chunk)");
                break;
            }
            if (!inno_lz2_next_chunk(z)) {
                break;
            }
            continue;
        }
        if (z->lzma2 && want > z->chunk_left) {
            want = z->chunk_left;
        }
        if (z->pending) {
            uint32_t k = z->pending < want ? z->pending : (uint32_t)want;
            uint32_t d = z->rep0 + 1, i;
            for (i = 0; i < k; i++) {
                uint8_t b = inno_lz_get(z, d);
                out[got++] = b;
                inno_lz_put(z, b);
            }
            z->pending -= k;
        } else if (z->lzma2 && z->chunk_mode == 1) {
            size_t i;
            for (i = 0; i < want; i++) {
                uint8_t b = inno_lz_in(z);
                if (z->in_eof) {
                    inno_fail(z->e, "Unexpected end of LZMA2 data");
                    break;
                }
                out[got++] = b;
                inno_lz_put(z, b);
            }
        } else {
            /* decode symbols while there is room for at least one byte */
            size_t limit = before + want;
            while (got < limit && !z->pending && !z->finished && !z->e->failed) {
                inno_lz_symbol(z, out, &got);
                if (z->in_eof) {
                    inno_fail(z->e, "Unexpected end of LZMA data");
                }
            }
        }
        if (z->lzma2) {
            z->chunk_left -= (uint32_t)(got - before);
        }
    }
    return got;
}

/* Create an LZMA1 (5-byte header) or LZMA2 (1-byte header) decoder reading from src. */
static InnoLzma* inno_lz_open(InnoIn* src, InnoErr* e, int lzma2) {
    InnoLzma* z = (InnoLzma*)calloc(1, sizeof(InnoLzma));
    uint8_t hdr[5];
    if (!z) {
        inno_fail(e, "Out of memory (LZMA)");
        return NULL;
    }
    z->base.read = inno_lz_read;
    z->e = e;
    z->src = src;
    z->lzma2 = lzma2;
    if (!lzma2) {
        if (inno_read_full(src, e, hdr, 5) != 0 || inno_lz_set_props(z, hdr[0]) != 0
            || inno_lz_alloc_dict(z, inno_le32(hdr + 1)) != 0) {
            free(z->lit);
            free(z);
            return NULL;
        }
        inno_lz_reset_state(z);
        if (inno_lz_rc_init(z) != 0) {
            free(z->lit);
            free(z->dict);
            free(z);
            return NULL;
        }
    } else {
        uint32_t dsize;
        if (inno_read_full(src, e, hdr, 1) != 0) {
            free(z);
            return NULL;
        }
        if (hdr[0] > 40) {
            inno_fail(e, "Invalid LZMA2 dictionary size");
            free(z);
            return NULL;
        }
        dsize = hdr[0] == 40 ? 0xFFFFFFFFu : ((2u | (hdr[0] & 1u)) << (hdr[0] / 2 + 11));
        if (inno_lz_alloc_dict(z, dsize) != 0) {
            free(z);
            return NULL;
        }
    }
    return z;
}

static void inno_lz_close(InnoLzma* z) {
    if (z) {
        free(z->lit);
        free(z->dict);
        free(z);
    }
}

/* --- Checksum tee: hashes everything read through it ------------------------ */

typedef struct {
    InnoIn base;
    InnoIn* src;
    int use_sha1;
    InnoSha1 sha;
    InnoMd5 md5;
} InnoHashIn;

static size_t inno_hash_read(InnoIn* self, uint8_t* out, size_t n) {
    InnoHashIn* h = (InnoHashIn*)self;
    size_t got = h->src->read(h->src, out, n);
    if (h->use_sha1) {
        inno_sha1_update(&h->sha, out, got);
    } else {
        inno_md5_update(&h->md5, out, got);
    }
    return got;
}

/* ------------------------------------------------------------------------- */
/* zlib / DEFLATE decoder (RFC 1950 / 1951), used for GOG Galaxy file parts   */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint16_t count[16];
    uint16_t symbol[288];
} InnoHuff;

typedef struct {
    InnoIn base;
    InnoErr* e;
    InnoIn* src;
    uint8_t in[65536];
    size_t in_pos, in_len;
    uint32_t bitbuf;
    unsigned bitcnt;
    unsigned overrun; /* zero bytes padded past the end of input */
    uint8_t win[32768];
    uint32_t wpos;
    uint64_t total;
    int state; /* 0 zlib header, 1 block header, 2 stored, 3 huffman, 4 trailer, 5 done */
    int last_block;
    uint32_t stored_left;
    uint32_t match_len, match_dist;
    InnoHuff lit, dist;
    uint32_t adler_a, adler_b;
} InnoInflate;

static void inno_zi_need(InnoInflate* z, unsigned n) {
    while (z->bitcnt < n) {
        uint32_t b;
        if (z->in_pos == z->in_len) {
            z->in_len = z->src->read(z->src, z->in, sizeof(z->in));
            z->in_pos = 0;
        }
        if (z->in_pos < z->in_len) {
            b = z->in[z->in_pos++];
        } else {
            b = 0;
            z->overrun++;
        }
        z->bitbuf |= b << z->bitcnt;
        z->bitcnt += 8;
    }
}

static uint32_t inno_zi_bits(InnoInflate* z, unsigned n) {
    uint32_t v;
    if (n == 0) {
        return 0;
    }
    inno_zi_need(z, n);
    v = z->bitbuf & ((1u << n) - 1);
    z->bitbuf >>= n;
    z->bitcnt -= n;
    return v;
}

/* Build canonical Huffman decoding tables; returns 0 if complete, >0 if
 * incomplete, <0 if over-subscribed (same convention as zlib's puff). */
static int inno_zi_build(InnoHuff* h, const uint8_t* lens, int n) {
    uint16_t offs[16];
    int left = 1, len, sym;
    memset(h->count, 0, sizeof(h->count));
    for (sym = 0; sym < n; sym++) {
        h->count[lens[sym]]++;
    }
    if (h->count[0] == n) {
        return 0;
    }
    for (len = 1; len < 16; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) {
            return left;
        }
    }
    offs[1] = 0;
    for (len = 1; len < 15; len++) {
        offs[len + 1] = (uint16_t)(offs[len] + h->count[len]);
    }
    for (sym = 0; sym < n; sym++) {
        if (lens[sym]) {
            h->symbol[offs[lens[sym]]++] = (uint16_t)sym;
        }
    }
    return left;
}

static int inno_zi_decode(InnoInflate* z, const InnoHuff* h) {
    int code = 0, first = 0, index = 0, len;
    uint32_t bits;
    inno_zi_need(z, 15);
    bits = z->bitbuf;
    for (len = 1; len < 16; len++) {
        int count;
        code |= (int)(bits & 1);
        bits >>= 1;
        count = h->count[len];
        if (code - count < first) {
            z->bitbuf >>= len;
            z->bitcnt -= (unsigned)len;
            return h->symbol[index + (code - first)];
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    inno_fail(z->e, "Corrupt deflate data (bad Huffman code)");
    return -1;
}

static int inno_zi_dynamic(InnoInflate* z) {
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    uint8_t lens[320];
    int nlen = (int)inno_zi_bits(z, 5) + 257, ndist = (int)inno_zi_bits(z, 5) + 1, ncode = (int)inno_zi_bits(z, 4) + 4;
    int i, err;
    if (nlen > 286 || ndist > 30) {
        inno_fail(z->e, "Corrupt deflate data (bad code counts)");
        return -1;
    }
    memset(lens, 0, sizeof(lens));
    for (i = 0; i < ncode; i++) {
        lens[order[i]] = (uint8_t)inno_zi_bits(z, 3);
    }
    if (inno_zi_build(&z->lit, lens, 19) != 0) {
        inno_fail(z->e, "Corrupt deflate data (bad code lengths)");
        return -1;
    }
    memset(lens, 0, sizeof(lens));
    i = 0;
    while (i < nlen + ndist) {
        int sym = inno_zi_decode(z, &z->lit), rep, val = 0;
        if (sym < 0) {
            return -1;
        }
        if (sym < 16) {
            lens[i++] = (uint8_t)sym;
            continue;
        }
        if (sym == 16) {
            if (i == 0) {
                inno_fail(z->e, "Corrupt deflate data (repeat without length)");
                return -1;
            }
            val = lens[i - 1];
            rep = 3 + (int)inno_zi_bits(z, 2);
        } else if (sym == 17) {
            rep = 3 + (int)inno_zi_bits(z, 3);
        } else {
            rep = 11 + (int)inno_zi_bits(z, 7);
        }
        if (i + rep > nlen + ndist) {
            inno_fail(z->e, "Corrupt deflate data (too many lengths)");
            return -1;
        }
        while (rep--) {
            lens[i++] = (uint8_t)val;
        }
    }
    if (lens[256] == 0) {
        inno_fail(z->e, "Corrupt deflate data (no end-of-block code)");
        return -1;
    }
    err = inno_zi_build(&z->lit, lens, nlen);
    if (err < 0 || (err > 0 && nlen - z->lit.count[0] != 1)) {
        inno_fail(z->e, "Corrupt deflate data (bad literal/length code)");
        return -1;
    }
    err = inno_zi_build(&z->dist, lens + nlen, ndist);
    if (err < 0 || (err > 0 && ndist - z->dist.count[0] != 1)) {
        inno_fail(z->e, "Corrupt deflate data (bad distance code)");
        return -1;
    }
    return 0;
}

static void inno_zi_fixed(InnoInflate* z) {
    uint8_t lens[320];
    int i;
    for (i = 0; i < 144; i++) {
        lens[i] = 8;
    }
    for (; i < 256; i++) {
        lens[i] = 9;
    }
    for (; i < 280; i++) {
        lens[i] = 7;
    }
    for (; i < 288; i++) {
        lens[i] = 8;
    }
    inno_zi_build(&z->lit, lens, 288);
    for (i = 0; i < 30; i++) {
        lens[i] = 5;
    }
    inno_zi_build(&z->dist, lens, 30);
}

static inline void inno_zi_put(InnoInflate* z, uint8_t* out, size_t* got, uint8_t b) {
    out[(*got)++] = b;
    z->win[z->wpos] = b;
    z->wpos = (z->wpos + 1) & 32767u;
    z->total++;
}

static void inno_zi_adler(InnoInflate* z, const uint8_t* p, size_t n) {
    uint32_t a = z->adler_a, b = z->adler_b;
    while (n) {
        size_t k = n > 5552 ? 5552 : n;
        n -= k;
        while (k--) {
            a += *p++;
            b += a;
        }
        a %= 65521u;
        b %= 65521u;
    }
    z->adler_a = a, z->adler_b = b;
}

static size_t inno_zi_read(InnoIn* self, uint8_t* out, size_t n) {
    static const uint16_t lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83,
        99, 115, 131, 163, 195, 227, 258 };
    static const uint8_t lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5,
        5, 0 };
    static const uint16_t dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    static const uint8_t dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11,
        11, 12, 12, 13, 13 };
    InnoInflate* z = (InnoInflate*)self;
    size_t got = 0, adl = 0;
    while (got < n && !z->e->failed && z->state != 5) {
        if (z->overrun > 4) {
            inno_fail(z->e, "Unexpected end of deflate data");
            break;
        }
        if (z->match_len) {
            while (z->match_len && got < n) {
                inno_zi_put(z, out, &got, z->win[(z->wpos - z->match_dist) & 32767u]);
                z->match_len--;
            }
            continue;
        }
        switch (z->state) {
        case 0: {
            uint32_t cmf = inno_zi_bits(z, 8), flg = inno_zi_bits(z, 8);
            if ((cmf & 15) != 8 || (cmf >> 4) > 7 || ((cmf << 8) | flg) % 31 != 0 || (flg & 0x20)) {
                inno_fail(z->e, "Bad zlib header in GOG file part");
                break;
            }
            z->state = 1;
            break;
        }
        case 1: {
            uint32_t type;
            if (z->last_block) {
                z->state = 4;
                break;
            }
            z->last_block = (int)inno_zi_bits(z, 1);
            type = inno_zi_bits(z, 2);
            if (type == 0) {
                uint32_t len, nlen;
                z->bitbuf >>= z->bitcnt & 7;
                z->bitcnt -= z->bitcnt & 7;
                len = inno_zi_bits(z, 16);
                nlen = inno_zi_bits(z, 16);
                if (len != (~nlen & 0xFFFFu)) {
                    inno_fail(z->e, "Corrupt deflate data (stored block length)");
                    break;
                }
                z->stored_left = len;
                z->state = 2;
            } else if (type == 1) {
                inno_zi_fixed(z);
                z->state = 3;
            } else if (type == 2) {
                if (inno_zi_dynamic(z) == 0) {
                    z->state = 3;
                }
            } else {
                inno_fail(z->e, "Corrupt deflate data (bad block type)");
            }
            break;
        }
        case 2:
            while (z->stored_left && got < n) {
                inno_zi_put(z, out, &got, (uint8_t)inno_zi_bits(z, 8));
                z->stored_left--;
            }
            if (!z->stored_left) {
                z->state = 1;
            }
            break;
        case 3:
            while (got < n && !z->match_len) {
                int sym = inno_zi_decode(z, &z->lit);
                if (sym < 0) {
                    break;
                }
                if (sym < 256) {
                    inno_zi_put(z, out, &got, (uint8_t)sym);
                } else if (sym == 256) {
                    z->state = 1;
                    break;
                } else {
                    int ds;
                    uint32_t dist;
                    sym -= 257;
                    if (sym >= 29) {
                        inno_fail(z->e, "Corrupt deflate data (bad length code)");
                        break;
                    }
                    z->match_len = lbase[sym] + inno_zi_bits(z, lext[sym]);
                    ds = inno_zi_decode(z, &z->dist);
                    if (ds < 0) {
                        break;
                    }
                    if (ds >= 30) {
                        inno_fail(z->e, "Corrupt deflate data (bad distance code)");
                        break;
                    }
                    dist = dbase[ds] + inno_zi_bits(z, dext[ds]);
                    if (dist > z->total || dist > 32768u) {
                        inno_fail(z->e, "Corrupt deflate data (distance too far back)");
                        break;
                    }
                    z->match_dist = dist;
                }
            }
            break;
        case 4: {
            uint32_t want = 0, a, b;
            int k;
            z->bitbuf >>= z->bitcnt & 7;
            z->bitcnt -= z->bitcnt & 7;
            for (k = 0; k < 4; k++) {
                want = (want << 8) | inno_zi_bits(z, 8);
            }
            inno_zi_adler(z, out + adl, got - adl);
            adl = got;
            a = z->adler_a, b = z->adler_b;
            if (((b << 16) | a) != want) {
                inno_fail(z->e, "Adler-32 mismatch in GOG file part (installer corrupt)");
            }
            if (z->overrun) {
                inno_fail(z->e, "Unexpected end of deflate data");
            }
            z->state = 5;
            break;
        }
        default:
            break;
        }
    }
    inno_zi_adler(z, out + adl, got - adl);
    return got;
}

static void inno_zi_init(InnoInflate* z, InnoIn* src, InnoErr* e) {
    z->base.read = inno_zi_read;
    z->e = e;
    z->src = src;
    z->in_pos = z->in_len = 0;
    z->bitbuf = 0, z->bitcnt = 0, z->overrun = 0;
    z->wpos = 0, z->total = 0;
    z->state = 0, z->last_block = 0;
    z->stored_left = 0, z->match_len = 0, z->match_dist = 0;
    z->adler_a = 1, z->adler_b = 0;
}

/* ------------------------------------------------------------------------- */
/* Setup header parsing                                                       */
/* ------------------------------------------------------------------------- */

#define INNO_VER(a, b, c) ((uint32_t)(a) * 10000u + (uint32_t)(b) * 100u + (uint32_t)(c))

typedef struct {
    InnoIn* in;
    InnoErr* e;
    uint32_t ver;
    int unicode;
} InnoParse;

static uint32_t inno_p_u32(InnoParse* p) {
    uint8_t b[4];
    if (inno_read_full(p->in, p->e, b, 4) != 0) {
        return 0;
    }
    return inno_le32(b);
}

static uint64_t inno_p_u64(InnoParse* p) {
    uint64_t lo = inno_p_u32(p);
    uint64_t hi = inno_p_u32(p);
    return lo | (hi << 32);
}

static void inno_p_skip(InnoParse* p, uint64_t n) {
    if (!p->e->failed) {
        inno_skip(p->in, p->e, n);
    }
}

static void inno_p_skip_str(InnoParse* p, int count) {
    while (count-- > 0 && !p->e->failed) {
        uint32_t len = inno_p_u32(p);
        if (len > (256u << 20)) {
            inno_fail(p->e, "Installer header corrupt (string length %u)", (unsigned)len);
            return;
        }
        inno_p_skip(p, len);
    }
}

/* Read a stored string and convert it to UTF-8 (UTF-16LE for Unicode installers,
 * Windows-1252/Latin-1 approximation otherwise). Returns malloc'd string. */
static char* inno_p_str(InnoParse* p) {
    uint32_t len = inno_p_u32(p), i;
    uint8_t* raw;
    char* out;
    size_t o = 0;
    if (p->e->failed) {
        return NULL;
    }
    if (len > (16u << 20)) {
        inno_fail(p->e, "Installer header corrupt (string length %u)", (unsigned)len);
        return NULL;
    }
    raw = (uint8_t*)malloc(len + 1);
    out = (char*)malloc((size_t)len * 3 + 4);
    if (!raw || !out) {
        free(raw);
        free(out);
        inno_fail(p->e, "Out of memory");
        return NULL;
    }
    if (len && inno_read_full(p->in, p->e, raw, len) != 0) {
        free(raw);
        free(out);
        return NULL;
    }
    if (p->unicode) {
        for (i = 0; i + 1 < len; i += 2) {
            uint32_t c = inno_le16(raw + i);
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < len) {
                uint32_t c2 = inno_le16(raw + i + 2);
                if (c2 >= 0xDC00 && c2 < 0xE000) {
                    c = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
                    i += 2;
                }
            }
            if (c < 0x80) {
                out[o++] = (char)c;
            } else if (c < 0x800) {
                out[o++] = (char)(0xC0 | (c >> 6));
                out[o++] = (char)(0x80 | (c & 0x3F));
            } else if (c < 0x10000) {
                out[o++] = (char)(0xE0 | (c >> 12));
                out[o++] = (char)(0x80 | ((c >> 6) & 0x3F));
                out[o++] = (char)(0x80 | (c & 0x3F));
            } else {
                out[o++] = (char)(0xF0 | (c >> 18));
                out[o++] = (char)(0x80 | ((c >> 12) & 0x3F));
                out[o++] = (char)(0x80 | ((c >> 6) & 0x3F));
                out[o++] = (char)(0x80 | (c & 0x3F));
            }
        }
    } else {
        for (i = 0; i < len; i++) {
            uint8_t c = raw[i];
            if (c < 0x80) {
                out[o++] = (char)c;
            } else {
                out[o++] = (char)(0xC0 | (c >> 6));
                out[o++] = (char)(0x80 | (c & 0x3F));
            }
        }
    }
    out[o] = '\0';
    free(raw);
    return out;
}

/* Delphi set: one bit per flag, 3-byte sets are padded to 4 bytes. */
static void inno_p_skip_flags(InnoParse* p, unsigned nflags) {
    unsigned bytes = (nflags + 7) / 8;
    if (bytes == 3) {
        bytes = 4;
    }
    inno_p_skip(p, bytes);
}

static uint64_t inno_p_flags(InnoParse* p, unsigned nflags) {
    unsigned bytes = (nflags + 7) / 8, i;
    uint8_t b[8] = { 0 };
    uint64_t v = 0;
    if (bytes == 3) {
        bytes = 4;
    }
    if (bytes > 8 || inno_read_full(p->in, p->e, b, bytes) != 0) {
        return 0;
    }
    for (i = 0; i < bytes; i++) {
        v |= (uint64_t)b[i] << (8 * i);
    }
    return v;
}

#define INNO_WINVER_SIZE 20 /* windows_version_range: 2 x (win 4 + nt 4 + sp 2) */

static void inno_p_header(InnoParse* p, uint32_t counts[16], uint32_t* slices_per_disk, unsigned* compression,
    char** base_filename) {
    uint32_t v = p->ver;
    int nstr, i;
    unsigned nflags;

    /* app_name, app_versioned_name, app_id, copyright, publisher, publisher_url */
    inno_p_skip_str(p, 6);
    if (v >= INNO_VER(5, 1, 13)) {
        inno_p_skip_str(p, 1); /* support phone */
    }
    /* support_url, updates_url, app_version, default_dir_name, default_group_name */
    inno_p_skip_str(p, 5);
    *base_filename = inno_p_str(p);
    /* uninstall_files_dir, uninstall_name, uninstall_icon, app_mutex,
     * default_user_name, default_user_org, default_serial,
     * readme, contact, comments, modify_path */
    nstr = 11;
    if (v >= INNO_VER(5, 3, 8)) {
        nstr++; /* create_uninstall_registry_key */
    }
    if (v >= INNO_VER(5, 3, 10)) {
        nstr++; /* uninstallable */
    }
    if (v >= INNO_VER(5, 5, 0)) {
        nstr++; /* close_applications_filter */
    }
    if (v >= INNO_VER(5, 5, 6)) {
        nstr++; /* setup_mutex */
    }
    if (v >= INNO_VER(5, 6, 1)) {
        nstr += 2; /* changes_environment, changes_associations */
    }
    nstr += 3; /* license_text, info_before, info_after (5.2.5+) */
    if (v < INNO_VER(5, 3, 10)) {
        nstr++; /* uninstaller_signature (5.2.1 - 5.3.9) */
    }
    nstr++; /* compiled_code */
    inno_p_skip_str(p, nstr);
    if (!p->unicode) {
        inno_p_skip(p, 32); /* lead bytes */
    }
    /* languages, messages, permissions, types, components, tasks, directories,
     * files, data entries, icons, ini, registry, delete, uninstall delete,
     * run, uninstall run */
    for (i = 0; i < 16; i++) {
        counts[i] = inno_p_u32(p);
    }
    inno_p_skip(p, INNO_WINVER_SIZE);
    inno_p_skip(p, 8); /* back_color, back_color2 */
    if (v < INNO_VER(5, 5, 7)) {
        inno_p_skip(p, 4); /* image_back_color */
    } else {
        inno_p_skip(p, 1); /* image_alpha_format */
    }
    inno_p_skip(p, v >= INNO_VER(5, 3, 9) ? 20 : 16); /* password hash (SHA-1 / MD5) */
    inno_p_skip(p, 8);                                /* password salt */
    inno_p_skip(p, 8);                                /* extra_disk_space_required */
    *slices_per_disk = inno_p_u32(p);
    inno_p_skip(p, 1); /* uninstall_log_mode */
    inno_p_skip(p, 1); /* dir_exists_warning */
    inno_p_skip(p, 1); /* privileges_required */
    inno_p_skip(p, 2); /* show_language_dialog, language_detection */
    {
        uint8_t c = 0;
        if (!p->e->failed) {
            inno_read_full(p->in, p->e, &c, 1);
        }
        *compression = c; /* 0 stored, 1 zlib, 2 bzip2, 3 lzma1, 4 lzma2 */
    }
    inno_p_skip(p, 2); /* architectures allowed / installed in 64-bit mode */
    if (v < INNO_VER(5, 3, 10)) {
        inno_p_skip(p, 8); /* signed uninstaller size + checksum (5.2.1 - 5.3.9) */
    }
    if (v >= INNO_VER(5, 3, 3)) {
        inno_p_skip(p, 2); /* disable_dir_page, disable_program_group_page */
    }
    if (v >= INNO_VER(5, 5, 0)) {
        inno_p_skip(p, 8); /* uninstall_display_size */
    } else if (v >= INNO_VER(5, 3, 6)) {
        inno_p_skip(p, 4);
    }
    /* Option flags (see innoextract setup/header.cpp for the full list) */
    nflags = 39; /* flags common to all 5.2.5 - 5.6.x versions */
    if (v < INNO_VER(5, 3, 10)) {
        nflags++; /* Uninstallable */
    }
    if (v < INNO_VER(5, 3, 3)) {
        nflags += 2; /* DisableDirPage, DisableProgramGroupPage */
    }
    if (v < INNO_VER(5, 6, 1)) {
        nflags += 2; /* ChangesAssociations, ChangesEnvironment */
    }
    if (v < INNO_VER(5, 3, 8)) {
        nflags++; /* CreateUninstallRegKey */
    }
    if (!p->unicode) {
        nflags++; /* ShowUndisplayableLanguages */
    }
    if (v >= INNO_VER(5, 3, 8)) {
        nflags++; /* UsePreviousLanguage */
    }
    if (v >= INNO_VER(5, 3, 9)) {
        nflags++; /* DisableWelcomePage */
    }
    if (v >= INNO_VER(5, 5, 0)) {
        nflags += 3; /* CloseApplications, RestartApplications, AllowNetworkDrive */
    }
    if (v >= INNO_VER(5, 5, 7)) {
        nflags++; /* ForceCloseApplications */
    }
    inno_p_skip_flags(p, nflags);
}

static void inno_p_skip_entries(InnoParse* p, const uint32_t counts[16]) {
    uint32_t v = p->ver, i;
    /* languages */
    for (i = 0; i < counts[0] && !p->e->failed; i++) {
        inno_p_skip_str(p, 10);
        inno_p_skip(p, 4); /* language id */
        if (!p->unicode) {
            inno_p_skip(p, 4); /* codepage */
        } else if (v < INNO_VER(5, 3, 0)) {
            inno_p_skip(p, 4);
        }
        inno_p_skip(p, 16); /* font sizes */
        inno_p_skip(p, 1);  /* right_to_left (5.2.3+) */
    }
    /* messages */
    for (i = 0; i < counts[1] && !p->e->failed; i++) {
        inno_p_skip_str(p, 2);
        inno_p_skip(p, 4);
    }
    /* permissions */
    for (i = 0; i < counts[2] && !p->e->failed; i++) {
        inno_p_skip_str(p, 1);
    }
    /* types */
    for (i = 0; i < counts[3] && !p->e->failed; i++) {
        inno_p_skip_str(p, 4);
        inno_p_skip(p, INNO_WINVER_SIZE);
        inno_p_skip(p, 1 + 1 + 8); /* flags, setup type, size */
    }
    /* components */
    for (i = 0; i < counts[4] && !p->e->failed; i++) {
        inno_p_skip_str(p, 5);
        inno_p_skip(p, 8 + 4 + 1); /* extra disk space, level, used */
        inno_p_skip(p, INNO_WINVER_SIZE);
        inno_p_skip(p, 1 + 8); /* flags, size */
    }
    /* tasks */
    for (i = 0; i < counts[5] && !p->e->failed; i++) {
        inno_p_skip_str(p, 6);
        inno_p_skip(p, 4 + 1); /* level, used */
        inno_p_skip(p, INNO_WINVER_SIZE);
        inno_p_skip(p, 1); /* flags */
    }
    /* directories */
    for (i = 0; i < counts[6] && !p->e->failed; i++) {
        inno_p_skip_str(p, 1 + 6); /* name + condition strings */
        inno_p_skip(p, 4);         /* attributes */
        inno_p_skip(p, INNO_WINVER_SIZE);
        inno_p_skip(p, 2 + 1); /* permission, flags */
    }
}

/* ------------------------------------------------------------------------- */
/* Extraction                                                                 */
/* ------------------------------------------------------------------------- */

/* An output file (a '/'-separated path relative to the output directory). */
typedef struct {
    char* rel;
} InnoOut;

/* One piece of data written into an output file. Regular files have one target
 * at offset 0; GOG Galaxy files are split into zlib-deflated parts. */
typedef struct {
    int out;
    uint64_t offset; /* position in the output file */
    uint64_t usize;  /* expected (uncompressed) size */
    int zlib;        /* part is a zlib stream (GOG Galaxy) */
    int next;        /* next target using the same data entry */
} InnoTarget;

typedef struct {
    uint32_t first_slice, last_slice, chunk_offset;
    uint64_t file_offset, file_size, chunk_size;
    uint8_t sum[20];
    uint32_t flags;
    int first_target; /* -1 = not needed */
} InnoDataEnt;

#define INNO_DF_CALL_OPT (1u << 4)
#define INNO_DF_ENCRYPTED (1u << 6)
#define INNO_DF_COMPRESSED (1u << 7)

static int inno_mkdirs(const char* path) {
    char tmp[INNO_PATH_MAX];
    size_t i;
    struct stat st;
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (i = 1; tmp[i]; i++) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            char c = tmp[i];
            if (i == 2 && tmp[1] == ':') {
                continue;
            }
            tmp[i] = '\0';
            if (stat(tmp, &st) != 0 && INNO_MKDIR(tmp) != 0 && errno != EEXIST) {
                return -1;
            }
            tmp[i] = c;
        }
    }
    if (stat(tmp, &st) != 0 && INNO_MKDIR(tmp) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

/* Turn a '\' or '/' separated relative path into a safe '/'-separated one
 * (with an optional prefix); returns NULL for absolute / unsafe paths. */
static char* inno_safe_relpath(const char* prefix, const char* s) {
    char* out;
    size_t i, o, comp_start;
    if (!s || !s[0]) {
        return NULL;
    }
    out = (char*)malloc(strlen(prefix) + strlen(s) + 1);
    if (!out) {
        return NULL;
    }
    strcpy(out, prefix);
    o = comp_start = strlen(prefix);
    for (i = 0;; i++) {
        char c = s[i];
        if (c == '\\' || c == '/' || c == '\0') {
            size_t clen = o - comp_start;
            if (clen == 0 || (clen == 1 && out[comp_start] == '.')
                || (clen == 2 && out[comp_start] == '.' && out[comp_start + 1] == '.')) {
                free(out);
                return NULL;
            }
            if (c == '\0') {
                break;
            }
            out[o++] = '/';
            comp_start = o;
            continue;
        }
        if (c == ':' || c == '{' || c == '}' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>'
            || c == '|' || (unsigned char)c < 0x20) {
            free(out);
            return NULL;
        }
        out[o++] = c;
    }
    out[o] = '\0';
    return out;
}

/* Map an Inno Setup destination like "{app}\a\b" to "app/a/b" (innoextract layout). */
static char* inno_dest_relpath(const char* dest) {
    if (!dest || strlen(dest) < 6 || dest[0] != '{' || tolower((unsigned char)dest[1]) != 'a'
        || tolower((unsigned char)dest[2]) != 'p' || tolower((unsigned char)dest[3]) != 'p' || dest[4] != '}'
        || (dest[5] != '\\' && dest[5] != '/')) {
        return NULL;
    }
    return inno_safe_relpath("app/", dest + 6);
}

/* Parse a GOG Galaxy script call like "before_install('md5', 'CARMA\X.EXE', 2);".
 * Fills up to `max` arguments (each truncated to `asz` bytes); returns the
 * argument count, or -1 if `code` is not a call to `name`. */
static int inno_parse_call(const char* code, const char* name, char args[][INNO_PATH_MAX], int max) {
    const char* p = code;
    size_t nl = strlen(name);
    int n = 0;
    if (!p) {
        return -1;
    }
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    if (strncmp(p, name, nl) != 0) {
        return -1;
    }
    p += nl;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p != '(') {
        return -1;
    }
    p++;
    for (;;) {
        char buf[INNO_PATH_MAX];
        size_t o = 0;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            p++;
        }
        if (*p == ')' && n == 0) {
            break;
        }
        if (*p == '\'') {
            p++;
            for (;;) {
                if (*p == '\0') {
                    return -1;
                }
                if (*p == '\'') {
                    if (p[1] == '\'') {
                        if (o + 1 < sizeof(buf)) {
                            buf[o++] = '\'';
                        }
                        p += 2;
                        continue;
                    }
                    p++;
                    break;
                }
                if (o + 1 < sizeof(buf)) {
                    buf[o++] = *p;
                }
                p++;
            }
        } else {
            while (*p && !strchr(" \t\r\n(),'", *p)) {
                if (o + 1 < sizeof(buf)) {
                    buf[o++] = *p;
                }
                p++;
            }
        }
        buf[o] = '\0';
        if (n < max) {
            memcpy(args[n], buf, o + 1);
        }
        n++;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            p++;
        }
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == ')') {
            break;
        }
        return -1;
    }
    return n;
}

static int inno_cmp_data(const void* a, const void* b, const InnoDataEnt* d) {
    const InnoDataEnt* x = &d[*(const int*)a];
    const InnoDataEnt* y = &d[*(const int*)b];
    if (x->first_slice != y->first_slice) {
        return x->first_slice < y->first_slice ? -1 : 1;
    }
    if (x->chunk_offset != y->chunk_offset) {
        return x->chunk_offset < y->chunk_offset ? -1 : 1;
    }
    if (x->file_offset != y->file_offset) {
        return x->file_offset < y->file_offset ? -1 : 1;
    }
    return 0;
}

/* qsort has no user pointer in C99; use a file-static (imports run one at a time). */
static const InnoDataEnt* inno_sort_data;
static int inno_qsort_cmp(const void* a, const void* b) {
    return inno_cmp_data(a, b, inno_sort_data);
}

typedef struct {
    InnoExtractOptions* opt;
    uint64_t total, done_base;
    InnoRawIn* raw;
    uint64_t last_report;
} InnoProg;

static void inno_progress(InnoProg* pr, int force) {
    uint64_t done = pr->done_base + (pr->raw ? pr->raw->consumed : 0);
    if (!pr->opt->progress) {
        return;
    }
    if (!force && done - pr->last_report < (1u << 20)) {
        return;
    }
    pr->last_report = done;
    pr->opt->progress(pr->opt->progress_user, done > pr->total ? pr->total : done, pr->total);
}

/* Growable arrays for outputs and targets */
typedef struct {
    InnoOut* outs;
    int nouts, cap_outs;
    InnoTarget* tg;
    int ntg, cap_tg;
} InnoPlan;

static int inno_plan_out(InnoPlan* pl, InnoErr* e, char* rel) {
    if (pl->nouts == pl->cap_outs) {
        int cap = pl->cap_outs ? pl->cap_outs * 2 : 256;
        InnoOut* n = (InnoOut*)realloc(pl->outs, (size_t)cap * sizeof(InnoOut));
        if (!n) {
            free(rel);
            inno_fail(e, "Out of memory");
            return -1;
        }
        pl->outs = n, pl->cap_outs = cap;
    }
    pl->outs[pl->nouts].rel = rel;
    return pl->nouts++;
}

static void inno_plan_target(InnoPlan* pl, InnoErr* e, int out, uint64_t offset, uint64_t usize, int zlib,
    uint32_t loc) {
    if (pl->ntg == pl->cap_tg) {
        int cap = pl->cap_tg ? pl->cap_tg * 2 : 256;
        InnoTarget* n = (InnoTarget*)realloc(pl->tg, (size_t)cap * sizeof(InnoTarget));
        if (!n) {
            inno_fail(e, "Out of memory");
            return;
        }
        pl->tg = n, pl->cap_tg = cap;
    }
    pl->tg[pl->ntg].out = out;
    pl->tg[pl->ntg].offset = offset;
    pl->tg[pl->ntg].usize = usize;
    pl->tg[pl->ntg].zlib = zlib;
    pl->tg[pl->ntg].next = (int)loc; /* data entry index until linked */
    pl->ntg++;
}

/* Copy `len` bytes written for target `from` into target `to` (duplicate files). */
static void inno_copy_range(InnoErr* e, const char* out_dir, const InnoPlan* pl, int from, int to, uint64_t len,
    uint8_t* buf, size_t buf_size) {
    char src[INNO_PATH_MAX], dst[INNO_PATH_MAX];
    FILE *in, *out;
    snprintf(src, sizeof(src), "%s/%s", out_dir, pl->outs[pl->tg[from].out].rel);
    snprintf(dst, sizeof(dst), "%s/%s", out_dir, pl->outs[pl->tg[to].out].rel);
    in = fopen(src, "rb");
    if (!in) {
        inno_fail(e, "Could not read %s", src);
        return;
    }
    out = fopen(dst, "r+b");
    if (!out) {
        fclose(in);
        inno_fail(e, "Could not write %s", dst);
        return;
    }
    if (INNO_FSEEK(in, pl->tg[from].offset) != 0 || INNO_FSEEK(out, pl->tg[to].offset) != 0) {
        inno_fail(e, "Seek failed while copying %s", dst);
    }
    while (len > 0 && !e->failed) {
        size_t take = len > buf_size ? buf_size : (size_t)len;
        if (fread(buf, 1, take, in) != take || fwrite(buf, 1, take, out) != take) {
            inno_fail(e, "Copy failed for %s", dst);
            break;
        }
        len -= take;
    }
    fclose(in);
    if (fclose(out) != 0) {
        inno_fail(e, "Write failed (disk full?)");
    }
}

static int inno_extract(InnoExtractOptions* opt, char* err, size_t err_size) {
    InnoErr e;
    FILE* f = NULL;
    uint32_t hdr_off = 0, data_off = 0;
    uint64_t file_size = 0;
    char verstr[65];
    uint32_t ver = 0;
    int unicode = 0;
    uint32_t counts[16];
    uint32_t slices_per_disk = 1;
    unsigned compression = 0;
    char* base_filename = NULL;
    InnoPlan plan;
    InnoDataEnt* data = NULL;
    uint32_t ndata = 0;
    int* order = NULL;
    int norder = 0;
    InnoRawIn* raw = NULL;
    InnoInflate* zi = NULL;
    InnoCallFilter* cf = NULL;
    uint8_t* iobuf = NULL;
    const size_t iobuf_size = 1u << 18;
    InnoProg prog;
    char (*args)[INNO_PATH_MAX] = NULL;
    int i;

    memset(&e, 0, sizeof(e));
    memset(&prog, 0, sizeof(prog));
    memset(&plan, 0, sizeof(plan));
    memset(counts, 0, sizeof(counts));
    opt->files_written = 0;
    inno_crc_init();

    f = fopen(opt->installer, "rb");
    if (!f) {
        inno_fail(&e, "Could not open %s", opt->installer);
        goto done;
    }
    {
        int64_t sz;
        if (INNO_FSEEK_END(f) != 0 || (sz = INNO_FTELL(f)) < 0 || INNO_FSEEK(f, 0) != 0) {
            inno_fail(&e, "Could not read %s", opt->installer);
            goto done;
        }
        file_size = (uint64_t)sz;
    }

    /* --- 1. Locate the setup loader offset table (PE resource RCDATA #11111) --- */
    {
        uint8_t h[4096];
        size_t hn = fread(h, 1, sizeof(h), f);
        uint32_t pe, nsec, optsz, optoff, secoff, rsrc_rva = 0, rsrc_off = 0, table_off = 0;
        int found = 0;
        if (hn < 0x40 || h[0] != 'M' || h[1] != 'Z') {
            inno_fail(&e, "Not a Windows executable / GOG installer");
            goto done;
        }
        pe = inno_le32(h + 0x3C);
        if (pe > hn - 24 || memcmp(h + pe, "PE\0\0", 4) != 0) {
            inno_fail(&e, "Not a valid PE executable");
            goto done;
        }
        nsec = inno_le16(h + pe + 6);
        optsz = inno_le16(h + pe + 20);
        optoff = pe + 24;
        if (optoff + optsz > hn) {
            inno_fail(&e, "Unsupported PE header layout");
            goto done;
        }
        {
            uint16_t magic = inno_le16(h + optoff);
            uint32_t dd = optoff + (magic == 0x20B ? 112 : 96);
            if (dd + 3 * 8 <= optoff + optsz) {
                rsrc_rva = inno_le32(h + dd + 2 * 8);
            }
        }
        secoff = optoff + optsz;
        if (secoff + nsec * 40 > hn) {
            nsec = (uint32_t)((hn - secoff) / 40);
        }
#define INNO_RVA2OFF(rva, outp)                                                                       \
    do {                                                                                              \
        uint32_t k_;                                                                                  \
        *(outp) = 0;                                                                                  \
        for (k_ = 0; k_ < nsec; k_++) {                                                               \
            const uint8_t* sh_ = h + secoff + k_ * 40;                                                \
            uint32_t va_ = inno_le32(sh_ + 12), vs_ = inno_le32(sh_ + 8), rs_ = inno_le32(sh_ + 16); \
            if (vs_ < rs_) {                                                                          \
                vs_ = rs_;                                                                            \
            }                                                                                         \
            if ((rva) >= va_ && (rva) < va_ + vs_) {                                                  \
                *(outp) = (rva) - va_ + inno_le32(sh_ + 20);                                          \
                break;                                                                                \
            }                                                                                         \
        }                                                                                             \
    } while (0)
        if (rsrc_rva) {
            INNO_RVA2OFF(rsrc_rva, &rsrc_off);
        }
        if (rsrc_off) {
            /* resource tree: type RT_RCDATA (10) -> name 11111 -> first language */
            static const uint32_t want[2] = { 10, 11111 };
            uint32_t dir_off = 0, lvl;
            for (lvl = 0; lvl < 3; lvl++) {
                uint8_t d[16], ent[8];
                uint32_t nent, k, hit = 0;
                int got = 0;
                if (INNO_FSEEK(f, (uint64_t)rsrc_off + dir_off) != 0 || fread(d, 1, 16, f) != 16) {
                    break;
                }
                nent = (uint32_t)inno_le16(d + 12) + inno_le16(d + 14);
                for (k = 0; k < nent && k < 4096; k++) {
                    if (fread(ent, 1, 8, f) != 8) {
                        break;
                    }
                    if (lvl == 2 || (!(inno_le32(ent) & 0x80000000u) && inno_le32(ent) == want[lvl])) {
                        hit = inno_le32(ent + 4);
                        got = 1;
                        break;
                    }
                }
                if (!got) {
                    break;
                }
                if (lvl < 2) {
                    if (!(hit & 0x80000000u)) {
                        break;
                    }
                    dir_off = hit & 0x7FFFFFFFu;
                } else {
                    uint8_t de[16];
                    if ((hit & 0x80000000u) || INNO_FSEEK(f, (uint64_t)rsrc_off + hit) != 0
                        || fread(de, 1, 16, f) != 16) {
                        break;
                    }
                    INNO_RVA2OFF(inno_le32(de), &table_off);
                    found = table_off != 0;
                }
            }
        }
#undef INNO_RVA2OFF
        if (!found && inno_le32(h + 0x30) == 0x6F6E6E49u /* "Inno" */ && inno_le32(h + 0x34) == ~inno_le32(h + 0x38)) {
            table_off = inno_le32(h + 0x34); /* pre-5.1.5 layout */
            found = 1;
        }
        if (!found) {
            inno_fail(&e, "This .exe is not an Inno Setup (GOG) installer");
            goto done;
        }
        {
            static const uint8_t magic_a[12] = { 'r', 'D', 'l', 'P', 't', 'S', 0xcd, 0xe6, 0xd7, '{', 0x0b, '*' };
            static const uint8_t magic_b[12] = { 'n', 'S', '5', 'W', '7', 'd', 'T', 0x83, 0xaa, 0x1b, 0x0f, 'j' };
            uint8_t t[44];
            if (INNO_FSEEK(f, table_off) != 0 || fread(t, 1, 44, f) != 44) {
                inno_fail(&e, "Could not read Inno Setup loader table");
                goto done;
            }
            if (memcmp(t, magic_a, 12) != 0 && memcmp(t, magic_b, 12) != 0) {
                inno_fail(&e, "Unsupported Inno Setup loader (only Inno Setup 5.1.5+ installers are supported)");
                goto done;
            }
            /* magic, revision, -, exe offset, exe size, exe crc, header offset, data offset, crc32 */
            if (inno_crc32(0, t, 40) != inno_le32(t + 40)) {
                inno_fail(&e, "Inno Setup loader table checksum mismatch (file corrupt)");
                goto done;
            }
            hdr_off = inno_le32(t + 32);
            data_off = inno_le32(t + 36);
        }
    }

    /* --- 2. Setup data version --- */
    {
        unsigned a, b, c;
        char* paren;
        if (INNO_FSEEK(f, hdr_off) != 0 || fread(verstr, 1, 64, f) != 64) {
            inno_fail(&e, "Could not read installer header");
            goto done;
        }
        verstr[64] = '\0';
        if (strncmp(verstr, "Inno Setup Setup Data (", 23) != 0 || sscanf(verstr + 23, "%u.%u.%u", &a, &b, &c) != 3) {
            inno_fail(&e, "Unrecognised Inno Setup data version");
            goto done;
        }
        ver = INNO_VER(a, b, c);
        paren = strchr(verstr + 23, ')');
        unicode = paren && (strncmp(paren, ") (u)", 5) == 0 || strncmp(paren, ") (U)", 5) == 0);
        if (ver == INNO_VER(5, 5, 8)) {
            ver = INNO_VER(5, 5, 7); /* unofficial 5.5.8 uses the 5.5.7 format */
        }
        if (ver < INNO_VER(5, 2, 5) || ver >= INNO_VER(6, 0, 0)) {
            inno_fail(&e, "Unsupported Inno Setup version %u.%u.%u (supported: 5.2.5 - 5.6.x)", a, b, c);
            goto done;
        }
    }

    args = (char(*)[INNO_PATH_MAX])malloc(3 * INNO_PATH_MAX);
    if (!args) {
        inno_fail(&e, "Out of memory");
        goto done;
    }

    /* --- 3. Header blocks: (1) header + entries, (2) data entries --- */
    {
        uint64_t block_at = (uint64_t)hdr_off + 64;
        InnoBlockIn* blk = (InnoBlockIn*)calloc(1, sizeof(InnoBlockIn));
        int pass;
        if (!blk) {
            inno_fail(&e, "Out of memory");
            goto done;
        }
        for (pass = 0; pass < 2 && !e.failed; pass++) {
            uint8_t bh[9];
            uint32_t stored;
            InnoLzma* lz = NULL;
            InnoParse p;
            if (INNO_FSEEK(f, block_at) != 0 || fread(bh, 1, 9, f) != 9) {
                inno_fail(&e, "Could not read installer header block");
                break;
            }
            if (inno_crc32(0, bh + 4, 5) != inno_le32(bh)) {
                inno_fail(&e, "Installer header block CRC32 mismatch (file corrupt)");
                break;
            }
            stored = inno_le32(bh + 4);
            memset(blk, 0, sizeof(*blk));
            blk->base.read = inno_block_read;
            blk->e = &e;
            blk->f = f;
            blk->left = stored;
            memset(&p, 0, sizeof(p));
            p.e = &e;
            p.ver = ver;
            p.unicode = unicode;
            p.in = &blk->base;
            if (bh[8]) {
                lz = inno_lz_open(&blk->base, &e, 0);
                if (!lz) {
                    break;
                }
                p.in = &lz->base;
            }

            if (pass == 0) {
                /* galaxy multi-part state */
                int g_out = -1, g_active = 0;
                uint64_t g_offset = 0, g_left = 0;
                uint32_t k;
                inno_p_header(&p, counts, &slices_per_disk, &compression, &base_filename);
                inno_p_skip_entries(&p, counts);
                ndata = counts[8];
                for (k = 0; k < counts[7] && !e.failed; k++) {
                    char *dst, *after, *before;
                    uint32_t loc;
                    int na, nb;
                    inno_p_skip_str(&p, 1); /* source */
                    dst = inno_p_str(&p);
                    inno_p_skip_str(&p, 2 + 4); /* font, assembly, components, tasks, languages, check */
                    after = inno_p_str(&p);
                    before = inno_p_str(&p);
                    inno_p_skip(&p, INNO_WINVER_SIZE);
                    loc = inno_p_u32(&p);
                    inno_p_skip(&p, 4 + 8 + 2); /* attributes, external size, permission */
                    inno_p_skip_flags(&p, 32);
                    inno_p_skip(&p, 1); /* file type */
                    if (!e.failed && loc != 0xFFFFFFFFu && loc >= ndata) {
                        inno_fail(&e, "Installer header corrupt (file location %u >= %u)", (unsigned)loc,
                            (unsigned)ndata);
                    }
                    if (e.failed) {
                        free(dst);
                        free(after);
                        free(before);
                        break;
                    }
                    /* GOG Galaxy: before_install('<md5>', '<real name>', <parts>) starts a file,
                     * after_install('<md5>', <deflated size>, <size>) describes each part. */
                    nb = inno_parse_call(before, "before_install", args, 3);
                    if (nb < 0) {
                        nb = inno_parse_call(before, "before_install_dependency", args, 3);
                    }
                    if (nb >= 0) {
                        char* rel = nb >= 2 ? inno_safe_relpath("", args[1]) : NULL;
                        g_active = 1;
                        g_offset = 0;
                        g_left = nb >= 3 ? strtoull(args[2], NULL, 10) : 1;
                        if (g_left == 0) {
                            g_left = 1;
                        }
                        g_out = -1;
                        if (!rel) {
                            rel = inno_dest_relpath(dst);
                        }
                        if (rel && (!opt->want || opt->want(opt->want_user, rel))) {
                            g_out = inno_plan_out(&plan, &e, rel);
                        } else {
                            free(rel);
                        }
                    }
                    na = inno_parse_call(after, "after_install", args, 3);
                    if (na < 0) {
                        na = inno_parse_call(after, "after_install_dependency", args, 3);
                    }
                    if (na >= 0) {
                        if (g_active && g_left > 0 && na >= 3 && loc != 0xFFFFFFFFu) {
                            uint64_t usize = strtoull(args[2], NULL, 10);
                            if (g_out >= 0) {
                                inno_plan_target(&plan, &e, g_out, g_offset, usize, 1, loc);
                            }
                            g_offset += usize;
                            if (--g_left == 0) {
                                g_active = 0;
                            }
                        }
                    } else if (nb >= 0) {
                        /* galaxy start without part info: plain file under its real name */
                        g_active = 0;
                        if (g_out >= 0 && loc != 0xFFFFFFFFu) {
                            inno_plan_target(&plan, &e, g_out, 0, 0, 0, loc);
                        }
                    } else {
                        char* rel;
                        g_active = 0;
                        rel = loc != 0xFFFFFFFFu ? inno_dest_relpath(dst) : NULL;
                        if (rel && (!opt->want || opt->want(opt->want_user, rel))) {
                            int o = inno_plan_out(&plan, &e, rel);
                            if (o >= 0) {
                                inno_plan_target(&plan, &e, o, 0, 0, 0, loc);
                            }
                        } else {
                            free(rel);
                        }
                    }
                    free(dst);
                    free(after);
                    free(before);
                }
            } else {
                uint32_t k;
                data = (InnoDataEnt*)calloc(ndata ? ndata : 1, sizeof(InnoDataEnt));
                if (!data) {
                    inno_fail(&e, "Out of memory");
                }
                for (k = 0; k < ndata && !e.failed; k++) {
                    InnoDataEnt* d = &data[k];
                    d->first_slice = inno_p_u32(&p);
                    d->last_slice = inno_p_u32(&p);
                    d->chunk_offset = inno_p_u32(&p);
                    d->file_offset = inno_p_u64(&p);
                    d->file_size = inno_p_u64(&p);
                    d->chunk_size = inno_p_u64(&p);
                    if (!e.failed) {
                        inno_read_full(p.in, &e, d->sum, ver >= INNO_VER(5, 3, 9) ? 20 : 16);
                    }
                    inno_p_skip(&p, 8 + 8); /* filetime, file version */
                    d->flags = (uint32_t)inno_p_flags(&p, ver >= INNO_VER(5, 5, 7) ? 11 : 9);
                    d->first_target = -1;
                }
            }
            inno_lz_close(lz);
            block_at += 9 + (uint64_t)stored;
        }
        free(blk);
        if (e.failed) {
            goto done;
        }
    }

    /* --- 4. Link targets to data entries, order data entries by position --- */
    for (i = plan.ntg - 1; i >= 0; i--) {
        uint32_t loc = (uint32_t)plan.tg[i].next;
        plan.tg[i].next = data[loc].first_target;
        data[loc].first_target = i;
    }
    order = (int*)malloc((ndata ? ndata : 1) * sizeof(int));
    if (!order) {
        inno_fail(&e, "Out of memory");
        goto done;
    }
    for (i = 0; i < (int)ndata; i++) {
        if (data[i].first_target >= 0) {
            int t, zl = plan.tg[data[i].first_target].zlib;
            if (data[i].flags & INNO_DF_ENCRYPTED) {
                inno_fail(&e, "Encrypted (password protected) installers are not supported");
                goto done;
            }
            for (t = data[i].first_target; t >= 0; t = plan.tg[t].next) {
                if (plan.tg[t].zlib != zl) {
                    inno_fail(&e, "Unsupported installer layout (mixed GOG file parts)");
                    goto done;
                }
            }
            order[norder++] = i;
        }
    }
    if (norder == 0) {
        inno_fail(&e, "The installer contains none of the expected game files");
        goto done;
    }
    inno_sort_data = data;
    qsort(order, (size_t)norder, sizeof(int), inno_qsort_cmp);
    for (i = 0; i < norder; i++) {
        const InnoDataEnt* d = &data[order[i]];
        if (i == 0 || d->chunk_offset != data[order[i - 1]].chunk_offset
            || d->first_slice != data[order[i - 1]].first_slice) {
            prog.total += d->chunk_size + 4;
        }
    }

    /* --- 5. Create (truncate) all output files --- */
    for (i = 0; i < plan.nouts && !e.failed; i++) {
        char path[INNO_PATH_MAX];
        char* slash;
        FILE* o;
        snprintf(path, sizeof(path), "%s/%s", opt->out_dir, plan.outs[i].rel);
        slash = strrchr(path, '/');
        if (slash) {
            *slash = '\0';
            if (inno_mkdirs(path) != 0) {
                inno_fail(&e, "Could not create directory %s", path);
                break;
            }
            *slash = '/';
        }
        o = fopen(path, "wb");
        if (!o) {
            inno_fail(&e, "Could not write %s", path);
            break;
        }
        fclose(o);
        opt->files_written++;
    }
    if (e.failed) {
        goto done;
    }

    /* --- 6. Decompress chunks and write file data --- */
    raw = (InnoRawIn*)calloc(1, sizeof(InnoRawIn));
    zi = (InnoInflate*)malloc(sizeof(InnoInflate));
    cf = (InnoCallFilter*)malloc(sizeof(InnoCallFilter));
    iobuf = (uint8_t*)malloc(iobuf_size);
    if (!raw || !zi || !cf || !iobuf) {
        inno_fail(&e, "Out of memory");
        goto done;
    }
    raw->base.read = inno_raw_read;
    raw->e = &e;
    raw->multi = data_off == 0;
    raw->slices_per_disk = slices_per_disk ? slices_per_disk : 1;
    if (!raw->multi) {
        raw->f = f;
    } else {
        const char* slash1 = strrchr(opt->installer, '/');
        const char* slash2 = strrchr(opt->installer, '\\');
        const char* name = slash1 > slash2 ? slash1 : slash2;
        char* dot;
        if (name) {
            snprintf(raw->dir, sizeof(raw->dir), "%.*s", (int)(name - opt->installer), opt->installer);
            name++;
        } else {
            snprintf(raw->dir, sizeof(raw->dir), ".");
            name = opt->installer;
        }
        snprintf(raw->base1, sizeof(raw->base1), "%s", name);
        dot = strrchr(raw->base1, '.');
        if (dot) {
            *dot = '\0';
        }
        snprintf(raw->base2, sizeof(raw->base2), "%s", base_filename ? base_filename : "");
    }
    prog.opt = opt;
    prog.raw = raw;
    inno_progress(&prog, 1);

    {
        int ci = 0;
        while (ci < norder && !e.failed) {
            const InnoDataEnt* c0 = &data[order[ci]];
            int cj = ci, k;
            InnoIn* cs = NULL;
            InnoLzma* lz = NULL;
            uint64_t pos = 0;
            uint8_t magic[4];
            unsigned comp = (c0->flags & INNO_DF_COMPRESSED) ? compression : 0;

            while (cj < norder && data[order[cj]].chunk_offset == c0->chunk_offset
                && data[order[cj]].first_slice == c0->first_slice) {
                cj++;
            }
            raw->consumed = 0;
            raw->limit = 4;
            if (inno_raw_seek(raw, c0->first_slice, c0->chunk_offset, data_off, file_size) != 0
                || inno_read_full(&raw->base, &e, magic, 4) != 0) {
                break;
            }
            if (memcmp(magic, "zlb\x1a", 4) != 0) {
                inno_fail(&e, "Bad chunk signature in installer data (file corrupt)");
                break;
            }
            raw->limit = c0->chunk_size;
            if (comp == 0) {
                cs = &raw->base;
            } else if (comp == 3 || comp == 4) {
                lz = inno_lz_open(&raw->base, &e, comp == 4);
                if (!lz) {
                    break;
                }
                cs = &lz->base;
            } else {
                inno_fail(&e,
                    "Unsupported installer compression (%s); install the game with GOG and select the installed "
                    "folder instead",
                    comp == 1 ? "zlib" : (comp == 2 ? "bzip2" : "unknown"));
                break;
            }

            for (k = ci; k < cj && !e.failed; k++) {
                const InnoDataEnt* d = &data[order[k]];
                FILE* out;
                uint64_t written = 0;
                int t, zl = plan.tg[d->first_target].zlib;
                InnoLimitIn lim;
                InnoHashIn hash;
                InnoIn* fs;
                uint8_t digest[20];

                if (d->file_offset < pos) {
                    inno_fail(&e, "Overlapping file data in installer (unsupported layout)");
                    break;
                }
                while (pos < d->file_offset && !e.failed) {
                    uint64_t take = d->file_offset - pos;
                    if (take > iobuf_size) {
                        take = iobuf_size;
                    }
                    if (inno_read_full(cs, &e, iobuf, (size_t)take) != 0) {
                        break;
                    }
                    pos += take;
                    inno_progress(&prog, 0);
                }
                if (e.failed) {
                    break;
                }
                {
                    /* data goes to the first target; duplicates are copied afterwards */
                    char path[INNO_PATH_MAX];
                    t = d->first_target;
                    snprintf(path, sizeof(path), "%s/%s", opt->out_dir, plan.outs[plan.tg[t].out].rel);
                    out = fopen(path, "r+b");
                    if (!out) {
                        inno_fail(&e, "Could not write %s", path);
                        break;
                    }
                    if (INNO_FSEEK(out, plan.tg[t].offset) != 0) {
                        fclose(out);
                        inno_fail(&e, "Seek failed in %s", path);
                        break;
                    }
                }

                /* stored data -> [x86 filter] -> checksum -> [inflate] -> outputs */
                lim.base.read = inno_limit_read;
                lim.src = cs;
                lim.left = d->file_size;
                fs = &lim.base;
                if (!zl && (d->flags & INNO_DF_CALL_OPT)) {
                    memset(cf, 0, sizeof(*cf));
                    cf->base.read = inno_cf_read;
                    cf->src = fs;
                    cf->flip_high_byte = ver >= INNO_VER(5, 3, 9);
                    fs = &cf->base;
                }
                hash.base.read = inno_hash_read;
                hash.src = fs;
                hash.use_sha1 = ver >= INNO_VER(5, 3, 9);
                inno_sha1_init(&hash.sha);
                inno_md5_init(&hash.md5);
                fs = &hash.base;
                if (zl) {
                    inno_zi_init(zi, fs, &e);
                    fs = &zi->base;
                }
                while (!e.failed) {
                    size_t got = fs->read(fs, iobuf, iobuf_size);
                    if (got == 0) {
                        break;
                    }
                    if (fwrite(iobuf, 1, got, out) != got) {
                        inno_fail(&e, "Write failed (disk full?)");
                        break;
                    }
                    written += got;
                    inno_progress(&prog, 0);
                }
                if (fclose(out) != 0) {
                    inno_fail(&e, "Write failed (disk full?)");
                }
                if (e.failed) {
                    break;
                }
                if (zl && zi->state != 5) {
                    inno_fail(&e, "Truncated GOG file part (installer corrupt)");
                    break;
                }
                /* consume any trailing stored bytes so the checksum covers the whole entry */
                while (lim.left > 0 && !e.failed) {
                    if (hash.base.read(&hash.base, iobuf, iobuf_size) == 0) {
                        inno_fail(&e, "Unexpected end of compressed data (installer corrupt)");
                    }
                }
                if (e.failed) {
                    break;
                }
                if (zl && written != plan.tg[d->first_target].usize) {
                    inno_fail(&e, "Size mismatch for %s (installer corrupt)", plan.outs[plan.tg[d->first_target].out].rel);
                    break;
                }
                pos += d->file_size;
                if (hash.use_sha1) {
                    inno_sha1_final(&hash.sha, digest);
                } else {
                    inno_md5_final(&hash.md5, digest);
                }
                if (memcmp(digest, d->sum, hash.use_sha1 ? 20 : 16) != 0) {
                    inno_fail(&e, "Checksum mismatch for %s (installer corrupt)", plan.outs[plan.tg[d->first_target].out].rel);
                    break;
                }
                /* copy the verified data to every other target of this data entry */
                for (t = plan.tg[d->first_target].next; t >= 0 && !e.failed; t = plan.tg[t].next) {
                    inno_copy_range(&e, opt->out_dir, &plan, d->first_target, t, written, iobuf, iobuf_size);
                }
            }
            inno_lz_close(lz);
            prog.done_base += c0->chunk_size + 4;
            raw->consumed = 0;
            inno_progress(&prog, 1);
            ci = cj;
        }
    }

done:
    if (raw) {
        if (raw->own && raw->f) {
            fclose(raw->f);
        }
        free(raw);
    }
    free(zi);
    free(cf);
    free(iobuf);
    free(order);
    free(data);
    free(args);
    for (i = 0; i < plan.nouts; i++) {
        free(plan.outs[i].rel);
    }
    free(plan.outs);
    free(plan.tg);
    free(base_filename);
    if (f) {
        fclose(f);
    }
    if (e.failed) {
        snprintf(err, err_size, "%s", e.msg);
        return -1;
    }
    return 0;
}

#endif /* INNO_EXTRACT_H */
