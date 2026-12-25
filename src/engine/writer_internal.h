#ifndef ROT_ENGINE_WRITER_INTERNAL_H
#define ROT_ENGINE_WRITER_INTERNAL_H

#include "engine/writer.h"

/* Writes rows [y0, y0 + height) as a lossless PNG atomically; composite_white blends alpha over white. */
rot_status rot_writer_png_band(const char *path, const rot_row_source *source, uint32_t y0, uint32_t height,
                               bool composite_white);

#endif
