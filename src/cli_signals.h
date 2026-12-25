#ifndef ROTULUS_CLI_SIGNALS_H
#define ROTULUS_CLI_SIGNALS_H

#include <stdbool.h>

void rot_sig_install(void);
void rot_sig_close(void);
int rot_sig_fd(void);
void rot_sig_drain(void);
bool rot_sig_finish_requested(void);
bool rot_sig_cancel_requested(void);

#endif
