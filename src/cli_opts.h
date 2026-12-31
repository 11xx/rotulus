#ifndef ROTULUS_CLI_OPTS_H
#define ROTULUS_CLI_OPTS_H

#include "config.h"
#include "rotulus/rotulus.h"

typedef enum rot_slurp_status {
    ROT_SLURP_OK = 0,
    ROT_SLURP_CANCELLED,
    ROT_SLURP_NOT_FOUND,
    ROT_SLURP_ERROR,
} rot_slurp_status;

typedef struct rot_cli_opts {
    const char *cmd;
    const char *positional;
    const char *argument;
    const char *value;
    const char *monitor;
    const char *boxes;
    const char *replaces;
    const char *copy;
    const char *layers;
    const char *languages;
    const char *provider;
    bool text;
    bool copy_text;
    bool providers;
    bool enable;
    bool screen;
    bool save;
    bool hide, show, toggle;
    const char *config_path;
    const char *geometry;
    const char *output;
    const char *format_str;
    const char *strips_dir;
    const char *result_json;
    const char *ready_file;
    const char *overlay_color_str;
    const char *overlay_width_str;
    uint32_t strip_max_height;
    double duration;
    double fps;
    bool help;
    bool version;
    bool finish_if_active;
    bool recent_capture;
    bool has_duration;
    bool foreground;
    bool no_session;
    bool print_json;
    bool notify_set;
    bool notify;
    bool overlay_set;
    bool overlay;
    bool marks_set;
    bool marks;
    bool fps_set;
} rot_cli_opts;

void rot_cli_print_usage(void);
int rot_cli_parse_args(int argc, char **argv, rot_cli_opts *out);
bool rot_cli_parse_geometry(const char *s, rot_rect *out);
bool rot_cli_parse_format(const char *s, rot_image_format *out);
rot_slurp_status rot_cli_resolve_slurp(bool snip, const char *boxes, char *buf, size_t cap, rot_rect *out);
bool rot_cli_mkdir_p(const char *dir);
bool rot_cli_ensure_parent_dir(const char *path);
bool rot_cli_resolve_cache_dir(char *buf, size_t cap);

#endif
