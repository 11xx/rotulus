#define _GNU_SOURCE
#include "assets.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <archive.h>
#include <archive_entry.h>

#include "provider_client.h"
#include "serve.h"
#include "wire.h"

#ifndef PPOCR_CURL
#define PPOCR_CURL "/usr/bin/curl"
#endif
typedef struct asset {
    const char *url;
    int bytes;
    const char *hash;
    const char *license;
} asset;

enum { RUNTIME, DET_TINY, DET_SMALL, REC_TINY, REC_SMALL, KOREAN, CYRILLIC, GREEK };
static const asset sources[] = {
    [RUNTIME] =
        {
            .url =
                "https://github.com/microsoft/onnxruntime/releases/download/v1.22.0/onnxruntime-linux-x64-1.22.0.tgz",
            .bytes = 7798730,
            .hash = "8344d55f93d5bc5021ce342db50f62079daf39aaafb5d311a451846228be49b3",
            .license = "MIT",
        },
    [DET_TINY] =
        {
            .url = "https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv6/det/"
                   "PP-OCRv6_det_tiny.onnx",
            .bytes = 1829618,
            .hash = "f42c0fbd294d95eac1a550e131b277dac97462c8025fa4b6c3cec1b7894bd3d5",
            .license = "Apache-2.0",
        },
    [DET_SMALL] =
        {
            .url = "https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv6/det/"
                   "PP-OCRv6_det_small.onnx",
            .bytes = 9929594,
            .hash = "090f04abcd9d9a7498bc4ebf677e4cb9bdce1fe4197ddb7e529f1ef44e1ff94f",
            .license = "Apache-2.0",
        },
    [REC_TINY] =
        {
            .url = "https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv6/rec/"
                   "PP-OCRv6_rec_tiny.onnx",
            .bytes = 4489813,
            .hash = "e16e242de5937ad92609223f19bc2aff3727ee40b095f996907c24749bad251b",
            .license = "Apache-2.0",
        },
    [REC_SMALL] =
        {
            .url = "https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv6/rec/"
                   "PP-OCRv6_rec_small.onnx",
            .bytes = 21234383,
            .hash = "6f327246b50388f3c176ae304bd95767ea6dc0c9ae92153ef8cbe210b3c14884",
            .license = "Apache-2.0",
        },
    [KOREAN] =
        {
            .url = "https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv5/rec/"
                   "korean_PP-OCRv5_rec_mobile.onnx",
            .bytes = 13488748,
            .hash = "cd6e2ea50f6943ca7271eb8c56a877a5a90720b7047fe9c41a2e541a25773c9b",
            .license = "Apache-2.0",
        },
    [CYRILLIC] =
        {
            .url = "https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv5/rec/"
                   "cyrillic_PP-OCRv5_rec_mobile.onnx",
            .bytes = 8074092,
            .hash = "90f761b4bfcce0c8c561c0cb5c887b0971d3ec01c32164bdf7374a35b0982711",
            .license = "Apache-2.0",
        },
    [GREEK] =
        {
            .url = "https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv5/rec/"
                   "el_PP-OCRv5_rec_mobile.onnx",
            .bytes = 7832350,
            .hash = "b4368bccd557123c702b7549fee6cd1e94b581337d1c9b65310f109131542b7f",
            .license = "Apache-2.0",
        },
};

static const char runtime_hash[] = "3da6146e14e7b8aaec625dde11d6114c7457c87a5f93d744897da8781e35c673";
#define LATIN                                                                                                          \
    "zh zh-Hans zh-Hant en af az bs ca cs cy da de es et eu fi fr ga gl hr hu id is it ku-Latn la lb lt lv mi ms mt "  \
    "nl no oc pl pt qu rm ro sr-Latn sk sl sq sv sw tl tr uz-Latn vi"
typedef struct pack {
    const char *variant, *languages;
    int det, rec;
} pack;

/* The first one for a language is the one that people are pointed to: small makes far fewer mistakes than tiny. */
static const pack packs[] = {
    {.variant = "small", .languages = LATIN " ja", .det = DET_SMALL, .rec = REC_SMALL},
    {.variant = "tiny", .languages = LATIN, .det = DET_TINY, .rec = REC_TINY},
    {.variant = "korean", .languages = "ko en", .det = DET_TINY, .rec = KOREAN},
    {.variant = "cyrillic",
     .languages = "ru be uk sr-Cyrl bg mn-Cyrl ab ady kbd av dar inh ce lbe lez tab kk ky tg mk tt cv ba mhr udm kv os "
                  "bua xal tyv sah kaa en",
     .det = DET_TINY,
     .rec = CYRILLIC},
    {.variant = "greek", .languages = "el en", .det = DET_TINY, .rec = GREEK},
};

static const pack *lookup(json_t *offer) {
    for (size_t i = 0; i < sizeof packs / sizeof *packs; i++) {
        if (!strcmp(wire_string(offer, "variant"), packs[i].variant)) {
            return &packs[i];
        }
    }
    return NULL;
}

json_t *ocr_manifest(const char *path) {
    json_t *offers = json_array();
    for (size_t i = 0; i < sizeof packs / sizeof *packs; i++) {
        const pack *p = &packs[i];
        json_t *langs = json_array();
        char *copy = strdup(p->languages), *cursor = copy, *lang;
        while ((lang = strsep(&cursor, " "))) {
            json_array_append_new(langs, json_string(lang));
        }
        free(copy);
        json_array_append_new(offers, json_pack("{s:s,s:s,s:s,s:s,s:[s],s:o,s:[s,s],s:i,s:s}", "method", PROVIDER_TEXT,
                                                "variant", p->variant, "network", "none", "billing", "free", "inputs",
                                                "image/png", "languages", langs, "features", "line-polygons", "scores",
                                                "download_bytes",
                                                sources[RUNTIME].bytes + sources[p->det].bytes + sources[p->rec].bytes,
                                                "license", "Apache-2.0 AND MIT"));
    }
    return json_pack("{s:s,s:s,s:s,s:[s],s:o}", "schema", "provider/1", "id", "ppocr", "name", "PP-OCR", "argv", path,
                     "offers", offers);
}

static bool directory(char *dir, bool create) {
    const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    bool use = data && *data;
    if (!use && !home) {
        return false;
    }
    int n = snprintf(dir, PATH_MAX, "%s%s/rotulus/text", use ? data : home, use ? "" : "/.local/share");
    if (n <= 0 || n >= PATH_MAX || *dir != '/') {
        return false;
    }
    for (char *p = dir + 1;; p++) {
        if (*p && *p != '/') {
            continue;
        }
        char save = *p;
        *p = 0;
        if (create && mkdir(dir, 0700) && errno != EEXIST) {
            return false;
        }
        struct stat st;
        if (lstat(dir, &st) || !S_ISDIR(st.st_mode) ||
            ((size_t)(p - dir) >= strlen(use ? data : home) && wire_writable_by_others(&st)) ||
            (st.st_uid != getuid() && st.st_uid != 0)) {
            return false;
        }
        *p = save;
        if (!save) {
            return true;
        }
    }
}

static bool join(char *path, const char *dir, const char *name) {
    int n = snprintf(path, PATH_MAX, "%s/%s", dir, name);
    return n > 0 && n < PATH_MAX;
}

static bool intact(const char *path, int bytes, struct stat *st) {
    return !lstat(path, st) && S_ISREG(st->st_mode) && st->st_size == bytes && !wire_writable_by_others(st) &&
           (st->st_uid == getuid() || !st->st_uid);
}

static bool verified(const char *path, int bytes, const char *hash) {
    struct stat st;
    char digest[65];
    return intact(path, bytes, &st) && wire_hash(path, digest) && !strcmp(digest, hash);
}

/*
 * A file whose hash matched is trusted until its inode, size or times change. The kernel sets the change time on every
 * write and no program can choose it, so a note of these numbers beside the file replaces reading it again.
 */
static bool trusted(const char *path, int bytes, const char *hash) {
    struct stat st, note;
    char mark[160], held[160] = "", name[PATH_MAX], fresh[PATH_MAX];
    int n = snprintf(name, sizeof name, "%s.ok", path);
    if (n <= 0 || n >= PATH_MAX || !intact(path, bytes, &st)) {
        return false;
    }
    n = snprintf(mark, sizeof mark, "%ju %ju %jd %jd.%09ld %jd.%09ld\n", (uintmax_t)st.st_dev, (uintmax_t)st.st_ino,
                 (intmax_t)st.st_size, (intmax_t)st.st_mtim.tv_sec, st.st_mtim.tv_nsec, (intmax_t)st.st_ctim.tv_sec,
                 st.st_ctim.tv_nsec);
    int fd = open(name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd >= 0) {
        bool own = !fstat(fd, &note) && S_ISREG(note.st_mode) && !wire_writable_by_others(&note) &&
                   (note.st_uid == getuid() || !note.st_uid) && read(fd, held, sizeof held - 1) == n;
        close(fd);
        if (own && !strcmp(mark, held)) {
            return true;
        }
    }
    if (!verified(path, bytes, hash)) {
        return false;
    }
    /* A write in the same clock tick as this check would keep the same times, so a new file is not noted yet. */
    if (time(NULL) - st.st_ctim.tv_sec > 2 && snprintf(fresh, sizeof fresh, "%s.XXXXXX", name) < PATH_MAX &&
        (fd = mkostemp(fresh, O_CLOEXEC)) >= 0) {
        bool ok = write(fd, mark, (size_t)n) == n;
        if (close(fd) || !ok || rename(fresh, name)) {
            unlink(fresh);
        }
    }
    return true;
}

static void progress(const asset *a, int done) {
    ocr_emit(
        json_pack("{s:s,s:i,s:i,s:s}", "stage", "download", "done", done, "total", a->bytes, "license", a->license));
}

static bool download(const asset *a, const char *path) {
    int fd[2];
    if (pipe2(fd, O_CLOEXEC)) {
        return false;
    }
    pid_t child = fork();
    if (!child) {
        if (dup2(fd[1], 1) < 0) {
            _exit(126);
        }
        execl(PPOCR_CURL, PPOCR_CURL, "-q", "--proto", "=https", "--proto-redir", "=https", "-fsSL",
              "--connect-timeout", "20", "--max-time", "600", a->url, (char *)NULL);
        _exit(127);
    }
    close(fd[1]);
    FILE *file = child > 0 ? fopen(path, "wbx") : NULL;
    int done = 0, reported = 0;
    progress(a, 0);
    bool ok = file != NULL;
    while (ok) {
        char block[65536];
        ssize_t got = read(fd[0], block, sizeof block);
        if (got <= 0) {
            ok = got == 0;
            break;
        }
        ok = got <= a->bytes - done && fwrite(block, 1, (size_t)got, file) == (size_t)got;
        if (ok) {
            done += (int)got;
        }
        if (done - reported >= 262144 || done == a->bytes) {
            progress(a, done);
            reported = done;
        }
    }
    close(fd[0]);
    if (file && fclose(file)) {
        ok = false;
    }
    int status;
    if (child <= 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status)) {
        return false;
    }
    return ok && verified(path, a->bytes, a->hash);
}

static bool extract(const char *archive, const char *dst) {
    struct archive *a = archive_read_new();
    if (!a) {
        return false;
    }
    archive_read_support_filter_gzip(a);
    archive_read_support_format_tar(a);
    bool ok = false;
    struct archive_entry *entry;
    if (archive_read_open_filename(a, archive, 65536) == ARCHIVE_OK) {
        while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
            if (strcmp(archive_entry_pathname(entry), "onnxruntime-linux-x64-1.22.0/lib/libonnxruntime.so.1.22.0")) {
                continue;
            }
            int fd = open(dst, O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (fd >= 0) {
                ok = archive_read_data_into_fd(a, fd) == ARCHIVE_OK;
                if (close(fd)) {
                    ok = false;
                }
            }
            break;
        }
    }
    archive_read_free(a);
    return ok && verified(dst, 21042416, runtime_hash);
}

static bool ensure(const char *dir, int index, char *path, bool enable) {
    const asset *a = &sources[index];
    bool runtime = index == RUNTIME;
    const char *hash = runtime ? runtime_hash : a->hash;
    if (!join(path, dir, hash)) {
        return false;
    }
    if (trusted(path, runtime ? 21042416 : a->bytes, hash)) {
        return true;
    }
    if (!enable) {
        return false;
    }
    char part[PATH_MAX], lib[PATH_MAX];
    if (!join(part, dir, ".download") || !join(lib, dir, ".runtime")) {
        return false;
    }
    unlink(part);
    unlink(lib);
    bool ok = download(a, part) && (!runtime || extract(part, lib)) && !rename(runtime ? lib : part, path);
    unlink(part);
    unlink(lib);
    return ok;
}

static bool resolve(const char *dir, const pack *p, bool enable, pp_files *f) {
    return p && ensure(dir, RUNTIME, f->runtime, enable) && ensure(dir, p->det, f->detection, enable) &&
           ensure(dir, p->rec, f->recognition, enable);
}

bool pp_assets(json_t *offer, pp_files *f) {
    char dir[PATH_MAX];
    return directory(dir, false) && resolve(dir, lookup(offer), false, f);
}

json_t *ocr_status(json_t *offer, bool enable) {
#if !defined(__linux__) || !defined(__x86_64__)
    return json_pack("{s:s,s:s}", "state", "unavailable", "reason", "requires-linux-x86_64");
#endif
    char dir[PATH_MAX], path[PATH_MAX];
    pp_files files;
    int lock = -1;
    if (enable) {
        umask(077);
        if (!directory(dir, true) || !join(path, dir, ".lock") ||
            (lock = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)) < 0) {
            return json_pack("{s:s,s:s}", "state", "unavailable", "reason", "storage");
        }
        if (flock(lock, LOCK_EX | LOCK_NB)) {
            close(lock);
            return json_pack("{s:s,s:s}", "state", "unavailable", "reason", "busy");
        }
    }
    bool ok = enable ? resolve(dir, lookup(offer), true, &files) : pp_assets(offer, &files);
    if (lock >= 0) {
        close(lock);
    }
    if (ok) {
        return json_pack("{s:s}", "state", "ready");
    }
    return json_pack("{s:s,s:s}", "state", "not-enabled", "reason",
                     enable ? "download-or-integrity" : "missing-or-damaged");
}
