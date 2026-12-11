#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "build.h"
#include "fs.h"
#include "proc.h"
#include "repo.h"
#include "ui.h"

#define PKGFILE_NAME "PKGFILE"  /* read from pkgs/<repo>/<name>/PKGFILE */
#define MAX_SOURCES 32
#define MAX_LINE 4096
#define MAX_DEPENDS 64

/* PKGFILE format (one [name] section per package):
 *
 *   [name]
 *   version = 1.2.3
 *   source = https://example.org/name-1.2.3.tar.gz sha256=<hex>   (required)
 *   source = https://example.org/extra.patch
 *   desc = one line          optional; shown by paxel search
 *   depends = libfoo libbar    names of packages this one needs; paxel install
 *                              installs those that the repository has
 *
 *   prepare {          optional, runs after sources are fetched
 *     patch -Np1 < ../extra.patch
 *   }
 *   build {            optional
 *     ./configure --prefix=/
 *     make
 *   }
 *   package {          required; installs into $PAXEL_STAGE
 *     make install DESTDIR="$PAXEL_STAGE"
 *   }
 *
 * A source is a URL (http or https), or a path relative to the directory
 * PKGFILE is in (pkgs/<repo>/<name>/). Local files are copied to the sources directory.
 * Sources ending in .tar* are unpacked into the build directory with the
 * top-level directory stripped; other files are copied there as they are.
 * Blocks are run with `sh -e -c`, in the build directory, with these set:
 *   PAXEL_SRC      build directory (current directory of the block)
 *   PAXEL_STAGE    directory that becomes files/ in the package (absolute)
 *   PAXEL_PREFIX   the install prefix paxel install will copy into
 *   PAXEL_NAME     package name
 *   PAXEL_VERSION  package version
 * Lines starting with # outside blocks are comments. */

struct source {
    char url[PATH_MAX_LEN];   /* URL, or a path relative to the directory of PKGFILE */
    char file[256];
    char sha256[65];   /* empty when the source is not checked */
    int is_local;      /* 1 when url is a local file, copied instead of downloaded */
};

struct recipe {
    char version[128];
    struct source sources[MAX_SOURCES];
    int nsources;
    char *prepare;     /* block text, NULL when absent */
    char *build;
    char *package;
    char desc[256];               /* one-line description, from "desc = ..." */
    char *depends[MAX_DEPENDS];   /* package names, from "depends = ..." */
    int ndepends;
    char *install;                /* install script, a source file name, from "install = ..." */
    char *makedepends[MAX_DEPENDS];  /* needed only to build, from "makedepends = ..." */
    int nmakedepends;
};

#define JOIN(dst, a, b)                                                   \
    do {                                                                  \
        if (path_join((dst), (a), (b)) < 0) {                             \
            fputs("paxel: path too long\n", stderr);                      \
            return 1;                                                     \
        }                                                                 \
    } while (0)

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = '\0';
    return s;
}

static void free_recipe(struct recipe *r)
{
    free(r->prepare);
    free(r->build);
    free(r->package);
    free(r->install);
    for (int i = 0; i < r->ndepends; i++)
        free(r->depends[i]);
    for (int i = 0; i < r->nmakedepends; i++)
        free(r->makedepends[i]);
    free(r);
}

static int append_text(char **buf, const char *line)
{
    size_t old = strlen(*buf), add = strlen(line);
    char *n = realloc(*buf, old + add + 2);
    if (!n)
        return -1;
    memcpy(n + old, line, add);
    n[old + add] = '\n';
    n[old + add + 1] = '\0';
    *buf = n;
    return 0;
}

static const char *url_basename(const char *url)
{
    const char *s = strrchr(url, '/');
    return s ? s + 1 : url;
}

/* "url sha256=<hex>" (sha256 is required) */
static int parse_source(const char *pkgfile, int lineno, const char *val, struct source *s)
{
    char opt[128] = "", extra[2];
    int n = sscanf(val, "%4095s %127s", s->url, opt);
    if (n < 1) {
        fprintf(stderr, "paxel: %s:%d: source needs a URL\n", pkgfile, lineno);
        return -1;
    }
    if (sscanf(val, "%*s %*s %1s", extra) == 1) {
        fprintf(stderr, "paxel: %s:%d: too many fields in source\n", pkgfile, lineno);
        return -1;
    }

    /* every source must be pinned by a sha256 of its contents */
    if (strncmp(opt, "sha256=", 7) != 0) {
        fprintf(stderr, "paxel: %s:%d: a source needs sha256=<64 hex digits>\n", pkgfile, lineno);
        return -1;
    }
    if (strlen(opt + 7) != 64 || strspn(opt + 7, "0123456789abcdefABCDEF") != 64) {
        fprintf(stderr, "paxel: %s:%d: sha256 must be 64 hex digits\n", pkgfile, lineno);
        return -1;
    }
    snprintf(s->sha256, sizeof s->sha256, "%s", opt + 7);

    s->is_local = !repo_is_url(s->url);
    if (s->is_local && s->url[0] != '/') {
        /* a relative local path is relative to the directory of PKGFILE */
        char dir[PATH_MAX_LEN], joined[PATH_MAX_LEN];
        const char *slash = strrchr(pkgfile, '/');
        if (slash) {
            size_t len = (size_t)(slash - pkgfile);
            if (len >= sizeof dir)
                len = sizeof dir - 1;
            memcpy(dir, pkgfile, len);
            dir[len] = '\0';
        } else {
            snprintf(dir, sizeof dir, "%s", ".");
        }
        if (path_join(joined, dir, s->url) < 0) {
            fprintf(stderr, "paxel: %s:%d: path too long\n", pkgfile, lineno);
            return -1;
        }
        snprintf(s->url, sizeof s->url, "%s", joined);
    }

    const char *file = url_basename(s->url);
    if (!valid_name(file)) {
        fprintf(stderr, "paxel: %s:%d: cannot derive a file name from '%s'\n",
                pkgfile, lineno, s->url);
        return -1;
    }
    snprintf(s->file, sizeof s->file, "%s", file);
    return 0;
}

/* Reads the [name] section of pkgfile into r. */
static int load_recipe(const char *pkgfile, const char *name, struct recipe *r)
{
    FILE *f = fopen(pkgfile, "r");
    if (!f) {
        fprintf(stderr, "paxel: cannot open %s: %s\n", pkgfile, strerror(errno));
        return -1;
    }

    char line[MAX_LINE];
    int lineno = 0, in_section = 0, found = 0, rc = 0;
    char **block = NULL;

    while (rc == 0 && fgets(line, sizeof line, f)) {
        lineno++;
        size_t len = strlen(line);
        if (len && line[len - 1] != '\n' && !feof(f)) {
            fprintf(stderr, "paxel: %s:%d: line too long\n", pkgfile, lineno);
            rc = -1;
            break;
        }
        line[strcspn(line, "\n")] = '\0';

        /* inside a block: keep the text as written, until a lone "}" */
        if (block) {
            char probe[MAX_LINE];
            snprintf(probe, sizeof probe, "%s", line);
            if (!strcmp(trim(probe), "}")) {
                block = NULL;
                continue;
            }
            if (append_text(block, line) < 0) {
                fputs("paxel: out of memory\n", stderr);
                rc = -1;
            }
            continue;
        }

        char *s = trim(line);
        if (!*s || *s == '#')
            continue;

        if (*s == '[') {
            char *end = strchr(s, ']');
            if (!end || trim(end + 1)[0] != '\0') {
                fprintf(stderr, "paxel: %s:%d: malformed section header\n", pkgfile, lineno);
                rc = -1;
                break;
            }
            *end = '\0';
            in_section = strcmp(trim(s + 1), name) == 0;
            found |= in_section;
            continue;
        }
        if (!in_section)
            continue;

        /* block opening: "prepare {", "build {" or "package {" */
        size_t slen = strlen(s);
        if (slen && s[slen - 1] == '{') {
            s[slen - 1] = '\0';
            char *key = trim(s);
            char **slot = NULL;
            if (!strcmp(key, "prepare"))
                slot = &r->prepare;
            else if (!strcmp(key, "build"))
                slot = &r->build;
            else if (!strcmp(key, "package"))
                slot = &r->package;
            if (!slot) {
                fprintf(stderr, "paxel: %s:%d: unknown block '%s'\n", pkgfile, lineno, key);
                rc = -1;
                break;
            }
            if (*slot) {
                fprintf(stderr, "paxel: %s:%d: duplicate '%s' block\n", pkgfile, lineno, key);
                rc = -1;
                break;
            }
            *slot = strdup("");
            if (!*slot) {
                rc = -1;
                break;
            }
            block = slot;
            continue;
        }

        char *eq = strchr(s, '=');
        if (!eq) {
            fprintf(stderr, "paxel: %s:%d: expected 'key = value' or 'block {'\n", pkgfile, lineno);
            rc = -1;
            break;
        }
        *eq = '\0';
        char *key = trim(s);
        char *val = trim(eq + 1);

        if (!strcmp(key, "version")) {
            if (strlen(val) >= sizeof r->version || !valid_name(val)) {
                fprintf(stderr, "paxel: %s:%d: invalid version '%s'\n", pkgfile, lineno, val);
                rc = -1;
            } else {
                strcpy(r->version, val);
            }
        } else if (!strcmp(key, "source")) {
            if (r->nsources >= MAX_SOURCES) {
                fprintf(stderr, "paxel: %s:%d: more than %d sources\n", pkgfile, lineno, MAX_SOURCES);
                rc = -1;
            } else if (parse_source(pkgfile, lineno, val, &r->sources[r->nsources]) == 0) {
                r->nsources++;
            } else {
                rc = -1;
            }
        } else if (!strcmp(key, "desc")) {
            if (strlen(val) >= sizeof r->desc) {
                fprintf(stderr, "paxel: %s:%d: desc is longer than %zu characters\n",
                        pkgfile, lineno, sizeof r->desc - 1);
                rc = -1;
            } else {
                snprintf(r->desc, sizeof r->desc, "%s", val);
            }
        } else if (!strcmp(key, "depends") || !strcmp(key, "makedepends")) {
            /* makedepends is kept apart: build installs it, and it is not
             * written to the archive's depends file */
            int make = key[0] == 'm';
            char **list = make ? r->makedepends : r->depends;
            int *count = make ? &r->nmakedepends : &r->ndepends;
            char copy[MAX_LINE], *save = NULL;
            snprintf(copy, sizeof copy, "%s", val);
            for (char *tok = strtok_r(copy, " \t", &save); tok && rc == 0;
                 tok = strtok_r(NULL, " \t", &save)) {
                if (!valid_name(tok)) {
                    fprintf(stderr, "paxel: %s:%d: bad %s name '%s'\n", pkgfile, lineno, key, tok);
                    rc = -1;
                } else if (*count >= MAX_DEPENDS) {
                    fprintf(stderr, "paxel: %s:%d: more than %d %s entries\n", pkgfile, lineno, MAX_DEPENDS, key);
                    rc = -1;
                } else if (!(list[*count] = strdup(tok))) {
                    fputs("paxel: out of memory\n", stderr);
                    rc = -1;
                } else {
                    (*count)++;
                }
            }
        } else if (!strcmp(key, "install")) {
            if (!*val || strchr(val, '/') || !strcmp(val, ".") || !strcmp(val, "..")) {
                fprintf(stderr, "paxel: %s:%d: install must be a plain file name, got '%s'\n",
                        pkgfile, lineno, val);
                rc = -1;
            } else if (r->install) {
                fprintf(stderr, "paxel: %s:%d: install is given twice\n", pkgfile, lineno);
                rc = -1;
            } else if (!(r->install = strdup(val))) {
                fputs("paxel: out of memory\n", stderr);
                rc = -1;
            }
        } else {
            fprintf(stderr, "paxel: %s:%d: unknown key '%s'\n", pkgfile, lineno, key);
            rc = -1;
        }
    }
    fclose(f);

    if (rc == 0 && block) {
        fprintf(stderr, "paxel: %s: unterminated block (missing '}')\n", pkgfile);
        rc = -1;
    }
    if (rc == 0 && !found) {
        fprintf(stderr, "paxel: no [%s] section in %s\n", name, pkgfile);
        rc = -1;
    }
    if (rc == 0 && !r->version[0]) {
        fprintf(stderr, "paxel: [%s] in %s needs a 'version'\n", name, pkgfile);
        rc = -1;
    }
    if (rc == 0 && !r->package) {
        fprintf(stderr, "paxel: [%s] in %s needs a 'package { }' block\n", name, pkgfile);
        rc = -1;
    }
    return rc;
}

static int rm_tree(const char *path)
{
    char *argv[] = {"rm", "-rf", (char *)path, NULL};
    return run_cmd(NULL, argv, NULL);
}

/* out must hold at least 65 bytes */
static int read_hash(const char *path, char *out)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    int ok = fscanf(f, "%64s", out) == 1 && strlen(out) == 64;
    fclose(f);
    return ok ? 0 : -1;
}

/* Replace the INDEX line for name+version (if any) and append the new one.
 * Other lines and comments are kept as they are. */
static int update_index(const char *index_path, const char *name, const char *version,
                        const char *sha256, const char *file, const char *desc)
{
    char tmp[PATH_MAX_LEN];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", index_path) >= (int)sizeof tmp)
        return -1;

    FILE *in = fopen(index_path, "r");
    FILE *out = fopen(tmp, "w");
    if (!out) {
        fprintf(stderr, "paxel: %s: %s\n", tmp, strerror(errno));
        if (in)
            fclose(in);
        return -1;
    }

    if (!in)
        fputs("# name version sha256 file [description]\n", out);
    else {
        char line[512];
        while (fgets(line, sizeof line, in)) {
            char n[128], v[128];
            if (line[0] != '#' && sscanf(line, "%127s %127s", n, v) == 2 &&
                strcmp(n, name) == 0 && strcmp(v, version) == 0)
                continue;
            fputs(line, out);
            size_t len = strlen(line);
            if (len && line[len - 1] != '\n')
                fputc('\n', out);
        }
        fclose(in);
    }

    fprintf(out, "%s %s %s %s%s%s\n", name, version, sha256, file, desc[0] ? " " : "", desc);
    if (fclose(out) != 0)
        return -1;
    return rename(tmp, index_path);
}

/* Turns path into an absolute path (based on the current directory). */
static int absolute_path(const char *in, char *out, size_t n)
{
    if (in[0] == '/')
        return snprintf(out, n, "%s", in) < (int)n ? 0 : -1;

    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof cwd))
        return -1;
    return snprintf(out, n, "%s/%s", cwd, in) < (int)n ? 0 : -1;
}

static int is_tarball(const char *file)
{
    return strstr(file, ".tar") != NULL || strstr(file, ".tgz") != NULL;
}

/* Runs one block with sh -e -c, in src/, with the PAXEL_* variables set.
 * Output goes to log_path; on failure the end of the log is shown. With -v
 * the output is shown live instead. Prints its own error message. */
static int run_block(const char *label, const char *body, const struct config *c,
                     const char *name, const char *version, const char *src,
                     const char *stage, const char *log_path)
{
    char abs_src[PATH_MAX_LEN];
    if (absolute_path(src, abs_src, sizeof abs_src) < 0)
        return -1;

    char e_src[PATH_MAX_LEN + 16], e_stage[PATH_MAX_LEN + 16], e_prefix[PATH_MAX_LEN + 16];
    char e_name[256 + 16], e_version[128 + 16], e_cflags[2 * PATH_MAX_LEN + 96];
    snprintf(e_src, sizeof e_src, "PAXEL_SRC=%s", src);
    snprintf(e_stage, sizeof e_stage, "PAXEL_STAGE=%s", stage);
    snprintf(e_prefix, sizeof e_prefix, "PAXEL_PREFIX=%s", c->prefix);
    snprintf(e_name, sizeof e_name, "PAXEL_NAME=%s", name);
    snprintf(e_version, sizeof e_version, "PAXEL_VERSION=%s", version);
    /* Reproducible builds: the build directory is written into debug info,
     * so map it to a fixed path and pin the timestamps. */
    snprintf(e_cflags, sizeof e_cflags, "CFLAGS=-O2 -g -ffile-prefix-map=%s=/paxel/src",
             abs_src);

    const char *envs[] = {e_src, e_stage, e_prefix, e_name, e_version,
                          e_cflags, "SOURCE_DATE_EPOCH=0", NULL};
    char *argv[] = {"sh", "-e", "-c", (char *)body, NULL};

    return ui_run(label, src, argv, envs, log_path, NULL, -1) < 0 ? -1 : 0;
}

/* Finds the directory that build writes repo's archives and INDEX into. A source
 * named repo uses its own location (INDEX sits directly in it); otherwise the
 * mirror's <repo> folder is used. Sets *is_source when a source was used. */
static int build_dest(const struct config *c, const char *repo, char *out, int *is_source)
{
    for (int i = 0; i < c->nsources; i++) {
        if (strcmp(c->sources[i].name, repo) != 0)
            continue;
        if (repo_is_url(c->sources[i].location)) {
            fprintf(stderr, "paxel: source %s is a URL: build writes into it, so it must be a local directory\n",
                    repo);
            return -1;
        }
        if (snprintf(out, PATH_MAX_LEN, "%s", c->sources[i].location) >= PATH_MAX_LEN) {
            fputs("paxel: path too long\n", stderr);
            return -1;
        }
        *is_source = 1;
        return 0;
    }
    *is_source = 0;
    if (!c->repo[0]) {
        fprintf(stderr, "paxel: build needs a local repository: set 'mirror = ...' in [core], "
                "or 'source = %s = <directory>' in [repos]\n", repo);
        return -1;
    }
    if (repo_is_url(c->repo)) {
        fputs("paxel: build writes into the repository, so PAXEL_MIRROR must be a local directory\n",
              stderr);
        return -1;
    }
    if (path_join(out, c->repo, repo) < 0) {
        fputs("paxel: path too long\n", stderr);
        return -1;
    }
    return 0;
}

/* Makes sure the REPOS file at the repository root lists repo. */
static int repos_add(const struct config *c, const char *repo)
{
    char list_path[PATH_MAX_LEN];
    if (path_join(list_path, c->repo, "REPOS") < 0)
        return -1;
    char names[MAX_REPOS][128];
    int n = 0;
    if (file_exists(list_path)) {
        n = repos_read(list_path, names);
        if (n < 0)
            return -1;
    }
    for (int i = 0; i < n; i++)
        if (strcmp(names[i], repo) == 0)
            return 0;
    if (n >= MAX_REPOS) {
        fputs("paxel: too many repositories\n", stderr);
        return -1;
    }
    FILE *f = fopen(list_path, "a");
    if (!f) {
        fprintf(stderr, "paxel: %s: %s\n", list_path, strerror(errno));
        return -1;
    }
    fprintf(f, "%s\n", repo);
    if (fclose(f) != 0) {
        fprintf(stderr, "paxel: %s: %s\n", list_path, strerror(errno));
        return -1;
    }
    return 0;
}

static int build_package(const struct config *c, const char *name, const char *repo,
                         const char *repo_dir, int is_source, struct recipe *r)
{
    char pkg_file[256], base_name[256];
    if (snprintf(pkg_file, sizeof pkg_file, "%s-%s.pkg.list.tar.zst", name, r->version) >= (int)sizeof pkg_file ||
        snprintf(base_name, sizeof base_name, "%s-%s", name, r->version) >= (int)sizeof base_name)
        return 1;

    char build_root[PATH_MAX_LEN], base[PATH_MAX_LEN], src[PATH_MAX_LEN];
    char dest[PATH_MAX_LEN], files[PATH_MAX_LEN], hashfile[PATH_MAX_LEN];
    char pkg_path[PATH_MAX_LEN], index[PATH_MAX_LEN], abs_files[PATH_MAX_LEN];

    JOIN(build_root, c->root, "build");
    JOIN(base, build_root, base_name);
    JOIN(src, base, "src");
    JOIN(dest, base, "dest");
    JOIN(files, dest, "files");
    JOIN(hashfile, base, "sha256");
    JOIN(pkg_path, repo_dir, pkg_file);
    JOIN(index, repo_dir, "INDEX");

    if (mkdir_p(c->cache, 0755) < 0 || mkdir_p(build_root, 0755) < 0 || mkdir_p(repo_dir, 0755) < 0) {
        fprintf(stderr, "paxel: cannot create directories under %s: %s\n", c->root, strerror(errno));
        return 1;
    }

    /* 1. fresh build tree */
    rm_tree(base);
    if (mkdir_p(src, 0755) < 0 || mkdir_p(files, 0755) < 0) {
        fprintf(stderr, "paxel: cannot create %s: %s\n", base, strerror(errno));
        return 1;
    }
    if (absolute_path(files, abs_files, sizeof abs_files) < 0) {
        fputs("paxel: cannot make staging path absolute\n", stderr);
        return 1;
    }

    /* Steps shown as [n/total]: one per source, one per block, then pack. */
    int total = r->nsources + (r->prepare ? 1 : 0) + (r->build ? 1 : 0) + 1 + 1;
    int step = 0;
    char label[400];

    /* 2. sources: fetch (cached), verify, then unpack or copy into src/.
     *    Upstream sources live in <root>/sources, apart from <root>/cache, which
     *    holds repository INDEX and package files. The same file name in both
     *    would otherwise overwrite each other. */
    char sources_dir[PATH_MAX_LEN];
    JOIN(sources_dir, c->root, "sources");
    if (mkdir_p(sources_dir, 0755) < 0) {
        fprintf(stderr, "paxel: cannot create %s: %s\n", sources_dir, strerror(errno));
        return 1;
    }
    for (int i = 0; i < r->nsources; i++) {
        struct source *s = &r->sources[i];
        char cache_file[PATH_MAX_LEN], dst[PATH_MAX_LEN];
        JOIN(cache_file, sources_dir, s->file);
        JOIN(dst, src, s->file);
        step++;

        if (s->is_local) {
            /* local file: always copied, so edits to it are picked up */
            snprintf(label, sizeof label, "[%d/%d] copy %s", step, total, s->file);
            char *cp_local[] = {"cp", "-f", s->url, cache_file, NULL};
            if (run_cmd(NULL, cp_local, NULL) < 0) {
                printf("%s\xe2\x9c\x97%s %s\n", col_red, col_reset, label); /* ✗ */
                fprintf(stderr, "%spaxel:%s cannot copy local source %s\n", col_red, col_reset, s->url);
                return 1;
            }
            printf("%s\xe2\x9c\x93%s %s\n", col_green, col_reset, label);   /* ✓ */
        } else if (!file_exists(cache_file)) {
            snprintf(label, sizeof label, "[%d/%d] fetch %s", step, total, s->file);
            if (fetch_url_labeled(s->url, cache_file, label) < 0) {
                unlink(cache_file);
                return 1;
            }
        } else {
            printf("%s\xe2\x9c\x93%s [%d/%d] cached %s\n", col_green, col_reset, step, total, s->file);   /* ✓ */
        }

        if (s->sha256[0] && verify_sha256(cache_file, s->sha256) < 0) {
            fprintf(stderr, "paxel: checksum mismatch for %s\n", s->file);
            unlink(cache_file);
            return 1;
        }

        if (is_tarball(s->file)) {
            char *tar_x[] = {"tar", "-xf", cache_file, "--strip-components=1", "-C", src, NULL};
            if (run_cmd(NULL, tar_x, NULL) < 0) {
                fprintf(stderr, "paxel: extracting %s failed\n", s->file);
                return 1;
            }
        } else {
            char *cp[] = {"cp", "-f", cache_file, dst, NULL};
            if (run_cmd(NULL, cp, NULL) < 0) {
                fprintf(stderr, "paxel: copying %s failed\n", s->file);
                return 1;
            }
        }
    }

    /* 3. blocks, in order. A failing block stops the build. */
    char log_path[PATH_MAX_LEN];
    if (r->prepare) {
        JOIN(log_path, base, "prepare.log");
        snprintf(label, sizeof label, "[%d/%d] prepare %s %s", ++step, total, name, r->version);
        if (run_block(label, r->prepare, c, name, r->version, src, abs_files, log_path) < 0)
            return 1;
    }
    if (r->build) {
        JOIN(log_path, base, "build.log");
        snprintf(label, sizeof label, "[%d/%d] build %s %s", ++step, total, name, r->version);
        if (run_block(label, r->build, c, name, r->version, src, abs_files, log_path) < 0)
            return 1;
    }
    JOIN(log_path, base, "package.log");
    snprintf(label, sizeof label, "[%d/%d] package %s %s", ++step, total, name, r->version);
    if (run_block(label, r->package, c, name, r->version, src, abs_files, log_path) < 0)
        return 1;

    /* the dependency list goes into the archive next to files/; paxel install reads it */
    char deps_file[PATH_MAX_LEN];
    JOIN(deps_file, dest, "depends");
    FILE *df = fopen(deps_file, "w");
    if (!df) {
        fprintf(stderr, "paxel: cannot write %s: %s\n", deps_file, strerror(errno));
        return 1;
    }
    for (int i = 0; i < r->ndepends; i++)
        fprintf(df, "%s\n", r->depends[i]);
    if (fclose(df) != 0) {
        fprintf(stderr, "paxel: cannot write %s: %s\n", deps_file, strerror(errno));
        return 1;
    }

    /* 4. pack dest/files/ and dest/depends as <name>-<version>.pkg.list.tar.zst.
     *    The archive root is files/ and depends, which is what paxel install expects. */
    JOIN(log_path, base, "pack.log");
    snprintf(label, sizeof label, "[%d/%d] pack %s", ++step, total, pkg_file);
    /* Fixed order, timestamps and owners, so the same build always produces
     * the same archive and checksum. zstd writes no file name or time. */
    /* the install script, if the recipe has one, is copied from the sources
     * into dest/install and goes into the archive root too */
    if (r->install) {
        char src_install[PATH_MAX_LEN], dest_install[PATH_MAX_LEN];
        JOIN(src_install, src, r->install);
        JOIN(dest_install, dest, "install");
        if (!file_exists(src_install)) {
            fprintf(stderr, "paxel: install script '%s' is not one of the sources\n", r->install);
            return 1;
        }
        char *cp_install[] = {"cp", "-f", src_install, dest_install, NULL};
        if (run_cmd(NULL, cp_install, NULL) < 0) {
            fprintf(stderr, "paxel: cannot copy install script '%s'\n", r->install);
            return 1;
        }
    }
    char *tar_c[16] = {"tar", "--sort=name", "--mtime=@0", "--owner=0", "--group=0",
                       "--numeric-owner", "--zstd", "-cf", pkg_path, "-C", dest, "files", "depends"};
    int ntar = 13;
    if (r->install)
        tar_c[ntar++] = "install";
    tar_c[ntar] = NULL;
    if (ui_run(label, NULL, tar_c, NULL, log_path, NULL, -1) < 0)
        return 1;

    /* 5. checksum and index entry */
    char *sha_argv[] = {"sha256sum", pkg_path, NULL};
    char sha[65];
    if (run_cmd_io(NULL, sha_argv, NULL, hashfile) < 0 || read_hash(hashfile, sha) < 0) {
        fputs("paxel: could not compute checksum\n", stderr);
        return 1;
    }
    if (!is_source && repos_add(c, repo) < 0)
        return 1;
    if (update_index(index, name, r->version, sha, pkg_file, r->desc) < 0) {
        fputs("paxel: could not update INDEX\n", stderr);
        return 1;
    }

    printf("%s\xe2\x9c\x93 built%s %s %s %s->%s %s\n", col_green, col_reset, name, r->version,
           col_dim, col_reset, pkg_path);   /* ✓ */
    printf("  %ssha256 %s%s\n", col_dim, sha, col_reset);
    return 0;
}

/* pkgs/<repo>/<name>/PKGFILE, relative to the current directory */
static int pkgfile_in(const char *repo, const char *name, char *out)
{
    char dir[PATH_MAX_LEN], pkgdir[PATH_MAX_LEN];
    if (path_join(dir, "pkgs", repo) < 0 || path_join(pkgdir, dir, name) < 0 ||
        path_join(out, pkgdir, PKGFILE_NAME) < 0) {
        fputs("paxel: path too long\n", stderr);
        return -1;
    }
    return 0;
}

/* Finds the PKGFILE for spec. "repo/name" names it directly; a bare "name" is
 * searched for in every repo under pkgs/ and must be in exactly one of them. */
static int find_pkgfile(const char *spec, char *out, char *repo_out)
{
    const char *slash = strchr(spec, '/');
    if (slash) {
        char repo[128], name[128];
        size_t rl = (size_t)(slash - spec);
        if (rl == 0 || rl >= sizeof repo || strlen(slash + 1) >= sizeof name) {
            fprintf(stderr, "paxel: bad package name '%s'\n", spec);
            return -1;
        }
        memcpy(repo, spec, rl);
        repo[rl] = '\0';
        snprintf(name, sizeof name, "%s", slash + 1);
        if (!valid_name(repo) || !valid_name(name)) {
            fprintf(stderr, "paxel: bad package name '%s'\n", spec);
            return -1;
        }
        if (pkgfile_in(repo, name, out) < 0)
            return -1;
        snprintf(repo_out, 256, "%s", repo);
        if (!file_exists(out)) {
            fprintf(stderr, "paxel: no package %s in pkgs/%s\n", name, repo);
            return -1;
        }
        return 0;
    }

    if (!valid_name(spec)) {
        fprintf(stderr, "paxel: bad package name '%s'\n", spec);
        return -1;
    }
    DIR *d = opendir("pkgs");
    if (!d) {
        fprintf(stderr, "paxel: cannot read pkgs: %s\n", strerror(errno));
        return -1;
    }
    char found_repo[256] = "", other[256] = "";
    int matches = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        char candidate[PATH_MAX_LEN];
        if (de->d_name[0] == '.' || !valid_name(de->d_name))
            continue;
        if (pkgfile_in(de->d_name, spec, candidate) < 0)
            break;
        if (!file_exists(candidate))
            continue;
        if (matches == 0) {
            snprintf(found_repo, sizeof found_repo, "%s", de->d_name);
            snprintf(out, PATH_MAX_LEN, "%s", candidate);
        } else if (matches == 1) {
            snprintf(other, sizeof other, "%s", de->d_name);
        }
        matches++;
    }
    closedir(d);
    if (matches == 1)
        snprintf(repo_out, 256, "%s", found_repo);

    if (matches == 0) {
        fprintf(stderr, "paxel: no package %s under pkgs/\n", spec);
        return -1;
    }
    if (matches > 1) {
        fprintf(stderr, "paxel: %s is in more than one repo (%s, %s); use repo/%s\n",
                spec, found_repo, other, spec);
        return -1;
    }
    return 0;
}

int cmd_build(const struct config *c, const char *spec)
{
    char pkgfile[PATH_MAX_LEN], repo[256];
    if (find_pkgfile(spec, pkgfile, repo) < 0)
        return 1;
    /* the package name is the part after any "repo/" */
    const char *slash = strrchr(spec, '/');
    const char *name = slash ? slash + 1 : spec;

    char out_dir[PATH_MAX_LEN];
    int is_source = 0;
    if (build_dest(c, repo, out_dir, &is_source) < 0)
        return 1;
    if (!path_under_home(c->root) && !path_writable(c->root)) {
        fprintf(stderr, "paxel: PAXEL_ROOT %s is outside your home directory and cannot be "
                "written to: sudo is needed to build there\n", c->root);
        return 1;
    }
    if (!path_under_home(out_dir) && !path_writable(out_dir)) {
        fprintf(stderr, "paxel: %s is outside your home directory and cannot be "
                "written to: sudo is needed to build there\n", out_dir);
        return 1;
    }

    struct recipe *r = calloc(1, sizeof *r);
    if (!r) {
        fputs("paxel: out of memory\n", stderr);
        return 1;
    }
    int rc = 1;
    if (load_recipe(pkgfile, name, r) == 0) {
        /* makedepends are installed from the repositories before the build starts.
         * made_here marks the ones this run installed, so cleanup removes only those. */
        int made_here[MAX_DEPENDS] = {0};
        rc = 0;
        for (int i = 0; i < r->nmakedepends && rc == 0; i++) {
            int got = install_dependency(c, r->makedepends[i], "makedepend", 0);
            if (got < 0)
                rc = 1;
            else if (got == 1)
                made_here[i] = 1;
        }
        if (rc == 0)
            rc = build_package(c, name, repo, out_dir, is_source, r);

        /* runs whether or not the build worked; last installed, first removed */
        if (!paxel_keep_makedepends) {
            for (int i = r->nmakedepends - 1; i >= 0; i--) {
                if (!made_here[i])
                    continue;
                if (remove_installed(c, r->makedepends[i]) < 0)
                    fprintf(stderr, "paxel: could not remove makedepend %s\n", r->makedepends[i]);
                else
                    printf("%s\xe2\x9c\x93%s removed makedepend %s\n", col_green, col_reset,
                           r->makedepends[i]);   /* ✓ */
            }
        }
    }
    free_recipe(r);
    return rc;
}

/* 1 when the repository's INDEX lists this version of name and its archive
 * exists, 0 when it does not, -1 when the recipe cannot be read. */
static int already_built(const struct config *c, const char *repo, const char *name,
                         const char *pkgfile)
{
    struct recipe *r = calloc(1, sizeof *r);
    if (!r)
        return -1;
    if (load_recipe(pkgfile, name, r) != 0) {
        free_recipe(r);
        return -1;
    }
    int state = 0;
    char repo_dir[PATH_MAX_LEN], index[PATH_MAX_LEN];
    int is_source;
    if (build_dest(c, repo, repo_dir, &is_source) == 0 && path_join(index, repo_dir, "INDEX") == 0 &&
        file_exists(index)) {
        struct entry e;
        char archive[PATH_MAX_LEN];
        if (repo_lookup(index, name, r->version, &e) == 0 &&
            path_join(archive, repo_dir, e.file) == 0 && file_exists(archive))
            state = 1;
    }
    free_recipe(r);
    return state;
}

int cmd_build_all(const struct config *c)
{
    DIR *top = opendir("pkgs");
    if (!top) {
        fprintf(stderr, "paxel: cannot read pkgs: %s\n", strerror(errno));
        return 1;
    }
    int built = 0, skipped = 0, failed = 0;
    struct dirent *rde;
    while ((rde = readdir(top)) != NULL) {
        if (rde->d_name[0] == '.' || !valid_name(rde->d_name))
            continue;
        char repo_dir[PATH_MAX_LEN], out_dir[PATH_MAX_LEN];
        if (path_join(repo_dir, "pkgs", rde->d_name) < 0)
            continue;
        int is_source;
        if (build_dest(c, rde->d_name, out_dir, &is_source) < 0) {
            failed++;
            continue;
        }
        DIR *rd = opendir(repo_dir);
        if (!rd)
            continue;
        struct dirent *nde;
        while ((nde = readdir(rd)) != NULL) {
            if (nde->d_name[0] == '.' || !valid_name(nde->d_name))
                continue;
            char pkgfile[PATH_MAX_LEN], spec[256];
            if (pkgfile_in(rde->d_name, nde->d_name, pkgfile) < 0 || !file_exists(pkgfile))
                continue;
            if (snprintf(spec, sizeof spec, "%s/%s", rde->d_name, nde->d_name) >= (int)sizeof spec)
                continue;
            int state = already_built(c, rde->d_name, nde->d_name, pkgfile);
            if (state < 0) {
                fprintf(stderr, "paxel: cannot read the recipe for %s\n", spec);
                failed++;
            } else if (state == 1) {
                printf("%s\xe2\x9c\x93%s %s already built\n", col_green, col_reset, spec);   /* ✓ */
                skipped++;
            } else if (cmd_build(c, spec) == 0) {
                built++;
            } else {
                fprintf(stderr, "paxel: build of %s failed\n", spec);
                failed++;
            }
        }
        closedir(rd);
    }
    closedir(top);
    printf("%s==>%s %d built, %d already built, %d failed\n", col_blue, col_reset, built, skipped, failed);
    return failed ? 1 : 0;
}
