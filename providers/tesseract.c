#define _GNU_SOURCE
#include "serve.h"

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <png.h>

#include "provider_client.h"
#include "wire.h"

#ifndef TESSERACT
#define TESSERACT "/usr/bin/tesseract"
#endif

/* A long page is read in pieces, at most PIECE rows and a MARGIN each and several at a time. */
enum { PIECE = 3000, SEARCH = 1000, MARGIN = 48, READERS = 8, FAINT = 24 };

typedef struct piece {
    pid_t pid;
    int out;
    int top, rows; /* The rows of the page that the program sees. */
    int from, to; /* Lines whose middle is here belong to this piece. */
} piece;

static json_t *packs;

/* IN is a picture for standard input, or -1 to give the program PATH. */
static bool start(piece *p, const char *path, int in, const char *languages) {
    p->out = memfd_create("text", MFD_CLOEXEC);
    p->pid = p->out < 0 ? -1 : fork();
    if (p->pid == 0) {
        int quiet = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (dup2(in < 0 ? quiet : in, 0) < 0 || dup2(p->out, 1) < 0 || dup2(quiet, 2) < 0 ||
            setenv("OMP_THREAD_LIMIT", "1", 1)) {
            _exit(126);
        }
        if (languages) {
            execl(TESSERACT, TESSERACT, in < 0 ? path : "-", "stdout", "-l", languages, "tsv", (char *)NULL);
        } else {
            execl(TESSERACT, TESSERACT, "--list-langs", (char *)NULL);
        }
        _exit(127);
    }
    if (p->pid < 0 && p->out >= 0) {
        close(p->out);
    }
    return p->pid > 0;
}

/* Waits for the program and returns what it printed, or NULL if it failed. */
static FILE *finish(piece *p) {
    int status;
    bool ok = waitpid(p->pid, &status, 0) == p->pid && WIFEXITED(status) && !WEXITSTATUS(status) &&
              lseek(p->out, 0, SEEK_SET) == 0;
    p->pid = 0;
    FILE *stream = ok ? fdopen(p->out, "r") : NULL;
    if (!stream) {
        close(p->out);
    }
    return stream;
}

static const char *tag(const char *code) {
    static const struct {
        const char *code, *tag;
    } languages[] = {
        {"aar", "aa"}, {"abk", "ab"},           {"afr", "af"},           {"aka", "ak"},           {"amh", "am"},
        {"ara", "ar"}, {"arg", "an"},           {"asm", "as"},           {"ava", "av"},           {"ave", "ae"},
        {"aym", "ay"}, {"aze", "az"},           {"aze_cyrl", "az-Cyrl"}, {"bak", "ba"},           {"bam", "bm"},
        {"bel", "be"}, {"ben", "bn"},           {"bis", "bi"},           {"bod", "bo"},           {"bos", "bs"},
        {"bre", "br"}, {"bul", "bg"},           {"cat", "ca"},           {"ces", "cs"},           {"cha", "ch"},
        {"che", "ce"}, {"chi_sim", "zh-Hans"},  {"chi_tra", "zh-Hant"},  {"chu", "cu"},           {"chv", "cv"},
        {"cor", "kw"}, {"cos", "co"},           {"cre", "cr"},           {"cym", "cy"},           {"dan", "da"},
        {"deu", "de"}, {"div", "dv"},           {"dzo", "dz"},           {"ell", "el"},           {"eng", "en"},
        {"epo", "eo"}, {"est", "et"},           {"eus", "eu"},           {"ewe", "ee"},           {"fao", "fo"},
        {"fas", "fa"}, {"fij", "fj"},           {"fin", "fi"},           {"fra", "fr"},           {"fry", "fy"},
        {"ful", "ff"}, {"gla", "gd"},           {"gle", "ga"},           {"glg", "gl"},           {"glv", "gv"},
        {"grn", "gn"}, {"guj", "gu"},           {"hat", "ht"},           {"hau", "ha"},           {"heb", "he"},
        {"her", "hz"}, {"hin", "hi"},           {"hmo", "ho"},           {"hrv", "hr"},           {"hun", "hu"},
        {"hye", "hy"}, {"ibo", "ig"},           {"ido", "io"},           {"iii", "ii"},           {"iku", "iu"},
        {"ile", "ie"}, {"ina", "ia"},           {"ind", "id"},           {"ipk", "ik"},           {"isl", "is"},
        {"ita", "it"}, {"jav", "jv"},           {"jpn", "ja"},           {"kal", "kl"},           {"kan", "kn"},
        {"kas", "ks"}, {"kat", "ka"},           {"kau", "kr"},           {"kaz", "kk"},           {"khm", "km"},
        {"kik", "ki"}, {"kin", "rw"},           {"kir", "ky"},           {"kom", "kv"},           {"kon", "kg"},
        {"kor", "ko"}, {"kua", "kj"},           {"kur", "ku"},           {"lao", "lo"},           {"lat", "la"},
        {"lav", "lv"}, {"lim", "li"},           {"lin", "ln"},           {"lit", "lt"},           {"ltz", "lb"},
        {"lub", "lu"}, {"lug", "lg"},           {"mah", "mh"},           {"mal", "ml"},           {"mar", "mr"},
        {"mkd", "mk"}, {"mlg", "mg"},           {"mlt", "mt"},           {"mon", "mn"},           {"mri", "mi"},
        {"msa", "ms"}, {"mya", "my"},           {"nau", "na"},           {"nav", "nv"},           {"nbl", "nr"},
        {"nde", "nd"}, {"ndo", "ng"},           {"nep", "ne"},           {"nld", "nl"},           {"nno", "nn"},
        {"nob", "nb"}, {"nor", "no"},           {"nya", "ny"},           {"oci", "oc"},           {"oji", "oj"},
        {"ori", "or"}, {"orm", "om"},           {"oss", "os"},           {"pan", "pa"},           {"pli", "pi"},
        {"pol", "pl"}, {"por", "pt"},           {"pus", "ps"},           {"que", "qu"},           {"roh", "rm"},
        {"ron", "ro"}, {"run", "rn"},           {"rus", "ru"},           {"sag", "sg"},           {"san", "sa"},
        {"sin", "si"}, {"slk", "sk"},           {"slv", "sl"},           {"sme", "se"},           {"smo", "sm"},
        {"sna", "sn"}, {"snd", "sd"},           {"som", "so"},           {"sot", "st"},           {"spa", "es"},
        {"sqi", "sq"}, {"srd", "sc"},           {"srp", "sr"},           {"srp_latn", "sr-Latn"}, {"ssw", "ss"},
        {"sun", "su"}, {"swa", "sw"},           {"swe", "sv"},           {"tah", "ty"},           {"tam", "ta"},
        {"tat", "tt"}, {"tel", "te"},           {"tgk", "tg"},           {"tgl", "tl"},           {"tha", "th"},
        {"tir", "ti"}, {"ton", "to"},           {"tsn", "tn"},           {"tso", "ts"},           {"tuk", "tk"},
        {"tur", "tr"}, {"twi", "tw"},           {"uig", "ug"},           {"ukr", "uk"},           {"urd", "ur"},
        {"uzb", "uz"}, {"uzb_cyrl", "uz-Cyrl"}, {"ven", "ve"},           {"vie", "vi"},           {"vol", "vo"},
        {"wln", "wa"}, {"wol", "wo"},           {"xho", "xh"},           {"yid", "yi"},           {"yor", "yo"},
        {"zha", "za"}, {"zho", "zh"},           {"zul", "zu"},
    };
    for (size_t i = 0; i < sizeof languages / sizeof *languages; i++) {
        if (!strcmp(languages[i].code, code)) {
            return languages[i].tag;
        }
    }
    if (strlen(code) == 3 && strcmp(code, "osd") && strspn(code, "abcdefghijklmnopqrstuvwxyz") == 3) {
        return code;
    }
    return NULL;
}

json_t *ocr_manifest(const char *path) {
    packs = json_object();
    piece listing;
    FILE *stream = start(&listing, NULL, -1, NULL) ? finish(&listing) : NULL;
    if (stream) {
        char line[512];
        while (fgets(line, sizeof line, stream)) {
            line[strcspn(line, "\r\n")] = 0;
            const char *lang = tag(line);
            if (lang) {
                json_object_set_new(packs, lang, json_string(line));
            }
            if (!strcmp(line, "chi_sim")) {
                json_object_set_new(packs, "zh", json_string(line));
            }
        }
        fclose(stream);
    }
    json_t *langs = json_array();
    const char *name;
    json_t *value;
    json_object_foreach(packs, name, value) {
        json_array_append_new(langs, json_string(name));
    }
    return json_pack("{s:s,s:s,s:s,s:[s],s:[{s:s,s:s,s:s,s:s,s:[s],s:o,s:[s,s,s]}]}", "schema", "provider/1", "id",
                     "tesseract", "name", "Tesseract", "argv", path, "offers", "method", PROVIDER_TEXT, "variant",
                     "system", "network", "none", "billing", "free", "inputs", "image/png", "languages", langs,
                     "features", "line-polygons", "word-polygons", "scores");
}

void ocr_close(void) {
    json_decref(packs);
}

json_t *ocr_status(json_t *offer, bool enable) {
    (void)enable;
    if (!json_object_size(packs)) {
        return json_pack("{s:s,s:s}", "state", "unavailable", "reason",
                         access(TESSERACT, X_OK) ? "Install tesseract"
                                                 : "Install tesseract-data-eng or a tesseract-data language package");
    }
    return json_pack("{s:s,s:O}", "state", "ready", "languages", json_object_get(offer, "languages"));
}

static const char *lookup(const char *lang) {
    const char *key;
    json_t *v;
    json_object_foreach(packs, key, v) {
        if (!strcasecmp(key, lang)) {
            return json_string_value(v);
        }
    }
    return NULL;
}

typedef struct transcript {
    char *text;
    size_t len, start;
    json_t *spans;
    ocr_box line;
    bool elsewhere; /* The line belongs to the next piece or the one before. */
} transcript;

static void end_line(transcript *t) {
    if (t->len > t->start) {
        json_t *s = ocr_span("line", t->start, t->len, t->line, 0);
        json_object_del(s, "confidence");
        json_array_append_new(t->spans, s);
        t->start = t->len;
    }
}

/* Whether a character of Chinese or Japanese starts here, which no space parts from the next one. */
static bool is_dense(const char *at) {
    const unsigned char *c = (const unsigned char *)at;
    if (c[0] >> 4 == 0xe && c[1] >> 6 == 2 && c[2] >> 6 == 2) {
        unsigned code = (c[0] & 15U) << 12 | (c[1] & 63U) << 6 | (c[2] & 63U);
        return (code >= 0x3000 && code < 0x3130) || (code >= 0x3400 && code < 0xa000) ||
               (code >= 0xf900 && code < 0xfb00) || (code >= 0xff00 && code < 0xfff0);
    }
    return c[0] == 0xf0 && c[1] >= 0xa0 && c[1] < 0xb4;
}

/* Tesseract calls nearly every character of these languages a word. */
static bool is_joined(const transcript *t, const char *word) {
    size_t last = t->len - 1;
    while (last > t->start && (unsigned char)t->text[last] >> 6 == 2) {
        last--;
    }
    return is_dense(t->text + last) && is_dense(word);
}

static bool row(transcript *t, char *line, ocr_input in, const piece *p) {
    int level, left, top, width, height, n = 0;
    double score;
    if (sscanf(line, "%d%*d%*d%*d%*d%*d%d%d%d%d%lf%n", &level, &left, &top, &width, &height, &score, &n) != 6) {
        return false;
    }
    if (level != 5) {
        if (level == 4) {
            end_line(t);
            int middle = p->top + top + height / 2;
            t->elsewhere = middle < p->from || middle >= p->to;
        }
        return true;
    }
    if (line[n] != '\t' || left < 0 || top < 0 || width <= 0 || height <= 0 || width > in.width - left ||
        height > p->rows - top || !(score >= 0 && score <= 100)) {
        return false;
    }
    char *word = line + n + 1;
    word[strcspn(word, "\r\n")] = 0;
    size_t len = strlen(word);
    if (strspn(word, " ") == len || t->elsewhere) { /* It finds blank words in pictures and margins. */
        return true;
    }
    if (t->len + len + 2 > WIRE_REPLY) {
        return false;
    }
    top += p->top;
    ocr_box b = {.left = left, .top = top, .right = left + width, .bottom = top + height};
    bool fresh = t->len == t->start;
    if (t->len && (fresh || !is_joined(t, word))) {
        t->text[t->len++] = fresh ? '\n' : ' ';
    }
    if (fresh) {
        t->start = t->len;
        t->line = b;
    }
    if (b.left < t->line.left) {
        t->line.left = b.left;
    }
    if (b.top < t->line.top) {
        t->line.top = b.top;
    }
    if (b.right > t->line.right) {
        t->line.right = b.right;
    }
    if (b.bottom > t->line.bottom) {
        t->line.bottom = b.bottom;
    }
    memcpy(t->text + t->len, word, len);
    json_array_append_new(t->spans, ocr_span("word", t->len, t->len + len, b, score / 100));
    t->len += len;
    return true;
}

static bool collect(piece *p, ocr_input in, transcript *t) {
    FILE *stream = finish(p);
    if (!stream) {
        return false;
    }
    char line[65536];
    bool ok = fgets(line, sizeof line, stream) && !strncmp(line, "level\t", 6);
    while (ok && fgets(line, sizeof line, stream)) {
        ok = strchr(line, '\n') && row(t, line, in, p);
    }
    end_line(t);
    t->elsewhere = false;
    ok = ok && !ferror(stream);
    fclose(stream);
    return ok;
}

typedef struct reading {
    ocr_input in;
    const char *languages;
    transcript text;
    piece pieces[READERS];
    int readers, count;
} reading;

static bool collect_next(reading *r, int slot) {
    return !r->pieces[slot].pid || collect(&r->pieces[slot], r->in, &r->text);
}

/* Starts on the ROWS at PIXELS. The piece that started longest ago makes room, so the text stays in order. */
static bool read_piece(reading *r, piece p, const unsigned char *pixels) {
    int slot = r->count % r->readers;
    if (!collect_next(r, slot)) {
        return false;
    }
    int fd = memfd_create("page", MFD_CLOEXEC);
    FILE *file = fd < 0 ? NULL : fdopen(fd, "w");
    if (!file) {
        if (fd >= 0) {
            close(fd);
        }
        return false;
    }
    size_t size = (size_t)r->in.width * (size_t)p.rows;
    bool ok = fprintf(file, "P5\n%d %d\n255\n", r->in.width, p.rows) > 0 && fwrite(pixels, 1, size, file) == size &&
              !fflush(file) && !lseek(fd, 0, SEEK_SET) && start(&p, NULL, fd, r->languages);
    fclose(file);
    if (ok) {
        r->pieces[slot] = p;
        r->count++;
    }
    return ok;
}

static int changes(const unsigned char *row, int width) {
    int n = 0;
    for (int x = 1; x < width; x++) {
        n += abs(row[x] - row[x - 1]) > FAINT;
    }
    return n;
}

/* The middle of the longest empty stretch, or else the emptiest row, which may cross a line. */
static int cut(const unsigned char *pixels, int width, int from, int to, bool *empty) {
    int best = to - 1, fewest = INT_MAX, longest = 0, run = 0;
    for (int y = from; y < to; y++) {
        int n = changes(pixels + (size_t)y * (size_t)width, width);
        run = n ? 0 : run + 1;
        if (run > longest) {
            longest = run;
            best = y - run / 2;
        } else if (!longest && n < fewest) {
            fewest = n;
            best = y;
        }
    }
    *empty = longest > 1;
    return best;
}

static void gray(unsigned char *out, const unsigned char *rgb, int width) {
    for (int x = 0; x < width; x++, rgb += 3) {
        out[x] = (unsigned char)((rgb[0] * 77 + rgb[1] * 151 + rgb[2] * 28 + 128) >> 8);
    }
}

static __attribute__((noinline)) bool decode(reading *r, png_structp png, png_infop info, FILE *file,
                                             unsigned char *pixels, unsigned char *rgb) {
    int width = r->in.width, height = r->in.height;
    png_init_io(png, file);
    png_set_user_limits(png, (png_uint_32)width, (png_uint_32)height);
    png_read_info(png, info);
    if (png_get_interlace_type(png, info) != PNG_INTERLACE_NONE) {
        piece p = {.rows = height, .to = INT_MAX};
        bool ok = start(&p, r->in.path, -1, r->languages);
        r->pieces[0] = p;
        r->count = ok;
        return ok;
    }
    png_set_expand(png);
    png_set_strip_16(png);
    png_set_gray_to_rgb(png);
    png_color_16 white = {.red = 255, .green = 255, .blue = 255, .gray = 255};
    png_set_background(png, &white, PNG_BACKGROUND_GAMMA_SCREEN, 0, 1);
    png_read_update_info(png, info);
    if (png_get_rowbytes(png, info) != (size_t)width * 3) {
        return false;
    }
    piece p = {0};
    for (int have = 0;;) {
        for (; have < PIECE + MARGIN && p.top + have < height; have++) {
            png_read_row(png, rgb, NULL);
            gray(pixels + (size_t)have * (size_t)width, rgb, width);
        }
        p.rows = have;
        p.to = INT_MAX;
        if (p.top + have == height) {
            return read_piece(r, p, pixels);
        }
        bool empty;
        int at = cut(pixels, width, PIECE - SEARCH, PIECE, &empty);
        int margin = empty ? 0 : MARGIN;
        p.rows = at + margin;
        p.to = p.top + at;
        if (!read_piece(r, p, pixels)) {
            return false;
        }
        p.from = p.to;
        p.top += at - margin;
        have -= at - margin;
        memmove(pixels, pixels + (size_t)(at - margin) * (size_t)width, (size_t)have * (size_t)width);
    }
}

static bool guarded(reading *r, png_structp png, png_infop info, FILE *file, unsigned char *pixels,
                    unsigned char *rgb) {
    if (setjmp(png_jmpbuf(png))) {
        return false;
    }
    return decode(r, png, info, file, pixels, rgb);
}

static bool read_page(reading *r) {
    FILE *file = fopen(r->in.path, "rbe");
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png ? png_create_info_struct(png) : NULL;
    unsigned char *pixels = malloc((size_t)r->in.width * (PIECE + MARGIN)), *rgb = malloc((size_t)r->in.width * 3);
    bool ok = file && info && pixels && rgb && guarded(r, png, info, file, pixels, rgb);
    free(rgb);
    free(pixels);
    png_destroy_read_struct(&png, &info, NULL);
    if (file) {
        fclose(file);
    }
    for (int i = 0; i < r->readers; i++) {
        ok = collect_next(r, (r->count + i) % r->readers) && ok;
    }
    return ok;
}

const char *ocr_read(ocr_input in, json_t *result) {
    ocr_progress(in, "recognizing");
    if (!json_object_size(packs)) {
        return "not-enabled";
    }
    char langs[4096] = {0};
    json_t *requested = in.languages;
    if (!json_array_size(requested)) {
        const char *first = json_object_iter_key(json_object_iter(packs));
        requested = json_pack("[s]", lookup("en") ? "en" : first);
    } else {
        json_incref(requested);
    }
    json_object_set_new(result, "used", requested);
    size_t i, used = 0;
    json_t *v;
    json_array_foreach(requested, i, v) {
        const char *code = lookup(json_string_value(v));
        if (!code) {
            return "unsupported-language";
        }
        int n = snprintf(langs + used, sizeof langs - used, "%s%s", i ? "+" : "", code);
        if (n <= 0 || (size_t)n >= sizeof langs - used) {
            return "resource";
        }
        used += (size_t)n;
    }
    long cpus = sysconf(_SC_NPROCESSORS_ONLN) / 2;
    reading r = {.in = in,
                 .languages = langs,
                 .text = {.text = malloc(WIRE_REPLY), .spans = json_object_get(result, "spans")},
                 .readers = cpus > READERS ? READERS
                            : cpus > 1     ? (int)cpus
                                           : 1};
    bool ok =
        r.text.text && read_page(&r) && !json_object_set_new(result, "text", json_stringn(r.text.text, r.text.len));
    free(r.text.text);
    return ok ? NULL : "unsupported-input";
}
