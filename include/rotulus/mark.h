#ifndef ROTULUS_MARK_H
#define ROTULUS_MARK_H

#include <rotulus/writer.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The bar drawn where a capture lost its place: everything above and below is real, how far apart is unknown.
 * It says so in words and carries the same facts as a Data Matrix that any reader, and rotulus, can decode.
 */
typedef struct rot_mark {
    uint32_t break_number; /* 1 for the first break */
    uint32_t break_count;
    uint32_t lost_frames; /* frames that could not be placed before capture went on */
    uint32_t rows_above; /* captured rows above the bar, bars not counted */
} rot_mark;

/* Bar height for a picture this wide at this scale (1.0 is 96 dpi). */
uint32_t rot_mark_height(uint32_t width, double scale);
/* Draws an opaque bar of rot_mark_height rows. */
rot_status rot_mark_draw(const rot_mark *mark, uint32_t width, double scale, uint8_t *rgba, size_t stride);

typedef struct rot_mark_found {
    rot_mark mark;
    rot_row_range rows;
} rot_mark_found;

/* Finds every bar of a lossless picture. Only a bar whose code decodes and whose pixels are intact counts. */
rot_status rot_marks_find(const rot_row_source *source, rot_mark_found **out, size_t *out_count);

/* The payload carried by the code, NUL-terminated ASCII, and its inverse. */
bool rot_mark_encode(const rot_mark *mark, char *buffer, size_t capacity);
bool rot_mark_decode(const char *payload, rot_mark *out);

#ifdef __cplusplus
}
#endif

#endif
