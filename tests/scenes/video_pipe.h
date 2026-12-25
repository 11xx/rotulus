#ifndef SCENES_VIDEO_PIPE_H
#define SCENES_VIDEO_PIPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Encodes and decodes raw RGB24 frames through ffmpeg pipes (libx264/yuv420p),
 * keeping memory bounded to two frames and never touching the filesystem.
 */

typedef struct sc_video_pipe sc_video_pipe;

typedef bool (*sc_video_produce_fn)(void *ctx, size_t frame_idx, uint8_t *rgb24);

bool sc_ffmpeg_available(void);

bool sc_video_pipe_open(uint32_t width, uint32_t height, uint32_t crf, size_t frame_count, sc_video_produce_fn producer,
                        void *producer_ctx, sc_video_pipe **out);

/* Reads the next decoded frame as RGBA8888 into rgba; false on EOF or error. */
bool sc_video_pipe_next(sc_video_pipe *pipe, uint8_t *rgba, size_t stride);

/* Joins producer, reaps ffmpeg children, frees resources; returns true if cleanly encoded/decoded. */
bool sc_video_pipe_close(sc_video_pipe *pipe);

#endif
