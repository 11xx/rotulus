/* How a stream waits, with frames put into it by hand. The peer of its connection never answers. */
#include "screen_stream.c"

#include <assert.h>
#include <math.h>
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

/* A screen that is redrawn every refresh_ns, of which the stream takes what its limit allows. */
static void test_pace(void) {
    static const struct {
        double refresh_hz, limit;
    } cases[] = {{60.0, 60.0}, {59.95, 60.0}, {165.0, 60.0}, {240.0, 100.0}, {60.0, 144.0}, {165.0, 0.0}, {60.0, 7.0}};
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        const int64_t refresh = (int64_t)(1e9 / cases[i].refresh_hz);
        const int64_t interval = cases[i].limit > 0.0 ? (int64_t)(1e9 / cases[i].limit) : 0;
        const int64_t start = (int64_t)100 * 1000000000;
        rot_screen_stream stream = {.min_interval_ns = interval};
        int taken = 0;
        for (int64_t now = start; now < start + (int64_t)10 * 1000000000; now += refresh) {
            /* The request has to be there a while before the screen is drawn. */
            if (stream.next_request_ns <= now - refresh / 3) {
                pace_next_request(&stream, now);
                taken += 1;
            }
        }
        const double wanted = fmin(cases[i].refresh_hz, cases[i].limit > 0.0 ? cases[i].limit : INFINITY) * 10.0;
        assert(fabs(taken - wanted) <= 5.0);
    }
}

/* What the compositor is told about a buffer that takes its turn. */
static void test_buffers_take_turns(void) {
    const rot_screen_stream stream = {.backend = BACKEND_EXT};
    struct wl_buffer *first = (struct wl_buffer *)&(int){0};
    struct wl_buffer *second = (struct wl_buffer *)&(int){0};
    output_slot slot = {.buf.buffer = first, .lent.buffer = second, .fills = 1U, .dmg_count = 2U};
    assert(swap_buffers(&stream, &slot));
    assert(slot.buf.buffer == second && slot.lent.buffer == first && slot.fills == 0U);
    assert(slot.buf_is_older && !slot.buf_needs_full_damage);

    const output_slot unknown[] = {
        {.fills = 2U, .dmg_count = 1U}, /* only the last of two changes is known */
        {.fills = 1U, .dmg_count = 0U},
        {.fills = 1U, .dmg_count = MAX_DAMAGE_RECTS, .dmg_overflow = true},
    };
    for (size_t i = 0; i < sizeof unknown / sizeof *unknown; ++i) {
        slot = unknown[i];
        slot.buf.buffer = first;
        slot.lent.buffer = second;
        assert(swap_buffers(&stream, &slot) && slot.buf_needs_full_damage);
    }
}

int main(void) {
    int pair[2] = {-1, -1};
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    struct wl_display *display = wl_display_connect_to_fd(pair[0]);
    assert(display != NULL);
    alarm(10);
    test_one_silent_output(display);
    test_pace();
    test_buffers_take_turns();
    wl_display_disconnect(display);
    close(pair[1]);
    puts("PASS test_poll");
    return 0;
}
