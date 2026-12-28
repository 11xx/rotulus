#ifndef ROTULUS_CLI_CAPTURE_H
#define ROTULUS_CLI_CAPTURE_H

#include "cli_opts.h"
#include "config.h"
#include "session.h"

int rot_report_slurp_failure(rot_slurp_status st);
int rot_cmd_doctor(const rot_cli_opts *opts, const rot_config *cfg);
int rot_cmd_status(void);
int rot_cmd_signal(int sig);
int rot_cmd_shot(const rot_cli_opts *opts, const rot_config *cfg);
/* Refuses, before anything starts, outputs that a finished capture could not be written to. */
bool rot_check_destinations(const rot_cli_opts *opts, const rot_config *cfg);
int rot_cmd_scroll_foreground(const rot_cli_opts *opts, const rot_config *cfg, rot_session_handle *preclaimed);
int rot_cmd_scroll_detached(const rot_cli_opts *opts, const rot_config *cfg);

#endif
