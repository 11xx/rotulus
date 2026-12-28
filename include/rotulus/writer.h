#ifndef ROTULUS_WRITER_H
#define ROTULUS_WRITER_H

#include <rotulus/rotulus.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Row-streaming RGBA source so pages never have to sit in memory whole. Alpha is 0 where unseen. A writer may call
 * read from threads of its own, one call at a time.
 */
typedef struct rot_row_source {
    uint32_t width;
    uint32_t height;
    bool has_unseen; /* false promises alpha 255 everywhere: the picture is written without alpha */
    void *context;
    rot_status (*read)(void *context, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride);
} rot_row_source;

/* The format rot_picture_write chooses for this source; path may be NULL when choosing an extension first. */
rot_image_format rot_picture_format(const char *path, rot_image_format format, const rot_row_source *source);

typedef bool (*rot_cancel_fn)(void *ctx);

/* Writes a lossless picture; path "-" is standard output, PNG only. The file appears complete or not at all. */
rot_status rot_picture_write(const char *path, rot_image_format format, const rot_row_source *source);

/* Same as rot_picture_write, polling cancelled during encoding and before replacing path. */
rot_status rot_picture_write_cancel(const char *path, rot_image_format format, const rot_row_source *source,
                                    rot_cancel_fn cancelled, void *cancel_ctx);

/* One PNG per page of text, cut at quiet rows: strip-0001.png and so on. Rows outside `keep` are never included. */
typedef struct rot_row_range {
    uint32_t y0;
    uint32_t y1; /* exclusive */
} rot_row_range;

typedef struct rot_strip_config {
    const char *directory;
    uint32_t max_height;
    const rot_row_range *keep; /* ordered, not overlapping */
    size_t keep_count;
    bool (*cancelled)(void); /* NULL, or asked between strips */
    /* NULL, or the name of one more file of the set, which write_record writes to path when every strip is written. */
    const char *record;
    rot_status (*write_record)(void *record_context, const char *path, const rot_strip *strips, size_t count);
    void *record_context;
} rot_strip_config;

/* An earlier set in the directory stays as it was until the new one is complete, record and all. */
rot_status rot_strips_write(const rot_row_source *source, const rot_strip_config *cfg, rot_strip **out_strips,
                            size_t *out_count);
void rot_strips_free(rot_strip *strips);

/* A PNG or JPEG XL file as a row source. Rows are decoded into the spill directory when they do not fit. */
typedef struct rot_picture rot_picture;
rot_status rot_picture_open(const char *path, rot_picture **out, rot_row_source *out_source);
void rot_picture_close(rot_picture *picture);

#ifdef __cplusplus
}
#endif

#endif
