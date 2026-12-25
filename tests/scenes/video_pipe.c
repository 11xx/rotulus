#define _POSIX_C_SOURCE 200809L

#include "video_pipe.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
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

static bool set_cloexec(int fd) {
    int flags = fcntl(fd, F_GETFD);
    return flags >= 0 && fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

static bool make_cloexec_pipe(int pfd[2]) {
    if (pipe(pfd) != 0) {
        return false;
    }
    if (!set_cloexec(pfd[0]) || !set_cloexec(pfd[1])) {
        close(pfd[0]);
        close(pfd[1]);
        pfd[0] = -1;
        pfd[1] = -1;
        return false;
    }
    return true;
}

static bool make_cloexec_socketpair(int sv[2]) {
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        return false;
    }
    if (!set_cloexec(sv[0]) || !set_cloexec(sv[1])) {
        close(sv[0]);
        close(sv[1]);
        sv[0] = -1;
        sv[1] = -1;
        return false;
    }
    return true;
}

static bool redirect_stdio(int in_fd, int out_fd) {
    if (out_fd == STDIN_FILENO) {
        int moved = dup(out_fd);
        if (moved < 0) {
            return false;
        }
        (void)set_cloexec(moved);
        out_fd = moved;
    }
    if (in_fd != STDIN_FILENO) {
        if (dup2(in_fd, STDIN_FILENO) < 0) {
            return false;
        }
    } else if (fcntl(STDIN_FILENO, F_SETFD, 0) < 0) {
        return false;
    }
    if (out_fd != STDOUT_FILENO) {
        if (dup2(out_fd, STDOUT_FILENO) < 0) {
            return false;
        }
    } else if (fcntl(STDOUT_FILENO, F_SETFD, 0) < 0) {
        return false;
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

static bool find_ffmpeg_in_path(char *out_path, size_t cap) {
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
        int n = snprintf(out_path, cap, "%s/ffmpeg", dir);
        struct stat sb = {0};
        if (n > 0 && (size_t)n < cap && stat(out_path, &sb) == 0 && S_ISREG(sb.st_mode) &&
            access(out_path, X_OK) == 0) {
            found = true;
            break;
        }
    }
    free(copy);
    return found;
}

bool sc_ffmpeg_available(void) {
    char ffmpeg_path[4096];
    if (!find_ffmpeg_in_path(ffmpeg_path, sizeof ffmpeg_path)) {
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            (void)dup2(devnull, STDOUT_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) {
                close(devnull);
            }
        }
        execl(ffmpeg_path, "ffmpeg", "-hide_banner", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s",
              "16x16", "-r", "30", "-i", "/dev/zero", "-frames:v", "1", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-f",
              "null", "-", (char *)NULL);
        _exit(127);
    }
    return reap_pid(pid);
}

static bool send_all_nosignal(int fd, const uint8_t *buf, size_t n) {
    size_t done = 0;
    while (done < n) {
        ssize_t w = send(fd, buf + done, n - done, MSG_NOSIGNAL);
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
        if (!vp->producer(vp->producer_ctx, i, rgb) || !send_all_nosignal(vp->in_fd, rgb, vp->rgb_bytes)) {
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

static pid_t spawn_encoder(int in_fd, int out_fd, uint32_t w, uint32_t h, uint32_t crf) {
    char size_arg[64];
    char crf_arg[16];
    int sn = snprintf(size_arg, sizeof size_arg, "%ux%u", w, h);
    int cn = snprintf(crf_arg, sizeof crf_arg, "%u", crf);
    if (sn <= 0 || (size_t)sn >= sizeof size_arg || cn <= 0 || (size_t)cn >= sizeof crf_arg) {
        return -1;
    }
    pid_t pid = fork();
    if (pid != 0) {
        return pid;
    }
    if (!redirect_stdio(in_fd, out_fd)) {
        _exit(126);
    }
    execlp("ffmpeg", "ffmpeg", "-v", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", size_arg, "-r", "30", "-i",
           "pipe:0", "-c:v", "libx264", "-preset", "fast", "-crf", crf_arg, "-pix_fmt", "yuv420p", "-f", "matroska",
           "pipe:1", (char *)NULL);
    _exit(127);
}

static pid_t spawn_decoder(int in_fd, int out_fd) {
    pid_t pid = fork();
    if (pid != 0) {
        return pid;
    }
    if (!redirect_stdio(in_fd, out_fd)) {
        _exit(126);
    }
    execlp("ffmpeg", "ffmpeg", "-v", "error", "-f", "matroska", "-i", "pipe:0", "-f", "rawvideo", "-pix_fmt", "rgb24",
           "pipe:1", (char *)NULL);
    _exit(127);
}

static void close_fd_pair(int fds[2]) {
    if (fds[0] >= 0) {
        close(fds[0]);
        fds[0] = -1;
    }
    if (fds[1] >= 0) {
        close(fds[1]);
        fds[1] = -1;
    }
}

bool sc_video_pipe_open(uint32_t width, uint32_t height, uint32_t crf, size_t frame_count, sc_video_produce_fn producer,
                        void *producer_ctx, sc_video_pipe **out) {
    if (width == 0 || height == 0 || producer == NULL || out == NULL) {
        return false;
    }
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
    if (!make_cloexec_socketpair(p_in) || !make_cloexec_pipe(p_mid)) {
        goto fail;
    }
    vp->enc_pid = spawn_encoder(p_in[0], p_mid[1], width, height, crf);
    if (vp->enc_pid < 0) {
        goto fail;
    }
    close(p_in[0]);
    p_in[0] = -1;
    close(p_mid[1]);
    p_mid[1] = -1;

    if (!make_cloexec_pipe(p_out)) {
        goto fail;
    }
    vp->dec_pid = spawn_decoder(p_mid[0], p_out[1]);
    if (vp->dec_pid < 0) {
        goto fail;
    }
    close(p_mid[0]);
    p_mid[0] = -1;
    close(p_out[1]);
    p_out[1] = -1;

    vp->in_fd = p_in[1];
    p_in[1] = -1;
    vp->out_fd = p_out[0];
    p_out[0] = -1;
    if (pthread_create(&vp->writer, NULL, writer_main, vp) != 0) {
        goto fail_started;
    }
    vp->writer_started = true;
    *out = vp;
    return true;

fail:
    close_fd_pair(p_in);
    close_fd_pair(p_mid);
    close_fd_pair(p_out);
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
