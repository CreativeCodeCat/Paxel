#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <stdlib.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "fs.h"
#include "paxel.h"

int path_join(char *out, const char *a, const char *b)
{
    int n = b[0] ? snprintf(out, PATH_MAX_LEN, "%s/%s", a, b)
                 : snprintf(out, PATH_MAX_LEN, "%s", a);
    return (n < 0 || n >= PATH_MAX_LEN) ? -1 : 0;
}

int mkdir_p(const char *path, mode_t mode)
{
    char buf[PATH_MAX_LEN];
    if (snprintf(buf, sizeof buf, "%s", path) >= (int)sizeof buf)
        return -1;

    for (char *p = buf + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (mkdir(buf, mode) < 0 && errno != EEXIST)
            return -1;
        *p = '/';
    }
    if (mkdir(buf, mode) < 0 && errno != EEXIST)
        return -1;
    return 0;
}

int file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

/* Package names, versions and archive names: letters, digits, '._+-',
 * no leading '.', no '/', so they can never escape their directory. */
int valid_name(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n > 127 || s[0] == '.')
        return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (!isalnum(ch) && !strchr("._+-", ch))
            return 0;
    }
    return 1;
}

/* Writes the path of every non-directory below base, relative to base,
 * one per line. Directories are descended into but not recorded. */
static int walk(const char *base, const char *rel, FILE *out)
{
    char dir[PATH_MAX_LEN];
    if (path_join(dir, base, rel) < 0)
        return -1;

    DIR *d = opendir(dir);
    if (!d) {
        fprintf(stderr, "paxel: opendir %s: %s\n", dir, strerror(errno));
        return -1;
    }

    int rc = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        char child[PATH_MAX_LEN], full[PATH_MAX_LEN];
        struct stat st;

        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        if (path_join(child, rel, de->d_name) < 0 || path_join(full, base, child) < 0) {
            rc = -1;
            break;
        }
        if (lstat(full, &st) < 0) {
            fprintf(stderr, "paxel: lstat %s: %s\n", full, strerror(errno));
            rc = -1;
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            if (walk(base, child, out) < 0) {
                rc = -1;
                break;
            }
        } else {
            fprintf(out, "%s\n", child);
        }
    }
    closedir(d);
    return rc;
}

int list_files(const char *base, FILE *out)
{
    return walk(base, "", out);
}

/* 1 if path is inside $HOME (or is $HOME) */
int path_under_home(const char *path)
{
    const char *home = getenv("HOME");
    if (!home || !*home)
        return 0;
    size_t n = strlen(home);
    while (n > 1 && home[n - 1] == '/')
        n--;
    if (strncmp(path, home, n) != 0)
        return 0;
    return path[n] == '\0' || path[n] == '/';
}

/* 1 if path can be written to, or created: checks the nearest existing
 * ancestor of path. */
int path_writable(const char *path)
{
    char p[PATH_MAX_LEN];
    snprintf(p, sizeof p, "%s", path);
    for (;;) {
        if (file_exists(p))
            return access(p, W_OK | X_OK) == 0;
        char *slash = strrchr(p, '/');
        if (!slash)
            return 0;
        if (slash == p)
            p[1] = '\0';
        else
            *slash = '\0';
    }
}
