/* Checks parts of the PP-OCR reader that must match their plain definitions, without a model. */
#define _GNU_SOURCE
#include "../assets.c"
#include "../inference.c"

#include <assert.h>
#include <sys/time.h>

static int hashed;
bool __real_wire_hash(const char *path, char digest[65]);
bool __wrap_wire_hash(const char *path, char digest[65]);
bool __wrap_wire_hash(const char *path, char digest[65]) {
    hashed++;
    return __real_wire_hash(path, digest);
}

void ocr_emit(json_t *owned) {
    json_decref(owned);
}

static unsigned seed = 1;
static int pick(int limit) {
    seed = seed * 1103515245u + 12345u;
    return (int)((seed >> 8) % (unsigned)limit);
}

static float plain(pp_pixels img, ocr_box b, int w, int h, int x, int y, int k) {
    double sy = coord(y, b.bottom - b.top, h) + b.top, sx = coord(x, b.right - b.left, w) + b.left;
    int top = (int)sy, left = (int)sx;
    double fy = sy - top, fx = sx - left;
    const unsigned char *row = img.data + ((top - img.top) * img.width + left - img.left) * 3;
    const unsigned char *lower = top + 1 < b.bottom ? row + img.width * 3 : row;
    int step = left + 1 < b.right ? 3 : 0;
    double v = (row[k] * (1 - fx) + row[k + step] * fx) * (1 - fy) + (lower[k] * (1 - fx) + lower[k + step] * fx) * fy;
    return (float)round(v) / 127.5f - 1.0f;
}

static void scaling(void) {
    for (int round = 0; round < 300; round++) {
        int width = 1 + pick(90), height = 1 + pick(60);
        pp_pixels img = {.data = malloc((size_t)(width * height * 3)),
                         .width = width,
                         .height = height,
                         .left = pick(2000),
                         .top = pick(900)};
        assert(img.data);
        for (int i = 0; i < width * height * 3; i++) {
            img.data[i] = (unsigned char)pick(256);
        }
        ocr_box b = {.left = img.left + pick(width), .top = img.top + pick(height)};
        b.right = b.left + 1 + pick(img.left + width - b.left);
        b.bottom = b.top + 1 + pick(img.top + height - b.top);
        int w = 1 + pick(150), h = 1 + pick(60), stride = w + pick(40);
        float *out = resize(img, b, w, h, stride);
        assert(out);
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < stride; x++) {
                for (int k = 0; k < 3; k++) {
                    float want = x < w ? plain(img, b, w, h, x, y, k) : 0;
                    assert(!memcmp(&want, &out[(k * h + y) * stride + x], sizeof want));
                }
            }
        }
        free(out);
        free(img.data);
    }
}

static void choosing(void) {
    static float v[7000];
    for (int round = 0; round < 2000; round++) {
        size_t n = (size_t)(1 + pick(7000)), want = 0;
        int kinds = round % 2 ? 5 : 100000;
        for (size_t i = 0; i < n; i++) {
            v[i] = (float)pick(kinds) / (float)kinds;
        }
        for (size_t i = 1; i < n; i++) {
            if (v[i] > v[want]) {
                want = i;
            }
        }
        assert(largest(v, n) == want);
    }
}

static void put(const char *path, const char *text, time_t when) {
    FILE *f = fopen(path, "wb");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
    assert(!utimensat(AT_FDCWD, path, (struct timespec[2]){{.tv_sec = when}, {.tv_sec = when}}, 0));
}

static void trust(void) {
    const char *hash = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    char dir[] = "partsXXXXXX", path[64], note[72];
    assert(mkdtemp(dir));
    snprintf(path, sizeof path, "%s/file", dir);
    snprintf(note, sizeof note, "%s.ok", path);
    put(path, "abc", 1000);
    assert(trusted(path, 3, hash) && hashed == 1 && access(note, F_OK));
    sleep(3);
    assert(trusted(path, 3, hash) && hashed == 2 && !access(note, F_OK));
    assert(trusted(path, 3, hash) && hashed == 2);
    /* The same size and modification time do not hide a change. */
    put(path, "abd", 1000);
    assert(!trusted(path, 3, hash) && hashed == 3);
    put(path, "abc", 1000);
    assert(trusted(path, 3, hash) && hashed == 4);
    assert(!chmod(path, 0666) && !trusted(path, 3, hash) && hashed == 4);
    unlink(path);
    unlink(note);
    assert(!rmdir(dir));
}

int main(void) {
    umask(077);
    scaling();
    choosing();
    trust();
    puts("reader parts passed");
    return 0;
}
