#define _POSIX_C_SOURCE 200809L

#include "video_pipe.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

struct sc_video_pipe {
    uint32_t width;
    uint32_t height;
    size_t frame_count;
    size_t rgb_bytes;
    sc_video_produce_fn producer;
    void *producer_ctx;
    int in_fd;
    int out_fd;
    pid_t enc_pid;
    pid_t dec_pid;
    pthread_t writer;
    bool writer_started;
    bool writer_ok;
    uint8_t *read_rgb;
};

bool sc_ffmpeg_available(void) {
    const char *path_env = getenv("PATH");
    if (path_env == NULL) {
        return false;
    }
    char *copy = strdup(path_env);
    if (copy == NULL) {
        return false;
    }
    bool found = false;
    char *saveptr = NULL;
    for (char *dir = strtok_r(copy, ":", &saveptr); dir != NULL; dir = strtok_r(NULL, ":", &saveptr)) {
        char candidate[4096];
        int n = snprintf(candidate, sizeof candidate, "%s/ffmpeg", dir);
        if (n > 0 && (size_t)n < sizeof candidate && access(candidate, X_OK) == 0) {
            found = true;
            break;
        }
    }
    free(copy);
    return found;
}

static bool write_all(int fd, const uint8_t *buf, size_t n) {
    size_t done = 0;
    while (done < n) {
        ssize_t w = write(fd, buf + done, n - done);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        done += (size_t)w;
    }
    return true;
}

static bool read_all(int fd, uint8_t *buf, size_t n) {
    size_t done = 0;
    while (done < n) {
        ssize_t r = read(fd, buf + done, n - done);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (r == 0) {
            return false;
        }
        done += (size_t)r;
    }
    return true;
}

static void *writer_main(void *arg) {
    sc_video_pipe *vp = arg;
    uint8_t *rgb = malloc(vp->rgb_bytes);
    if (rgb == NULL) {
        close(vp->in_fd);
        vp->in_fd = -1;
        vp->writer_ok = false;
        return NULL;
    }
    bool ok = true;
    for (size_t i = 0; i < vp->frame_count; ++i) {
        if (!vp->producer(vp->producer_ctx, i, rgb) || !write_all(vp->in_fd, rgb, vp->rgb_bytes)) {
            ok = false;
            break;
        }
    }
    free(rgb);
    close(vp->in_fd);
    vp->in_fd = -1;
    vp->writer_ok = ok;
    return NULL;
}

static pid_t spawn_encoder(int in_fd, int out_fd, uint32_t w, uint32_t h, uint32_t crf, int close_a, int close_b,
                           int close_c) {
    pid_t pid = fork();
    if (pid != 0) {
        return pid;
    }
    dup2(in_fd, STDIN_FILENO);
    dup2(out_fd, STDOUT_FILENO);
    close(in_fd);
    close(out_fd);
    if (close_a >= 0) {
        close(close_a);
    }
    if (close_b >= 0) {
        close(close_b);
    }
    if (close_c >= 0) {
        close(close_c);
    }
    char size_arg[64];
    char crf_arg[16];
    snprintf(size_arg, sizeof size_arg, "%ux%u", w, h);
    snprintf(crf_arg, sizeof crf_arg, "%u", crf);
    execlp("ffmpeg", "ffmpeg", "-v", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", size_arg, "-r", "30", "-i",
           "pipe:0", "-c:v", "libx264", "-preset", "fast", "-crf", crf_arg, "-pix_fmt", "yuv420p", "-f", "matroska",
           "pipe:1", (char *)NULL);
    _exit(127);
}

static pid_t spawn_decoder(int in_fd, int out_fd, int close_a, int close_b) {
    pid_t pid = fork();
    if (pid != 0) {
        return pid;
    }
    dup2(in_fd, STDIN_FILENO);
    dup2(out_fd, STDOUT_FILENO);
    close(in_fd);
    close(out_fd);
    if (close_a >= 0) {
        close(close_a);
    }
    if (close_b >= 0) {
        close(close_b);
    }
    execlp("ffmpeg", "ffmpeg", "-v", "error", "-f", "matroska", "-i", "pipe:0", "-f", "rawvideo", "-pix_fmt", "rgb24",
           "pipe:1", (char *)NULL);
    _exit(127);
}

bool sc_video_pipe_open(uint32_t width, uint32_t height, uint32_t crf, size_t frame_count, sc_video_produce_fn producer,
                        void *producer_ctx, sc_video_pipe **out) {
    if (width == 0 || height == 0 || producer == NULL || out == NULL) {
        return false;
    }
    signal(SIGPIPE, SIG_IGN);
    sc_video_pipe *vp = calloc(1, sizeof *vp);
    if (vp == NULL) {
        return false;
    }
    vp->width = width;
    vp->height = height;
    vp->frame_count = frame_count;
    vp->rgb_bytes = (size_t)width * height * 3U;
    vp->producer = producer;
    vp->producer_ctx = producer_ctx;
    vp->in_fd = -1;
    vp->out_fd = -1;
    vp->enc_pid = -1;
    vp->dec_pid = -1;
    vp->read_rgb = malloc(vp->rgb_bytes);
    if (vp->read_rgb == NULL) {
        free(vp);
        return false;
    }

    int p_in[2] = {-1, -1};
    int p_mid[2] = {-1, -1};
    int p_out[2] = {-1, -1};
    if (pipe(p_in) != 0 || pipe(p_mid) != 0) {
        goto fail;
    }

    vp->enc_pid = spawn_encoder(p_in[0], p_mid[1], width, height, crf, p_in[1], p_mid[0], -1);
    if (vp->enc_pid < 0) {
        goto fail;
    }
    close(p_in[0]);
    p_in[0] = -1;
    close(p_mid[1]);
    p_mid[1] = -1;

    if (pipe(p_out) != 0) {
        goto fail;
    }
    vp->dec_pid = spawn_decoder(p_mid[0], p_out[1], p_in[1], p_out[0]);
    if (vp->dec_pid < 0) {
        goto fail;
    }
    close(p_mid[0]);
    p_mid[0] = -1;
    close(p_out[1]);
    p_out[1] = -1;

    vp->in_fd = p_in[1];
    vp->out_fd = p_out[0];
    if (pthread_create(&vp->writer, NULL, writer_main, vp) != 0) {
        goto fail_started;
    }
    vp->writer_started = true;
    *out = vp;
    return true;

fail:
    if (p_in[0] >= 0) {
        close(p_in[0]);
    }
    if (p_in[1] >= 0) {
        close(p_in[1]);
    }
    if (p_mid[0] >= 0) {
        close(p_mid[0]);
    }
    if (p_mid[1] >= 0) {
        close(p_mid[1]);
    }
    if (p_out[0] >= 0) {
        close(p_out[0]);
    }
    if (p_out[1] >= 0) {
        close(p_out[1]);
    }
fail_started:
    sc_video_pipe_close(vp);
    return false;
}

bool sc_video_pipe_next(sc_video_pipe *vp, uint8_t *rgba, size_t stride) {
    if (vp == NULL || vp->out_fd < 0 || rgba == NULL) {
        return false;
    }
    if (!read_all(vp->out_fd, vp->read_rgb, vp->rgb_bytes)) {
        return false;
    }
    for (uint32_t y = 0; y < vp->height; ++y) {
        const uint8_t *src = vp->read_rgb + (size_t)y * vp->width * 3U;
        uint8_t *dst = rgba + (size_t)y * stride;
        for (uint32_t x = 0; x < vp->width; ++x) {
            dst[x * 4U + 0U] = src[x * 3U + 0U];
            dst[x * 4U + 1U] = src[x * 3U + 1U];
            dst[x * 4U + 2U] = src[x * 3U + 2U];
            dst[x * 4U + 3U] = 255U;
        }
    }
    return true;
}

static bool reap_pid(pid_t pid) {
    if (pid <= 0) {
        return true;
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) {
            return false;
        }
    }
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

bool sc_video_pipe_close(sc_video_pipe *vp) {
    if (vp == NULL) {
        return true;
    }
    if (vp->out_fd >= 0) {
        close(vp->out_fd);
        vp->out_fd = -1;
    }
    if (vp->writer_started) {
        pthread_join(vp->writer, NULL);
    } else if (vp->in_fd >= 0) {
        close(vp->in_fd);
        vp->in_fd = -1;
    }
    bool enc_ok = reap_pid(vp->enc_pid);
    bool dec_ok = reap_pid(vp->dec_pid);
    bool ok = vp->writer_ok && enc_ok && dec_ok;
    free(vp->read_rgb);
    free(vp);
    return ok;
}
