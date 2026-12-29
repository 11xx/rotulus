#include <signal.h>
#include <stdio.h>
#include <string.h>

#include "cli_actions.h"
#include "cli_capture.h"
#include "cli_opts.h"
#include "cli_recent.h"
#include "cli_signals.h"
#include "cli_snip.h"
#include "cli_text.h"
#include "cli_unmark.h"
#include "config.h"
#include "config_edit.h"
#include "shelf.h"
#include "shelf_socket.h"
#include "text_provider.h"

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

static int run(rot_cli_opts *opts, const rot_config *cfg) {
    if (!strcmp(opts->cmd, "text")) {
        return rot_cmd_text(opts, cfg, NULL);
    }
    if (!strcmp(opts->cmd, "config")) {
        if (opts->positional && !strcmp(opts->positional, "get") && opts->argument && !opts->value &&
            rot_config_print(cfg, opts->argument)) {
            return 0;
        }
        fprintf(stderr, "rotulus: expected config get KEY or config set KEY VALUE with a known key\n");
        return 2;
    }
    if (strcmp(opts->cmd, "doctor") == 0) {
        return rot_cmd_doctor(opts, cfg);
    }
    if (strcmp(opts->cmd, "finish") == 0) {
        return rot_cmd_signal(SIGUSR1);
    }
    if (strcmp(opts->cmd, "cancel") == 0) {
        return rot_cmd_signal(SIGTERM);
    }
    if (strcmp(opts->cmd, "status") == 0) {
        return rot_cmd_status();
    }
    if (strcmp(opts->cmd, "unmark") == 0) {
        return rot_cmd_unmark(opts, cfg);
    }
    if (strcmp(opts->cmd, "scroll") == 0) {
        rot_origin target = {0};
        if (opts->replaces && !rot_prepare_replace(opts, cfg, &target)) {
            fprintf(stderr, "rotulus: --replaces needs a picture that offers Scroll with the same geometry\n");
            return 2;
        }
        if (opts->foreground || opts->has_duration) {
            return rot_cmd_scroll_foreground(opts, cfg, NULL);
        }
        return rot_cmd_scroll_detached(opts, cfg);
    }
    fprintf(stderr, "rotulus: unknown subcommand %s\n", opts->cmd);
    return 2;
}

static int run_command(int argc, char **argv) {
    rot_cli_opts opts = {0};
    int parse_rc = rot_cli_parse_args(argc, argv, &opts);
    if (opts.version) {
        puts("rotulus " ROTULUS_VERSION);
        return 0;
    }
    if (opts.help) {
        rot_cli_print_usage();
        return parse_rc;
    }
    if (parse_rc != 0) {
        return parse_rc;
    }
    bool config = !strcmp(opts.cmd, "config");
    bool recent = !strcmp(opts.cmd, "recent");
    if (config && opts.positional && !strcmp(opts.positional, "set") && opts.argument && opts.value) {
        if (!strcmp(opts.argument, "text.provider") && *opts.value) {
            rot_text_pin_notice(opts.value);
        }
        rot_config updated = {0};
        if (!rot_config_set(opts.config_path, opts.argument, opts.value, &updated)) {
            fprintf(stderr, "rotulus: could not set %s\n", opts.argument);
            return 2;
        }
        rot_store_sweep(&updated);
        return 0;
    }
    bool text = !strcmp(opts.cmd, "text"), actions = !strcmp(opts.cmd, "actions");
    if (!config && !recent && !text && !actions && strcmp(opts.cmd, "unmark") != 0 && opts.positional != NULL) {
        fprintf(stderr, "rotulus: unexpected argument %s\n", opts.positional);
        return 2;
    }

    rot_config cfg = {0};
    if (load_config_with_overrides(&opts, &cfg) != 0) {
        return 2;
    }

    if (recent) {
        int result = rot_cmd_recent(&opts, &cfg);
        if (!result && (!strcmp(opts.positional, "remove") || !strcmp(opts.positional, "clear"))) {
            rot_shelf_notify(ROT_SHELF_REFRESH);
        }
        return result;
    }
    if (actions) {
        return rot_cmd_actions(&opts, &cfg);
    }
    if (!strcmp(opts.cmd, "settings")) {
        return rot_cmd_settings(&opts, &cfg);
    }
    if (!strcmp(opts.cmd, "shelf")) {
        return rot_cmd_shelf(&opts, &cfg);
    }
    if (opts.recent_capture) {
        if (opts.format_str) {
            rot_cli_parse_format(opts.format_str, &cfg.format);
        }
        return rot_cmd_snip(&opts, &cfg);
    }
    if ((!strcmp(opts.cmd, "shot") || !strcmp(opts.cmd, "scroll")) && !rot_check_destinations(&opts, &cfg)) {
        return 2;
    }
    if (!strcmp(opts.cmd, "shot")) {
        return rot_cmd_shot(&opts, &cfg);
    }
    int rc = run(&opts, &cfg);
    fflush(stdout);
    rot_store_sweep(&cfg);
    return rc;
}

int main(int argc, char **argv) {
    rot_sig_survive_failed_writes();
    int rc = run_command(argc, argv);
    if (fflush(stdout) != 0 || ferror(stdout)) {
        fprintf(stderr, "rotulus: failed writing standard output\n");
        return 2;
    }
    return rc;
}
