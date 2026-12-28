/* How a stream waits, with frames put into it by hand. The peer of its connection never answers. */
#include "screen_stream.c"

#include <assert.h>
#include <stdio.h>
#include <sys/socket.h>

static int wait_of(rot_screen_stream *stream) {
    int fd = -1;
    int wait_ms = -1;
    short events = 0;
    assert(rot_screen_stream_prepare_poll(stream, &fd, &events, &wait_ms) == ROT_OK);
    rot_screen_stream_cancel_poll(stream);
    return wait_ms;
}

/* A region over two outputs, of which only the first has a frame. */
static void test_one_silent_output(struct wl_display *display) {
    rot_wl_capture cap = {.display = display};
    rot_screen_stream stream = {
        .cap = &cap,
        .backend = BACKEND_EXT,
        .slot_count = 2U,
        .slots = {{.pending = true, .frame_ready = true}, {.output_idx = 1U, .pending = true}},
    };
    rot_frame frame = {0};
    assert(wait_of(&stream) == -1);
    for (int timeout_ms = 0; timeout_ms <= 20; timeout_ms += 10) {
        int64_t start = monotonic_ns();
        assert(rot_screen_stream_next(&stream, timeout_ms, &frame) == ROT_ERR_EMPTY);
        assert(monotonic_ns() - start >= (int64_t)timeout_ms * NS_PER_MS);
    }

    /* The same for the frames that stand in when the first ones are late. */
    stream.wlr_fb_active = true;
    stream.wlr_fb_count = 2U;
    stream.wlr_fb_deadline_ns = monotonic_ns() + (int64_t)400 * NS_PER_MS;
    stream.wlr_fb_slots[0] = (output_slot){.pending = true, .wlr_copy_sent = true, .frame_ready = true};
    stream.wlr_fb_slots[1] = (output_slot){.pending = true, .wlr_copy_sent = true};
    assert(wait_of(&stream) > 0);
    assert(rot_screen_stream_next(&stream, 10, &frame) == ROT_ERR_EMPTY);
    stream.wlr_fb_slots[1].frame_ready = true;
    assert(wait_of(&stream) == 0);
    stream.wlr_fb_active = false;

    stream.slots[1].frame_ready = true;
    assert(wait_of(&stream) == 0);
    stream.slots[1].frame_ready = false;
    stream.delivered_first = true;
    assert(wait_of(&stream) == 0);
}

int main(void) {
    int pair[2] = {-1, -1};
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    struct wl_display *display = wl_display_connect_to_fd(pair[0]);
    assert(display != NULL);
    alarm(10);
    test_one_silent_output(display);
    wl_display_disconnect(display);
    close(pair[1]);
    puts("PASS test_poll");
    return 0;
}
