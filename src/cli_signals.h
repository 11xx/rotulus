#ifndef ROTULUS_CLI_SIGNALS_H
#define ROTULUS_CLI_SIGNALS_H

#include <stdbool.h>

/* Lets a write beyond the file size limit fail instead of ending the program. */
void rot_sig_survive_file_limit(void);
void rot_sig_install(void);
void rot_sig_close(void);
int rot_sig_fd(void);
void rot_sig_drain(void);
bool rot_sig_finish_requested(void);
bool rot_sig_cancel_requested(void);

#endif
