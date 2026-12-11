#define _DEFAULT_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "paxel.h"
#include "ui.h"
#include "proc.h"
#include "fs.h"

/* Bar width is the terminal width minus the text around it, like curl's
 * -# bar. Bounds keep it usable on very narrow or very wide terminals. */
#define MIN_BAR 20
#define MAX_BAR 200
/* room for MAX_BAR cells, each with a colour code and a 3-byte glyph, plus reset */
#define BAR_CELLS (MAX_BAR * 16 + 16)

/* Colour codes. All empty unless ui_init() finds a terminal. */
const char *col_reset = "", *col_bold = "", *col_dim = "", *col_red = "";
const char *col_green = "", *col_yellow = "", *col_blue = "", *col_cyan = "";
const char *col_magenta = "";
/* progress bar: filled and empty cells */
const char *col_bar_on = "", *col_bar_off = "";

void ui_init(int no_color)
{
    if (no_color || getenv("NO_COLOR") || !isatty(STDOUT_FILENO))
        return;
    col_reset = "\033[0m";
    col_bold = "\033[1m";
    col_dim = "\033[2m";
    col_red = "\033[31m";
    col_green = "\033[32m";
    col_yellow = "\033[33m";
    col_blue = "\033[34m";
    col_cyan = "\033[36m";
    col_magenta = "\033[35m";
    col_bar_on = "\033[96m";   /* bright cyan: filled */
    col_bar_off = "\033[90m";  /* grey: empty */
}

/* Live display only on a terminal, and not with -v. */
int ui_is_live(void)
{
    return isatty(STDOUT_FILENO) && !paxel_verbose;
}

static double now_seconds(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static long file_size(const char *path)
{
    struct stat st;
    return (path && stat(path, &st) == 0) ? (long)st.st_size : -1;
}

static void human_size(char *buf, size_t n, long bytes)
{
    if (bytes >= 1L << 20)
        snprintf(buf, n, "%.1f MiB", bytes / 1048576.0);
    else if (bytes >= 1024)
        snprintf(buf, n, "%.1f KiB", bytes / 1024.0);
    else
        snprintf(buf, n, "%ld B", bytes);
}

static int term_columns(void)
{
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
        return ws.ws_col;
    return 80;
}

static int clamp_bar(int w)
{
    return w < MIN_BAR ? MIN_BAR : (w > MAX_BAR ? MAX_BAR : w);
}

/* Progress bar of `width` glyphs from the private-use range U+EE00..U+EE05:
 *   EE00 empty left cap    EE01 empty middle    EE02 empty right cap
 *   EE03 filled left cap   EE04 filled middle   EE05 filled right cap
 * The first `filled` cells are filled. With run >= 0 a run of `run` filled
 * cells starts at `start` and wraps around instead (used while the size is
 * unknown). The right cap is only filled when the bar is complete. */
static void build_bar(char *out, size_t n, int width, int filled, int start, int run)
{
    static const char *const empty_left = "", *const empty_mid = "",
                       *const empty_right = "";
    static const char *const full_left = "", *const full_mid = "",
                       *const full_right = "";

    out[0] = '\0';
    size_t used = 0;
    for (int i = 0; i < width; i++)
    {
        int on;
        if (run >= 0) {
            /* sliding: only the middle cells move, the caps stay empty */
            int inner = width - 2;
            on = (i > 0 && i < width - 1) && ((i - 1 - start + inner) % inner) < run;
        } else {
            on = i < filled;
        }
        const char *glyph;
        if (i == 0)
            glyph = on ? full_left : empty_left;
        else if (i == width - 1)
            glyph = on ? full_right : empty_right;
        else
            glyph = on ? full_mid : empty_mid;

        const char *colour = on ? col_bar_on : col_bar_off;
        int k = snprintf(out + used, n - used, "%s%s", colour, glyph);
        if (k < 0 || (size_t)k >= n - used)
            break;
        used += (size_t)k;
    }
    snprintf(out + used, n - used, "%s", col_reset);
}

/* One in-place status line. Known size: curl-style '#' bar with the
 * percentage to one decimal place. Unknown size: a run of '#' slides along. */
static void draw_line(const char *label, const char *watch, long total, double elapsed, int frame)
{
    long bytes = file_size(watch);
    int secs = (int)elapsed;
    char clock[16];
    snprintf(clock, sizeof clock, "%d:%02d", secs / 60, secs % 60);

    char line[BAR_CELLS + 512];
    if (total > 0 && bytes >= 0)
    {
        long shown = bytes > total ? total : bytes;
        double percent = 100.0 * (double)shown / (double)total;

        char a[32], b[32];
        human_size(a, sizeof a, shown);
        human_size(b, sizeof b, total);

        /* columns used by everything except the bar */
        int fixed = 5 + 2 + (int)strlen(label) + 1 + 1 + 7 + 2 +
                    (int)strlen(a) + 3 + (int)strlen(b);
        int bar = clamp_bar(term_columns() - 1 - fixed);
        int hash = (int)(percent * bar / 100.0);

        char cells[BAR_CELLS];
        build_bar(cells, sizeof cells, bar, hash, 0, -1);

        snprintf(line, sizeof line, "%s  %s %s%5s%s %s%5.1f%%%s  %s / %s", label, cells,
                 col_dim, clock, col_reset, col_bold, percent, col_reset, a, b);
    }
    else
    {
        int bar = clamp_bar(term_columns() - 1 - (5 + 2 + (int)strlen(label) + 1));
        char cells[BAR_CELLS];
        int inner = bar - 2;
        build_bar(cells, sizeof cells, bar, 0, frame % inner, inner / 8 > 2 ? inner / 8 : 2);

        snprintf(line, sizeof line, "%s  %s %s%5s%s", label, cells, col_dim, clock, col_reset);
    }

    printf("\r\033[2K%s", line);
    fflush(stdout);
}

int ui_run(const char *label, const char *cwd, char *const argv[], const char *const envs[],
           const char *log_path, const char *watch_file, long total)
{
    /* -v shows the full output of build steps. Downloads keep their bar:
     * their own output is silent anyway. */
    int live = isatty(STDOUT_FILENO) && log_path != NULL && (watch_file || !paxel_verbose);
    if (paxel_verbose && !watch_file)
        log_path = NULL;

    if (!live)
    {
        printf("%s==>%s %s\n", col_blue, col_reset, label);
        fflush(stdout);
    }

    pid_t pid = start_cmd(cwd, argv, envs, NULL, log_path);
    if (pid < 0)
    {
        fprintf(stderr, "%spaxel:%s cannot start %s\n", col_red, col_reset, argv[0]);
        return -1;
    }

    double t0 = now_seconds();
    int ok = 0, frame = 0;
    while (!poll_cmd(pid, &ok))
    {
        if (live)
            draw_line(label, watch_file, total, now_seconds() - t0, frame);
        frame++;

        struct timespec pause = {0, 100 * 1000 * 1000L}; /* 100 ms */
        nanosleep(&pause, NULL);
    }

    if (live)
        printf("\r\033[2K");

    if (ok)
    {
        if (live)
            printf("%s\xe2\x9c\x93%s %s  %s(%.1fs)%s\n", col_green, col_reset, label,
                   col_dim, now_seconds() - t0, col_reset); /* ✓ */
        fflush(stdout);
        return 0;
    }

    if (live)
        printf("%s\xe2\x9c\x97%s %s\n", col_red, col_reset, label); /* ✗ */
    fflush(stdout);
    if (log_path)
    {
        print_log_tail(log_path, 20);
        fprintf(stderr, "%spaxel:%s %s failed (full log: %s)\n", col_red, col_reset,
                label, log_path);
    }
    else
    {
        fprintf(stderr, "%spaxel:%s %s failed\n", col_red, col_reset, label);
    }
    return -1;
}
