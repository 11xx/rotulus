#include <signal.h>
#include <stdio.h>
#include <string.h>

#include "cli_capture.h"
#include "cli_opts.h"
#include "cli_unmark.h"
#include "config.h"

static int load_config_with_overrides(const rot_cli_opts *opts, rot_config *out) {
    char err_buf[256] = "";
    if (rot_config_load(opts->config_path, out, err_buf, sizeof err_buf) != ROT_OK) {
        fprintf(stderr, "rotulus: %s\n", err_buf[0] != '\0' ? err_buf : "config error");
        return 2;
    }
    if (opts->overlay_color_str != NULL && !rot_parse_hex_rgba(opts->overlay_color_str, &out->overlay_color_rgba)) {
        fprintf(stderr, "rotulus: invalid --overlay-color: %s\n", opts->overlay_color_str);
        return 2;
    }
    if (opts->overlay_width_str != NULL && !rot_parse_overlay_width(opts->overlay_width_str, &out->overlay_width)) {
        fprintf(stderr, "rotulus: invalid --overlay-width: %s (expected 1..64)\n", opts->overlay_width_str);
        return 2;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        puts("rotulus " ROTULUS_VERSION);
        return 0;
    }

    rot_cli_opts opts = {0};
    int parse_rc = rot_cli_parse_args(argc, argv, &opts);
    if (opts.help) {
        rot_cli_print_usage();
        return parse_rc;
    }
    if (parse_rc != 0) {
        return parse_rc;
    }
    if (strcmp(opts.cmd, "unmark") != 0 && opts.positional != NULL) {
        fprintf(stderr, "rotulus: unexpected argument %s\n", opts.positional);
        return 2;
    }

    rot_config cfg = {0};
    if (load_config_with_overrides(&opts, &cfg) != 0) {
        return 2;
    }

    if (strcmp(opts.cmd, "doctor") == 0) {
        return rot_cmd_doctor(&opts, &cfg);
    }
    if (strcmp(opts.cmd, "shot") == 0) {
        return rot_cmd_shot(&opts, &cfg);
    }
    if (strcmp(opts.cmd, "finish") == 0) {
        return rot_cmd_signal(SIGUSR1);
    }
    if (strcmp(opts.cmd, "cancel") == 0) {
        return rot_cmd_signal(SIGTERM);
    }
    if (strcmp(opts.cmd, "status") == 0) {
        return rot_cmd_status();
    }
    if (strcmp(opts.cmd, "unmark") == 0) {
        return rot_cmd_unmark(&opts, &cfg);
    }
    if (strcmp(opts.cmd, "scroll") == 0) {
        if (opts.foreground || opts.has_duration) {
            return rot_cmd_scroll_foreground(&opts, &cfg, NULL);
        }
        return rot_cmd_scroll_detached(&opts, &cfg);
    }
    fprintf(stderr, "rotulus: unknown subcommand %s\n", opts.cmd);
    return 2;
}
