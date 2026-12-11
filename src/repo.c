#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "repo.h"
#include "fs.h"
#include "proc.h"
#include "ui.h"

int repo_is_url(const char *s)
{
    return strncmp(s, "http://", 7) == 0 || strncmp(s, "https://", 8) == 0;
}

static int starts_ci(const char *s, const char *lower_prefix)
{
    for (; *lower_prefix; s++, lower_prefix++)
        if (tolower((unsigned char)*s) != *lower_prefix)
            return 0;
    return 1;
}

/* Size from the final Content-Length header of a HEAD request, or -1. */
static long url_content_length(const char *url, const char *tmp)
{
    char *argv[] = {"curl", "-sIL", "--proto", "=http,https", (char *)url, NULL};
    long len = -1;
    if (run_cmd_io(NULL, argv, NULL, tmp) == 0) {
        FILE *f = fopen(tmp, "r");
        if (f) {
            char line[512];
            while (fgets(line, sizeof line, f))
                if (starts_ci(line, "content-length:"))
                    len = atol(line + 15);
            fclose(f);
        }
    }
    unlink(tmp);
    return len;
}

int fetch_url_labeled(const char *url, const char *dest, const char *label)
{
    char log_path[PATH_MAX_LEN], head_path[PATH_MAX_LEN], default_label[300];
    if (snprintf(log_path, sizeof log_path, "%s.log", dest) >= (int)sizeof log_path ||
        snprintf(head_path, sizeof head_path, "%s.head", dest) >= (int)sizeof head_path)
        return -1;

    if (!label) {
        const char *base = strrchr(dest, '/');
        snprintf(default_label, sizeof default_label, "fetch %s", base ? base + 1 : dest);
        label = default_label;
    }

    /* the size is only needed for the progress bar */
    long total = isatty(STDOUT_FILENO) ? url_content_length(url, head_path) : -1;

    char *argv[] = {"curl", "-fsSL", "--proto", "=http,https",
                    "-o", (char *)dest, (char *)url, NULL};
    if (ui_run(label, NULL, argv, NULL, log_path, dest, total) < 0)
        return -1;
    unlink(log_path);
    return 0;
}

int fetch_url(const char *url, const char *dest)
{
    return fetch_url_labeled(url, dest, NULL);
}

static int is_sha256(const char *s)
{
    if (strlen(s) != 64)
        return 0;
    for (int i = 0; i < 64; i++)
        if (!isxdigit((unsigned char)s[i]))
            return 0;
    return 1;
}

int repo_locate(const struct config *c, const char *rel, char *out, int *is_url)
{
    for (int i = 0; i < c->nsources; i++) {
        size_t len = strlen(c->sources[i].name);
        if (strncmp(rel, c->sources[i].name, len) == 0 && rel[len] == '/' && rel[len + 1] != '\0') {
            *is_url = repo_is_url(c->sources[i].location);
            return path_join(out, c->sources[i].location, rel + len + 1) < 0 ? -1 : 0;
        }
    }
    *is_url = repo_is_url(c->repo);
    return path_join(out, c->repo, rel) < 0 ? -1 : 0;
}

/* Fetch <repo>/<file> into dest, either with curl (URL) or cp (directory). */
int repo_fetch(const struct config *c, const char *file, const char *dest)
{
    char src[PATH_MAX_LEN];
    int is_url;
    if (repo_locate(c, file, src, &is_url) < 0)
        return -1;

    if (is_url)
        return fetch_url(src, dest);

    char *argv[] = {"cp", "-f", src, (char *)dest, NULL};
    return run_cmd(NULL, argv, NULL);
}

int repos_read(const char *path, char names[MAX_REPOS][128])
{
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "paxel: %s: %s\n", path, strerror(errno));
        return -1;
    }
    int n = 0, rc = 0;
    char line[256];
    while (rc == 0 && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '\0' || *p == '#')
            continue;
        if (!valid_name(p)) {
            fprintf(stderr, "paxel: %s: bad repository name '%s'\n", path, p);
            rc = -1;
        } else if (n >= MAX_REPOS) {
            fprintf(stderr, "paxel: %s: more than %d repositories\n", path, MAX_REPOS);
            rc = -1;
        } else {
            snprintf(names[n++], 128, "%.127s", p);
        }
    }
    fclose(f);
    return rc < 0 ? -1 : n;
}

/* INDEX lines: "name version sha256 filename". Comments start with '#'.
 * If want is empty the last matching line wins (put newest last). */
int repo_lookup(const char *index_path, const char *name, const char *want,
                struct entry *out)
{
    FILE *f = fopen(index_path, "r");
    if (!f) {
        fprintf(stderr, "paxel: %s: %s\n", index_path, strerror(errno));
        return -1;
    }

    char line[512];
    int found = 0;
    struct entry best;

    while (fgets(line, sizeof line, f)) {
        char n[128], v[128], sha[128], file[128];
        struct entry e;

        if (line[0] == '#' || sscanf(line, "%127s %127s %127s %127s", n, v, sha, file) != 4)
            continue;
        if (strcmp(n, name) != 0 || (want[0] && strcmp(v, want) != 0))
            continue;
        if (!valid_name(v) || !valid_name(file) || !is_sha256(sha))
            continue;

        snprintf(e.version, sizeof e.version, "%s", v);
        snprintf(e.sha256, sizeof e.sha256, "%s", sha);
        snprintf(e.file, sizeof e.file, "%s", file);
        best = e;
        found = 1;
    }
    fclose(f);

    if (!found)
        return 1;
    *out = best;
    return 0;
}

/* Checks the file's sha256 with sha256sum -c, using a throwaway check file. */
int verify_sha256(const char *path, const char *sha256)
{
    char check[PATH_MAX_LEN];
    if (snprintf(check, sizeof check, "%s.sha256", path) >= (int)sizeof check)
        return -1;

    FILE *f = fopen(check, "w");
    if (!f) {
        fprintf(stderr, "paxel: %s: %s\n", check, strerror(errno));
        return -1;
    }
    fprintf(f, "%s  %s\n", sha256, path);
    if (fclose(f) != 0)
        return -1;

    char *argv[] = {"sha256sum", "-c", "--status", check, NULL};
    int rc = run_cmd(NULL, argv, NULL);
    unlink(check);
    return rc;
}
