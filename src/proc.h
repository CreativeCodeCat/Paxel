#ifndef PAXEL_PROC_H
#define PAXEL_PROC_H

#include <sys/types.h>

/* proc.c: the only place external programs are started.
 * fork -> (child: chdir, setenv, execvp) -> parent: waitpid.
 * Returns 0 on exit status 0, -1 otherwise. */
int run_cmd(const char *cwd, char *const argv[], const char *const envs[]);
/* Same, but stdout is redirected into stdout_path. */
int run_cmd_io(const char *cwd, char *const argv[], const char *const envs[],
               const char *stdout_path);
/* Quiet form: stdout and stderr both go to log_path (truncated first). */
int run_cmd_log(const char *cwd, char *const argv[], const char *const envs[],
                const char *log_path);
/* Prints the last `lines` lines of a file to stderr. */
void print_log_tail(const char *path, int lines);

/* Starts a child without waiting; poll_cmd reaps it. */
pid_t start_cmd(const char *cwd, char *const argv[], const char *const envs[],
                const char *stdout_path, const char *log_path);
int poll_cmd(pid_t pid, int *ok);

#endif
