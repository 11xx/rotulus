#ifndef ROT_ENGINE_WRITER_INTERNAL_H
#define ROT_ENGINE_WRITER_INTERNAL_H

#include <sys/types.h>

#include "engine/writer.h"

/* Writes rows [y0, y0 + height) as a lossless PNG atomically; composite_white blends alpha over white. */
rot_status rot_writer_png_band(const char *path, const rot_row_source *source, uint32_t y0, uint32_t height,
                               bool composite_white);

rot_status rot_writer_png_band_cancel(const char *path, const rot_row_source *source, uint32_t y0, uint32_t height,
                                      bool composite_white, rot_cancel_fn cancelled, void *cancel_ctx);

/* The status a failed write or open reports. */
rot_status rot_writer_status_from_errno(int err);

/* Drops alpha; rgb may be rgba itself or lie below it. */
void rot_writer_pack_rgb(const uint8_t *rgba, uint8_t *rgb, size_t pixels);

/* A file without a name in the cache directory, for pixels that do not fit in memory. */
rot_status rot_spill_open(uint64_t total_bytes, int *out_fd);
rot_status rot_spill_read(int fd, uint8_t *dst, size_t len, off_t off);
rot_status rot_spill_write(int fd, const uint8_t *src, size_t len, off_t off);

/* Memory for libjxl, whose large blocks go back to the system at once. */
void *rot_writer_jxl_alloc(void *opaque, size_t size);
void rot_writer_jxl_free(void *opaque, void *address);

#endif
