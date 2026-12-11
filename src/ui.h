#ifndef PAXEL_UI_H
#define PAXEL_UI_H

/* ui.c: runs a task with a live line (spinner, or progress bar when
 * watch_file grows towards total bytes). Output goes to log_path. On failure
 * the end of the log is printed and -1 returned. */
int ui_run(const char *label, const char *cwd, char *const argv[], const char *const envs[],
           const char *log_path, const char *watch_file, long total);
int ui_is_live(void);

/* Colour codes for output; empty strings when colour is off. */
void ui_init(int no_color);   /* no_color: from the config file */
extern const char *col_reset, *col_bold, *col_dim, *col_red;
extern const char *col_green, *col_yellow, *col_blue, *col_cyan, *col_magenta;

#endif
