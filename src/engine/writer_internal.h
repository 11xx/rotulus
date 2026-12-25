#ifndef ROT_ENGINE_WRITER_INTERNAL_H
#define ROT_ENGINE_WRITER_INTERNAL_H

#include "engine/writer.h"

/* Writes rows [y0, y0 + height) as a lossless PNG atomically; composite_white blends alpha over white. */
rot_status rot_writer_png_band(const char *path, const rot_row_source *source, uint32_t y0, uint32_t height,
                               bool composite_white);

rot_status rot_writer_png_band_cancel(const char *path, const rot_row_source *source, uint32_t y0, uint32_t height,
                                      bool composite_white, rot_cancel_fn cancelled, void *cancel_ctx);

/* Shared mmap-backed allocator hooks for libjxl encoder and decoder. */
void *rot_writer_jxl_alloc(void *opaque, size_t size);
void rot_writer_jxl_free(void *opaque, void *address);

#endif
