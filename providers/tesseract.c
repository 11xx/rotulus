#define _GNU_SOURCE
#include "serve.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

#include "provider_client.h"
#include "wire.h"

#ifndef TESSERACT
#define TESSERACT "/usr/bin/tesseract"
#endif

static json_t *packs;
static pid_t child;
static FILE *start(const char *path, const char *languages) {
    int fd[2];
    if (pipe(fd)) {
        return NULL;
    }
    child = fork();
    if (!child) {
        if (dup2(fd[1], 1) < 0) {
            _exit(126);
        }
        close(fd[0]);
        close(fd[1]);
        if (path) {
            execl(TESSERACT, TESSERACT, path, "stdout", "-l", languages, "tsv", (char *)NULL);
        } else {
            execl(TESSERACT, TESSERACT, "--list-langs", (char *)NULL);
        }
        _exit(127);
    }
    close(fd[1]);
    FILE *stream = child > 0 ? fdopen(fd[0], "r") : NULL;
    if (!stream) {
        close(fd[0]);
        if (child > 0) {
            waitpid(child, NULL, 0);
        }
    }
    return stream;
}

static bool finish(FILE *stream) {
    bool ok = !ferror(stream);
    fclose(stream);
    int status;
    return waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status) && ok;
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
    FILE *stream = start(NULL, NULL);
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
        if (!finish(stream)) {
            json_object_clear(packs);
        }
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
} transcript;

static void end_line(transcript *t) {
    if (t->len > t->start) {
        json_t *s = ocr_span("line", t->start, t->len, t->line, 0);
        json_object_del(s, "confidence");
        json_array_append_new(t->spans, s);
        t->start = t->len;
    }
}

static bool row(transcript *t, char *line, ocr_input in) {
    int level, left, top, width, height, n = 0;
    double score;
    if (sscanf(line, "%d%*d%*d%*d%*d%*d%d%d%d%d%lf%n", &level, &left, &top, &width, &height, &score, &n) != 6) {
        return false;
    }
    if (level != 5) {
        if (level == 4) {
            end_line(t);
        }
        return true;
    }
    if (line[n] != '\t' || left < 0 || top < 0 || width <= 0 || height <= 0 || width > in.width - left ||
        height > in.height - top || !(score >= 0 && score <= 100)) {
        return false;
    }
    char *word = line + n + 1;
    word[strcspn(word, "\r\n")] = 0;
    size_t len = strlen(word);
    if (!len) {
        return true;
    }
    if (t->len + len + 2 > WIRE_REPLY || json_array_size(t->spans) > 40000) {
        return false;
    }
    ocr_box b = {.left = left, .top = top, .right = left + width, .bottom = top + height};
    bool fresh = t->len == t->start;
    if (t->len) {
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
    FILE *stream = start(in.path, langs);
    if (!stream) {
        return "unavailable";
    }
    transcript t = {.text = malloc(WIRE_REPLY), .spans = json_object_get(result, "spans")};
    char line[65536];
    bool ok = t.text && fgets(line, sizeof line, stream) && !strncmp(line, "level\t", 6);
    while (ok && fgets(line, sizeof line, stream)) {
        ok = strchr(line, '\n') && row(&t, line, in);
    }
    end_line(&t);
    ok = finish(stream) && ok && !json_object_set_new(result, "text", json_stringn(t.text, t.len));
    free(t.text);
    return ok ? NULL : "unsupported-input";
}
