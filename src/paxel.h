#ifndef PAXEL_H
#define PAXEL_H

#include <stdio.h>
#include <sys/types.h>

#define PAXEL_VERSION "0.1.0"
#define PATH_MAX_LEN 4096

struct config {
    char repo[PATH_MAX_LEN];     /* repository directory or http(s):// base URL */
    char prefix[PATH_MAX_LEN];   /* where package files are installed           */
    char root[PATH_MAX_LEN];     /* state directory                             */
    char cache[PATH_MAX_LEN];    /* <root>/cache    : INDEX and archives        */
    char db[PATH_MAX_LEN];       /* <root>/db       : one manifest per package  */
    char staging[PATH_MAX_LEN];  /* <root>/staging  : scratch extraction area   */
};

/* One line of the repository INDEX: "name version sha256 filename" */
struct entry {
    char version[128];
    char sha256[65];
    char file[128];
};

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

/* ui.c: runs a task with a live line (spinner, or progress bar when
 * watch_file grows towards total bytes). Output goes to log_path. On failure
 * the end of the log is printed and -1 returned. */
int ui_run(const char *label, const char *cwd, char *const argv[], const char *const envs[],
           const char *log_path, const char *watch_file, long total);
int ui_is_live(void);

/* Colour codes for output; empty strings when colour is off. */
void ui_init(void);
extern const char *col_reset, *col_bold, *col_dim, *col_red;
extern const char *col_green, *col_yellow, *col_blue, *col_cyan;

/* Set by -v: show command output instead of logging it. */
extern int paxel_verbose;

/* fs.c */
int mkdir_p(const char *path, mode_t mode);
int path_join(char *out, const char *a, const char *b);
int file_exists(const char *path);
int valid_name(const char *s);
int list_files(const char *base, FILE *out);

/* build.c: build a package from upstream source into the local repo */
int cmd_build(const struct config *c, const char *name);

/* repo.c */
int repo_is_url(const char *s);
int fetch_url(const char *url, const char *dest);
int fetch_url_labeled(const char *url, const char *dest, const char *label);
int repo_fetch(const struct config *c, const char *file, const char *dest);
int repo_lookup(const char *index_path, const char *name, const char *want,
                struct entry *out);            /* 0 found, 1 missing, -1 error */
int verify_sha256(const char *path, const char *sha256);

#endif
