#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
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

#define USAGE                                                             \
    "usage: paxel <command> [args]\n"                                     \
    "  install [repo/]<name>[@version]  download, verify and install a package\n" \
    "  uninstall <name>          uninstall an installed package\n"         \
    "  update  [name]            list upgrades and, after asking, install them\n" \
    "  sync [--offline]          save the indexes; --offline also downloads every package\n" \
    "  list                      list installed packages\n"                 \
    "  build   [repo/]<name>     build a package from upstream source into PAXEL_MIRROR\n" \
    "  build   --all             build every package in pkgs/ that is not built yet\n" \
    "  search  [text]            list repository packages whose name contains text\n" \
    "  help                      show this message\n"                       \
    "\n"                                                                  \
    "options:\n"                                                          \
    "  -v, --verbose  show the full output of build steps\n"              \
    "  -f, --force    reinstall even if this version is already installed\n" \
    "  -y, --yes      answer yes to questions, such as the update prompt\n"    \
    "  --keep-makedepends  build: leave the makedepends it installed in place\n" \
    "\n"                                                                  \
    "environment:\n"                                                      \
    "  PAXEL_MIRROR   repository directory or http(s):// URL (required, or set\n" \
    "                 'mirror = ...' in $XDG_CONFIG_HOME/paxel/paxel.conf)\n"    \
    "  PAXEL_PREFIX   install prefix (default: $HOME/.local)\n"            \
    "  PAXEL_ROOT     state directory (default: $HOME/.paxel)\n"

#define JOIN(dst, a, b)                                                   \
    do {                                                                  \
        if (path_join((dst), (a), (b)) < 0) {                             \
            fputs("paxel: path too long\n", stderr);                      \
            return 1;                                                     \
        }                                                                 \
    } while (0)

/* ---------- configuration ---------- */

static int load_dir(char *dst, const char *env, const char *home_suffix)
{
    const char *home = getenv("HOME");
    int n;

    if (env)
        n = snprintf(dst, PATH_MAX_LEN, "%s", env);
    else if (home)
        n = snprintf(dst, PATH_MAX_LEN, "%s/%s", home, home_suffix);
    else {
        fputs("paxel: HOME is not set; set PAXEL_PREFIX and PAXEL_ROOT\n", stderr);
        return -1;
    }
    if (n < 0 || n >= PATH_MAX_LEN) {
        fputs("paxel: path too long\n", stderr);
        return -1;
    }
    return 0;
}

static char *cfg_trim(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = '\0';
    return s;
}

/* Reads $XDG_CONFIG_HOME/paxel/paxel.conf (default ~/.config/paxel/paxel.conf).
 * Lines are "key = value"; '#' starts a comment. Sections:
 *   [core]   mirror = <directory or URL>, no_color = true | false
 *   [repos]  enabled = <repository names, separated by spaces or commas>
 * Returns 1 when repo is set, 0 when there is no file or no repo line, -1 on
 * error. *no_color is set only when no_color is given, and c->enabled is
 * filled from the enabled lines. */
static int config_file_read(char *out, size_t n, int *no_color, struct config *c)
{
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char base[PATH_MAX_LEN], dir[PATH_MAX_LEN], path[PATH_MAX_LEN];
    if (xdg && *xdg)
        snprintf(base, sizeof base, "%s", xdg);
    else if (home && *home)
        snprintf(base, sizeof base, "%s/.config", home);
    else
        return 0;
    if (path_join(dir, base, "paxel") < 0 || path_join(path, dir, "paxel.conf") < 0) {
        fputs("paxel: path too long\n", stderr);
        return -1;
    }

    FILE *f = fopen(path, "r");
    if (!f) {
        if (errno == ENOENT)
            return 0;
        fprintf(stderr, "paxel: cannot read %s: %s\n", path, strerror(errno));
        return -1;
    }
    char line[PATH_MAX_LEN];
    int lineno = 0, found = 0, rc = 0;
    char section[16] = "";   /* "core" or "repos" once a [section] line has been read */
    while (rc == 0 && fgets(line, sizeof line, f)) {
        lineno++;
        if (!strchr(line, '\n') && !feof(f)) {
            fprintf(stderr, "paxel: %s:%d: line too long\n", path, lineno);
            rc = -1;
            break;
        }
        char *s = cfg_trim(line);
        if (*s == '\0' || *s == '#')
            continue;
        if (*s == '[') {
            size_t len = strlen(s);
            if (s[len - 1] != ']') {
                fprintf(stderr, "paxel: %s:%d: section name must end with ']'\n", path, lineno);
                rc = -1;
                break;
            }
            s[len - 1] = '\0';
            char *name = cfg_trim(s + 1);
            if (!strcmp(name, "core") || !strcmp(name, "repos")) {
                snprintf(section, sizeof section, "%s", name);
            } else {
                fprintf(stderr, "paxel: %s:%d: unknown section '[%s]' (use [core] or [repos])\n",
                        path, lineno, name);
                rc = -1;
            }
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq) {
            fprintf(stderr, "paxel: %s:%d: expected 'key = value' or '[section]'\n", path, lineno);
            rc = -1;
            break;
        }
        *eq = '\0';
        char *key = cfg_trim(s), *val = cfg_trim(eq + 1);
        if (!strcmp(key, "mirror") || !strcmp(key, "no_color") || !strcmp(key, "enabled") ||
            !strcmp(key, "source")) {
            const char *need = (!strcmp(key, "enabled") || !strcmp(key, "source")) ? "repos" : "core";
            if (strcmp(section, need) != 0) {
                fprintf(stderr, "paxel: %s:%d: '%s' belongs in [%s]\n", path, lineno, key, need);
                rc = -1;
                continue;
            }
        }
        if (!strcmp(key, "mirror")) {
            if (!*val || strlen(val) >= n) {
                fprintf(stderr, "paxel: %s:%d: bad repo value\n", path, lineno);
                rc = -1;
            } else {
                snprintf(out, n, "%s", val);
                found = 1;
            }
        } else if (!strcmp(key, "enabled")) {
            if (!*val || strlen(val) >= sizeof line) {
                fprintf(stderr, "paxel: %s:%d: enabled needs repository names\n", path, lineno);
                rc = -1;
                continue;
            }
            char copy[PATH_MAX_LEN], *save = NULL;
            snprintf(copy, sizeof copy, "%s", val);
            for (char *tok = strtok_r(copy, " \t,", &save); tok && rc == 0;
                 tok = strtok_r(NULL, " \t,", &save)) {
                if (!valid_name(tok)) {
                    fprintf(stderr, "paxel: %s:%d: bad repository name '%s'\n", path, lineno, tok);
                    rc = -1;
                } else if (c->nenabled >= PAXEL_MAX_ENABLED) {
                    fprintf(stderr, "paxel: %s:%d: more than %d enabled repositories\n",
                            path, lineno, PAXEL_MAX_ENABLED);
                    rc = -1;
                } else {
                    snprintf(c->enabled[c->nenabled++], sizeof c->enabled[0], "%s", tok);
                }
            }
        } else if (!strcmp(key, "no_color")) {
            if (!strcmp(val, "true") || !strcmp(val, "yes") || !strcmp(val, "on") || !strcmp(val, "1"))
                *no_color = 1;
            else if (!strcmp(val, "false") || !strcmp(val, "no") || !strcmp(val, "off") || !strcmp(val, "0"))
                *no_color = 0;
            else {
                fprintf(stderr, "paxel: %s:%d: no_color must be true or false\n", path, lineno);
                rc = -1;
            }
        } else if (!strcmp(key, "source")) {
            char *eqs = strchr(val, '=');
            char *sname = eqs ? cfg_trim(val) : val;
            if (eqs) {
                *eqs = '\0';
                sname = cfg_trim(val);
            }
            char *sloc = eqs ? cfg_trim(eqs + 1) : "";
            if (!eqs || !valid_name(sname) || !*sloc || strlen(sloc) >= PATH_MAX_LEN) {
                fprintf(stderr, "paxel: %s:%d: source needs 'name = location'\n", path, lineno);
                rc = -1;
                continue;
            }
            int dup = 0;
            for (int i = 0; i < c->nsources; i++)
                dup = dup || strcmp(c->sources[i].name, sname) == 0;
            if (dup) {
                fprintf(stderr, "paxel: %s:%d: source '%s' is given twice\n", path, lineno, sname);
                rc = -1;
            } else if (c->nsources >= PAXEL_MAX_SOURCES) {
                fprintf(stderr, "paxel: %s:%d: more than %d sources\n", path, lineno, PAXEL_MAX_SOURCES);
                rc = -1;
            } else {
                snprintf(c->sources[c->nsources].name, sizeof c->sources[0].name, "%s", sname);
                snprintf(c->sources[c->nsources].location, sizeof c->sources[0].location, "%s", sloc);
                c->nsources++;
            }
        } else {
            fprintf(stderr, "paxel: %s:%d: unknown key '%s'\n", path, lineno, key);
            rc = -1;
        }
    }
    fclose(f);
    return rc < 0 ? -1 : found;
}

static int config_load(struct config *c, int *no_color)
{
    char file_repo[PATH_MAX_LEN] = "";
    c->nenabled = 0;
    int file_has_repo = config_file_read(file_repo, sizeof file_repo, no_color, c);
    if (file_has_repo < 0)
        return -1;
    /* PAXEL_MIRROR wins over the config file */
    const char *repo = getenv("PAXEL_MIRROR");
    if (!repo || !*repo) {
        if (file_has_repo == 0) {
            if (c->nsources == 0) {
                fputs("paxel: no repository set: set PAXEL_MIRROR, or 'mirror = ...' or a "
                      "'source = ...' in $XDG_CONFIG_HOME/paxel/paxel.conf\n", stderr);
                return -1;
            }
            /* sources only: the main repository is off, so REPOS is not read */
            repo = "";
        } else {
            repo = file_repo;
        }
    }
    if (snprintf(c->repo, sizeof c->repo, "%s", repo) >= (int)sizeof c->repo) {
        fputs("paxel: PAXEL_MIRROR is too long\n", stderr);
        return -1;
    }
    if (load_dir(c->prefix, getenv("PAXEL_PREFIX"), ".local") < 0)
        return -1;
    if (load_dir(c->root, getenv("PAXEL_ROOT"), ".paxel") < 0)
        return -1;
    if (path_join(c->cache, c->root, "cache") < 0 ||
        path_join(c->db, c->root, "db") < 0 ||
        path_join(c->staging, c->root, "staging") < 0) {
        fputs("paxel: path too long\n", stderr);
        return -1;
    }
    return 0;
}

static int ensure_dirs(const struct config *c)
{
    if (mkdir_p(c->cache, 0755) < 0 || mkdir_p(c->db, 0755) < 0 ||
        mkdir_p(c->staging, 0755) < 0) {
        fprintf(stderr, "paxel: cannot create state directories under %s: %s\n",
                c->root, strerror(errno));
        return -1;
    }
    return 0;
}

/* ---------- database: <root>/db/<name> ----------
 * line 1:      "version <v>"
 * other lines: installed file paths, relative to the prefix */

static int db_read_version(const char *path, char *out, size_t n)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;

    char line[256];
    int rc = -1;
    if (fgets(line, sizeof line, f) && strncmp(line, "version ", 8) == 0) {
        line[strcspn(line, "\n")] = '\0';
        strncpy(out, line + 8, n - 1);
        out[n - 1] = '\0';
        rc = 0;
    }
    fclose(f);
    return rc;
}

static int write_manifest(const char *path, const char *version, const char *files_dir)
{
    FILE *f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "paxel: %s: %s\n", path, strerror(errno));
        return -1;
    }
    fprintf(f, "version %s\n", version);
    int rc = list_files(files_dir, f);
    if (fclose(f) != 0)
        rc = -1;
    return rc;
}

static void rm_tree(const char *path)
{
    char *argv[] = {"rm", "-rf", (char *)path, NULL};
    run_cmd(NULL, argv, NULL);
}

/* Deletes every file recorded in the package's manifest, then the manifest. */
static int remove_package(const struct config *c, const char *name)
{
    char db_file[PATH_MAX_LEN];
    if (path_join(db_file, c->db, name) < 0)
        return -1;

    FILE *f = fopen(db_file, "r");
    if (!f) {
        fprintf(stderr, "paxel: '%s' is not installed\n", name);
        return -1;
    }

    char line[PATH_MAX_LEN + 16];
    if (!fgets(line, sizeof line, f) || strncmp(line, "version ", 8) != 0) {
        fclose(f);
        fprintf(stderr, "paxel: corrupt database entry for '%s'\n", name);
        return -1;
    }

    while (fgets(line, sizeof line, f)) {
        char path[PATH_MAX_LEN];
        line[strcspn(line, "\n")] = '\0';
        if (!line[0] || path_join(path, c->prefix, line) < 0)
            continue;
        if (unlink(path) < 0 && errno != ENOENT)
            fprintf(stderr, "paxel: warning: cannot remove %s: %s\n", path, strerror(errno));
    }
    fclose(f);

    if (unlink(db_file) < 0) {
        fprintf(stderr, "paxel: unlink %s: %s\n", db_file, strerror(errno));
        return -1;
    }
    printf("%s\xe2\x9c\x93%s uninstalled %s\n", col_green, col_reset, name);   /* ✓ */
    return 0;
}

/* ---------- commands ---------- */

static int split_spec(const char *spec, char *name, size_t nsz, char *want, size_t wsz,
                      int *has_want)
{
    const char *at = strchr(spec, '@');
    size_t nlen = at ? (size_t)(at - spec) : strlen(spec);

    if (nlen >= nsz || (at && strlen(at + 1) >= wsz))
        return -1;

    memcpy(name, spec, nlen);
    name[nlen] = '\0';
    want[0] = '\0';
    if (at)
        strcpy(want, at + 1);
    *has_want = at != NULL;

    if (!valid_name(name) || (at && !valid_name(want)))
        return -1;
    return 0;
}

#define MAX_INSTALL_DEPTH 16

static int install_one(const struct config *c, const char *spec, int depth);

/* Downloads one archive of repository rel to archive, with a live line. */
static int download_archive(const struct config *c, const char *name, const char *version,
                            const char *rel, const char *archive)
{
    char label[300];
    snprintf(label, sizeof label, "fetch %s %s", name, version);
    char src[PATH_MAX_LEN], log_file[PATH_MAX_LEN];
    int is_url;
    if (repo_locate(c, rel, src, &is_url) < 0) {
        fputs("paxel: path too long\n", stderr);
        return -1;
    }
    if (is_url)
        return fetch_url_labeled(src, archive, label);
    if (snprintf(log_file, sizeof log_file, "%s/%s.fetch.log", c->staging, name) >=
            (int)sizeof log_file) {
        fputs("paxel: path too long\n", stderr);
        return -1;
    }
    char *cp[] = {"cp", "-f", src, (char *)archive, NULL};
    int rc = ui_run(label, NULL, cp, NULL, log_file, NULL, -1);
    unlink(log_file);
    return rc;
}

/* Downloads every archive listed in index that is not already cached with a
 * matching checksum. Returns -1 if any failed. */
static int sync_archives(const struct config *c, const char *repo, const char *index)
{
    char repo_cache[PATH_MAX_LEN];
    if (path_join(repo_cache, c->cache, repo) < 0)
        return -1;
    FILE *f = fopen(index, "r");
    if (!f) {
        fprintf(stderr, "paxel: %s: %s\n", index, strerror(errno));
        return -1;
    }
    int rc = 0;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char name[128], version[128], sha[128], file[128];
        if (line[0] == '#' || sscanf(line, "%127s %127s %127s %127s", name, version, sha, file) != 4)
            continue;
        if (!valid_name(name) || !valid_name(version) || !valid_name(file)) {
            fprintf(stderr, "paxel: bad line in the index of '%s'\n", repo);
            rc = -1;
            continue;
        }
        char archive[PATH_MAX_LEN], rel[PATH_MAX_LEN];
        if (path_join(archive, repo_cache, file) < 0 || path_join(rel, repo, file) < 0) {
            rc = -1;
            continue;
        }
        if (file_exists(archive) && verify_sha256(archive, sha) == 0)
            continue;   /* already downloaded: say nothing */
        if (download_archive(c, name, version, rel, archive) < 0 ||
            verify_sha256(archive, sha) < 0) {
            fprintf(stderr, "paxel: could not download %s %s\n", name, version);
            unlink(archive);
            rc = -1;
        }
    }
    fclose(f);
    return rc;
}

/* Downloads the repository file rel to cache_file. The copy is made under a
 * temporary name first, so a failed download keeps the old copy. */
static int fetch_fresh(const struct config *c, const char *rel, const char *cache_file)
{
    char tmp[PATH_MAX_LEN], log[PATH_MAX_LEN];
    if (snprintf(tmp, sizeof tmp, "%s.new", cache_file) >= (int)sizeof tmp ||
        snprintf(log, sizeof log, "%s.log", tmp) >= (int)sizeof log)
        return -1;
    int fetched;
    char src[PATH_MAX_LEN];
    int is_url;
    if (repo_locate(c, rel, src, &is_url) < 0)
        return -1;
    if (is_url) {
        /* quiet: the caller decides what to say if the mirror is unreachable */
        char *argv[] = {"curl", "-fsSL", "--proto", "=http,https", "-o", tmp, src, NULL};
        fetched = run_cmd_log(NULL, argv, NULL, log);
        unlink(log);
    } else {
        fetched = repo_fetch(c, rel, tmp);
    }
    if (fetched == 0) {
        if (rename(tmp, cache_file) == 0)
            return 0;
        fprintf(stderr, "paxel: rename %s: %s\n", cache_file, strerror(errno));
    }
    unlink(tmp);
    return -1;
}

/* Like fetch_fresh, but when the repository cannot be reached the copy from the
 * last sync is used, with a warning. */
static int fetch_cached(const struct config *c, const char *rel, const char *cache_file,
                        const char *what)
{
    if (fetch_fresh(c, rel, cache_file) == 0)
        return 0;
    if (file_exists(cache_file)) {
        fprintf(stderr, "paxel: warning: could not fetch %s from '%s'; using the copy from the last sync\n",
                what, c->repo);
        return 0;
    }
    fprintf(stderr, "paxel: cannot fetch %s from '%s', and there is no synced copy (run paxel sync)\n",
            what, c->repo);
    return -1;
}

/* Fetches <repo>/INDEX into <cache>/<repo>/INDEX and returns that path. */
static int fetch_repo_index(const struct config *c, const char *repo, char *index_out)
{
    char repo_cache[PATH_MAX_LEN], rel[PATH_MAX_LEN];
    if (path_join(repo_cache, c->cache, repo) < 0 || path_join(rel, repo, "INDEX") < 0 ||
        path_join(index_out, repo_cache, "INDEX") < 0) {
        fputs("paxel: path too long\n", stderr);
        return -1;
    }
    if (mkdir_p(repo_cache, 0755) < 0)
        return -1;
    char what[300];
    snprintf(what, sizeof what, "the index of repository '%s'", repo);
    return fetch_cached(c, rel, index_out, what);
}

/* Reads REPOS for install, search, update and sync. When the config has an
 * enabled line, only those repositories are kept, in REPOS order. An enabled
 * name that REPOS does not list is an error. build does not use this: it reads
 * REPOS itself and adds to it. Returns the count, -1 on error. */
static int repos_load(const struct config *c, const char *path, char names[MAX_REPOS][128])
{
    int n = c->repo[0] ? repos_read(path, names) : 0;
    if (n < 0)
        return n;
    /* sources add their names; one that REPOS already lists replaces it */
    for (int i = 0; i < c->nsources; i++) {
        int listed = 0;
        for (int j = 0; j < n && !listed; j++)
            listed = strcmp(names[j], c->sources[i].name) == 0;
        if (listed)
            continue;
        if (n >= MAX_REPOS) {
            fputs("paxel: too many repositories\n", stderr);
            return -1;
        }
        snprintf(names[n++], 128, "%s", c->sources[i].name);
    }
    if (c->nenabled == 0)
        return n;
    for (int i = 0; i < c->nenabled; i++) {
        int found = 0;
        for (int j = 0; j < n && !found; j++)
            found = strcmp(names[j], c->enabled[i]) == 0;
        if (!found) {
            fprintf(stderr, "paxel: enabled repository '%s' is not in REPOS or [repos] source\n",
                    c->enabled[i]);
            return -1;
        }
    }
    int k = 0;
    for (int j = 0; j < n; j++) {
        int on = 0;
        for (int i = 0; i < c->nenabled && !on; i++)
            on = strcmp(names[j], c->enabled[i]) == 0;
        if (on)
            memmove(names[k++], names[j], 128);
    }
    return k;
}

/* Finds name (at version want, if not empty) in the repositories. repo_only,
 * when set, restricts the search to that repository. Returns 0 found (e and
 * repo_out set), 1 not found, -1 error. Found in more than one repository is
 * an error. */
static int find_in_repos(const struct config *c, const char *repo_only, const char *name,
                         const char *want, struct entry *e, char *repo_out)
{
    char list_path[PATH_MAX_LEN];
    if (path_join(list_path, c->cache, "REPOS") < 0)
        return -1;
    if (c->repo[0] && fetch_cached(c, "REPOS", list_path, "the repository list") < 0)
        return -1;
    char names[MAX_REPOS][128];
    int n = repos_load(c, list_path, names);
    if (n < 0)
        return -1;

    int found = 0;
    for (int i = 0; i < n; i++) {
        if (repo_only && strcmp(repo_only, names[i]) != 0)
            continue;
        char index[PATH_MAX_LEN];
        if (fetch_repo_index(c, names[i], index) < 0)
            return -1;
        struct entry t;
        int r = repo_lookup(index, name, want, &t);
        if (r < 0)
            return -1;
        if (r > 0)
            continue;
        if (found) {
            fprintf(stderr, "paxel: %s is in more than one repository (%s, %s); use repo/%s\n",
                    name, repo_out, names[i], name);
            return -1;
        }
        *e = t;
        snprintf(repo_out, 256, "%.127s", names[i]);
        found = 1;
    }
    return found ? 0 : 1;
}

/* Installs the packages listed in the archive's depends file that the
 * repository has and that are not installed yet. Names the repository does
 * not have (system packages such as glibc) are left alone. */
int install_dependency(const struct config *c, const char *dep, const char *kind, int depth)
{
    if (!valid_name(dep)) {
        fprintf(stderr, "paxel: bad dependency name '%s'\n", dep);
        return -1;
    }
    char db_file[PATH_MAX_LEN];
    if (path_join(db_file, c->db, dep) < 0)
        return -1;
    if (file_exists(db_file))
        return 0;

    struct entry e;
    char dep_repo[256];
    int r = find_in_repos(c, NULL, dep, "", &e, dep_repo);
    if (r < 0)
        return -1;
    if (r > 0)
        return 0;   /* not in any repository: the system must provide it */
    if (depth >= MAX_INSTALL_DEPTH) {
        fprintf(stderr, "paxel: dependencies nested more than %d deep (at %s)\n",
                MAX_INSTALL_DEPTH, dep);
        return -1;
    }
    if (install_one(c, dep, depth + 1) != 0) {
        fprintf(stderr, "paxel: cannot install %s %s\n", kind, dep);
        return -1;
    }
    printf("%s\xe2\x9c\x93%s %s %s\n", col_green, col_reset, kind, dep);   /* ✓ */
    return 1;
}

static int install_depends(const struct config *c, const char *stage, int depth)
{
    char depfile[PATH_MAX_LEN];
    if (path_join(depfile, stage, "depends") < 0)
        return -1;
    FILE *f = fopen(depfile, "r");
    if (!f)
        return 0;   /* packages built before depends existed have none */

    char line[256];
    int rc = 0;
    while (rc == 0 && fgets(line, sizeof line, f)) {
        char dep[128];
        if (sscanf(line, "%127s", dep) != 1)
            continue;
        if (install_dependency(c, dep, "dependency", depth) < 0) {
            rc = -1;
            break;
        }
    }
    fclose(f);
    return rc;
}

/* 0 when PAXEL_PREFIX and PAXEL_ROOT can be written to. Otherwise says sudo
 * is needed and returns -1. */
static int check_install_paths(const struct config *c)
{
    if (!path_under_home(c->prefix) && !path_writable(c->prefix)) {
        fprintf(stderr, "paxel: PAXEL_PREFIX %s is outside your home directory and cannot be "
                "written to: sudo is needed to install there\n", c->prefix);
        return -1;
    }
    if (!path_under_home(c->root) && !path_writable(c->root)) {
        fprintf(stderr, "paxel: PAXEL_ROOT %s is outside your home directory and cannot be "
                "written to: sudo is needed to install there\n", c->root);
        return -1;
    }
    return 0;
}

/* Joins rel onto base; an empty rel gives base itself. */
static int join_rel(char *out, size_t n, const char *base, const char *rel)
{
    if (!rel[0])
        return snprintf(out, n, "%s", base) < (int)n ? 0 : -1;
    return path_join(out, base, rel);
}

/* Checks that every directory the staged files would be copied into can be
 * written to, before anything in the prefix changes. An existing file is
 * replaced by the copy, so only its directory has to be writable. Prints the
 * sudo message and returns -1 on the first directory that cannot be written. */
static int check_targets(const char *files_dir, const char *prefix, const char *rel)
{
    char src[PATH_MAX_LEN], dst[PATH_MAX_LEN];
    if (join_rel(src, sizeof src, files_dir, rel) < 0 || join_rel(dst, sizeof dst, prefix, rel) < 0)
        return -1;

    DIR *d = opendir(src);
    if (!d) {
        fprintf(stderr, "paxel: cannot read %s: %s\n", src, strerror(errno));
        return -1;
    }
    int dir_ok = path_writable(dst);   /* dst may not exist yet: its nearest parent is checked */
    int rc = 0;
    struct dirent *de;
    while (rc == 0 && (de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        char child_rel[PATH_MAX_LEN], child_src[PATH_MAX_LEN];
        if (rel[0]) {
            if (snprintf(child_rel, sizeof child_rel, "%s/%s", rel, de->d_name) >= (int)sizeof child_rel) {
                rc = -1;
                break;
            }
        } else if (snprintf(child_rel, sizeof child_rel, "%s", de->d_name) >= (int)sizeof child_rel) {
            rc = -1;
            break;
        }
        if (join_rel(child_src, sizeof child_src, files_dir, child_rel) < 0) {
            rc = -1;
            break;
        }
        struct stat st;
        if (lstat(child_src, &st) < 0) {
            rc = -1;
            break;
        }
        if (S_ISDIR(st.st_mode))
            rc = check_targets(files_dir, prefix, child_rel);
        else if (!dir_ok) {
            fprintf(stderr, "paxel: cannot write to %s: sudo is needed to install there\n", dst);
            rc = -1;
        }
    }
    closedir(d);
    return rc;
}

/* Runs the package's install script once its files are in the prefix. The
 * script is sourced by sh with the prefix as the current directory, and
 * post_install is called if the script defines it, otherwise post_upgrade. A
 * failure is only a warning, because the files are already in place. */
static void run_install_script(const struct config *c, const char *script, const char *name)
{
    /* the scripts edit system files such as etc/shells, so they only run when
     * the prefix is the system root. A user prefix such as $HOME/.local skips them. */
    if (strcmp(c->prefix, "/") != 0) {
        printf("%s==>%s install script of %s not run: PAXEL_PREFIX is not /\n",
               col_blue, col_reset, name);
        return;
    }
    char penv[PATH_MAX_LEN + 32], nenv[160];
    snprintf(penv, sizeof penv, "PAXEL_PREFIX=%s", c->prefix);
    snprintf(nenv, sizeof nenv, "PAXEL_NAME=%s", name);
    char *sh[] = {"sh", "-c",
                  ". \"$1\" || exit 1\n"
                  "if command -v post_install >/dev/null 2>&1; then post_install\n"
                  "elif command -v post_upgrade >/dev/null 2>&1; then post_upgrade\n"
                  "fi",
                  "paxel-install", (char *)script, NULL};
    const char *envs[] = {penv, nenv, NULL};
    if (run_cmd(c->prefix, sh, envs) < 0)
        fprintf(stderr, "paxel: warning: install script of %s failed\n", name);
}

static int install_one(const struct config *c, const char *spec, int depth)
{
    /* spec is [repo/]name[@version] */
    char repo_only[256] = "", rest[PATH_MAX_LEN];
    const char *slash = strchr(spec, '/');
    if (slash) {
        size_t rl = (size_t)(slash - spec);
        if (rl == 0 || rl >= sizeof repo_only) {
            fprintf(stderr, "paxel: bad package spec '%s'\n", spec);
            return 1;
        }
        memcpy(repo_only, spec, rl);
        repo_only[rl] = '\0';
        if (!valid_name(repo_only)) {
            fprintf(stderr, "paxel: bad repository name '%s'\n", repo_only);
            return 1;
        }
        snprintf(rest, sizeof rest, "%s", slash + 1);
    } else {
        snprintf(rest, sizeof rest, "%s", spec);
    }

    char name[128], want[128];
    int has_want;
    if (split_spec(rest, name, sizeof name, want, sizeof want, &has_want) < 0) {
        fprintf(stderr, "paxel: bad package spec '%s'\n", spec);
        return 1;
    }
    if (check_install_paths(c) < 0)
        return 1;
    if (ensure_dirs(c) < 0)
        return 1;

    char db_file[PATH_MAX_LEN], tmp_db[PATH_MAX_LEN];
    char archive[PATH_MAX_LEN], stage[PATH_MAX_LEN], files[PATH_MAX_LEN], build[PATH_MAX_LEN];

    JOIN(db_file, c->db, name);
    JOIN(stage, c->staging, name);
    JOIN(files, stage, "files");
    JOIN(build, stage, "build.sh");
    if (snprintf(tmp_db, sizeof tmp_db, "%s/.%s.tmp", c->db, name) >= (int)sizeof tmp_db)
        return 1;

    /* 1. look the package up in the repository indexes */
    struct entry e;
    char repo[256];
    int r = find_in_repos(c, repo_only[0] ? repo_only : NULL, name, want, &e, repo);
    if (r < 0)
        return 1;
    if (r > 0) {
        fprintf(stderr, "paxel: no package '%s%s%s' in repository\n",
                name, has_want ? "@" : "", want);
        return 1;
    }

    /* 2. already installed? replace it if the version differs */
    char installed[128];
    if (db_read_version(db_file, installed, sizeof installed) == 0) {
        int same = strcmp(installed, e.version) == 0;
        if (same && !paxel_force) {
            printf("%s\xe2\x9c\x93%s %s %s is already installed\n", col_green, col_reset, name, e.version);   /* ✓ */
            return 0;
        }
        if (same) {
            /* same version: files are overwritten in place, nothing is removed first */
            printf("%s\xe2\x9c\x93%s reinstalling %s %s\n", col_green, col_reset, name, installed);   /* ✓ */
        } else {
            printf("%s\xe2\x9c\x93%s replacing %s %s\n", col_green, col_reset, name, installed);   /* ✓ */
            if (remove_package(c, name) < 0)
                return 1;
        }
    }

    /* 3. fetch and verify the archive */
    char repo_cache[PATH_MAX_LEN], rel[PATH_MAX_LEN];
    JOIN(repo_cache, c->cache, repo);
    JOIN(archive, repo_cache, e.file);
    JOIN(rel, repo, e.file);
    if (mkdir_p(repo_cache, 0755) < 0) {
        fprintf(stderr, "paxel: cannot create %s: %s\n", repo_cache, strerror(errno));
        return 1;
    }
    int fetched;
    if (file_exists(archive) && verify_sha256(archive, e.sha256) == 0) {
        printf("%s\xe2\x9c\x93%s cached %s %s\n", col_green, col_reset, name, e.version);   /* ✓ */
        fetched = 0;
    } else {
        fetched = download_archive(c, name, e.version, rel, archive);
    }
    if (fetched < 0) {
        fprintf(stderr, "paxel: download of '%s' failed\n", e.file);
        return 1;
    }
    if (verify_sha256(archive, e.sha256) < 0) {
        fprintf(stderr, "paxel: checksum verification failed for '%s'\n", e.file);
        unlink(archive);
        return 1;
    }

    /* 4. extract into a clean staging directory: <staging>/<name>/files/ */
    rm_tree(stage);
    if (mkdir_p(files, 0755) < 0) {
        fprintf(stderr, "paxel: cannot create %s: %s\n", files, strerror(errno));
        return 1;
    }
    /* -xf detects the compression itself, so older .tar.gz packages still work */
    char *tar[] = {"tar", "-xf", archive, "--no-same-owner", "-C", stage, NULL};
    if (run_cmd(NULL, tar, NULL) < 0) {
        fprintf(stderr, "paxel: extracting '%s' failed\n", e.file);
        rm_tree(stage);
        return 1;
    }

    /* 4b. dependencies first, so they are installed before this package */
    if (install_depends(c, stage, depth) < 0) {
        rm_tree(stage);
        return 1;
    }

    /* 5. optional build step: sh build.sh, run inside the staging dir */
    if (file_exists(build)) {
        char senv[PATH_MAX_LEN + 32], penv[PATH_MAX_LEN + 32];
        snprintf(senv, sizeof senv, "PAXEL_STAGE=%s", files);
        snprintf(penv, sizeof penv, "PAXEL_PREFIX=%s", c->prefix);

        char *sh[] = {"sh", "build.sh", NULL};
        const char *envs[] = {senv, penv, NULL};

        char log_file[PATH_MAX_LEN];
        if (snprintf(log_file, sizeof log_file, "%s/%s.build.log", c->staging, name) >=
            (int)sizeof log_file)
            return 1;

        char label[300];
        snprintf(label, sizeof label, "build %s %s", name, e.version);
        if (ui_run(label, stage, sh, envs, log_file, NULL, -1) < 0) {
            rm_tree(stage);
            return 1;
        }
    }

    /* 6. check permissions first, so a reinstall that cannot write the prefix
     *    changes nothing (the old version stays installed). */
    if (check_targets(files, c->prefix, "") < 0) {
        rm_tree(stage);
        return 1;
    }

    /* 6b. record manifest, then copy files into the prefix.
     *    The manifest is written first so a failed copy can be rolled back. */
    if (write_manifest(tmp_db, e.version, files) < 0) {
        unlink(tmp_db);
        rm_tree(stage);
        return 1;
    }
    if (rename(tmp_db, db_file) < 0) {
        fprintf(stderr, "paxel: rename %s: %s\n", db_file, strerror(errno));
        unlink(tmp_db);
        rm_tree(stage);
        return 1;
    }
    if (mkdir_p(c->prefix, 0755) < 0) {
        fprintf(stderr, "paxel: cannot create prefix %s: %s\n", c->prefix, strerror(errno));
        remove_package(c, name);
        rm_tree(stage);
        return 1;
    }

    char src[PATH_MAX_LEN];
    if (snprintf(src, sizeof src, "%s/.", files) >= (int)sizeof src)
        return 1;
    /* --remove-destination: a read-only file from an older version is replaced,
     * not written to, so the check above only needs the directories */
    char *cp[] = {"cp", "-a", "--remove-destination", src, (char *)c->prefix, NULL};
    if (run_cmd(NULL, cp, NULL) < 0) {
        fprintf(stderr, "paxel: copying files into '%s' failed; rolling back\n", c->prefix);
        remove_package(c, name);
        rm_tree(stage);
        return 1;
    }

    /* 6c. the package's install script, if the archive has one */
    char script[PATH_MAX_LEN];
    JOIN(script, stage, "install");
    if (file_exists(script))
        run_install_script(c, script, name);

    /* 7. done */
    rm_tree(stage);
    printf("%s\xe2\x9c\x93%s installed %s%s %s%s\n", col_green, col_reset, col_bold, name,
           e.version, col_reset);   /* ✓ */
    return 0;
}

int remove_installed(const struct config *c, const char *name)
{
    return remove_package(c, name) < 0 ? -1 : 0;
}

static int cmd_uninstall(const struct config *c, const char *name)
{
    if (!valid_name(name)) {
        fprintf(stderr, "paxel: bad package name '%s'\n", name);
        return 1;
    }
    return remove_package(c, name) < 0 ? 1 : 0;
}

static int cmd_list(const struct config *c)
{
    DIR *d = opendir(c->db);
    if (!d) {
        if (errno == ENOENT)
            return 0;
        fprintf(stderr, "paxel: %s: %s\n", c->db, strerror(errno));
        return 1;
    }

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        char path[PATH_MAX_LEN], ver[128];
        if (de->d_name[0] == '.')   /* skips ., .., and in-progress .<name>.tmp */
            continue;
        if (path_join(path, c->db, de->d_name) == 0 &&
            db_read_version(path, ver, sizeof ver) == 0)
            printf("%s%-20s%s %s\n", col_bold, de->d_name, col_reset, ver);
    }
    closedir(d);
    return 0;
}

/* Case-insensitive substring test. An empty needle matches everything. */
static int contains_ci(const char *hay, const char *needle)
{
    size_t n = strlen(needle), h = strlen(hay);
    for (size_t i = 0; i + n <= h; i++) {
        size_t j = 0;
        while (j < n && tolower((unsigned char)hay[i + j]) == tolower((unsigned char)needle[j]))
            j++;
        if (j == n)
            return 1;
    }
    return n == 0;
}

/* The description: whatever follows the four INDEX fields (may be empty). */
static const char *index_desc(const char *line)
{
    const char *p = line;
    for (int i = 0; i < 4; i++) {
        while (*p == ' ' || *p == '\t')
            p++;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
            p++;
    }
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

/* Hidden command for shell completion: prints each package name in the saved
 * indexes, with its repository after a tab. Makes no network request. */
static int cmd_names(const struct config *c)
{
    char list_path[PATH_MAX_LEN];
    if (path_join(list_path, c->cache, "REPOS") < 0)
        return 1;
    char names[MAX_REPOS][128];
    int nrepos = repos_load(c, list_path, names);
    if (nrepos < 0)
        return 1;
    for (int i = 0; i < nrepos; i++) {
        char repo_cache[PATH_MAX_LEN], index[PATH_MAX_LEN];
        if (path_join(repo_cache, c->cache, names[i]) < 0 || path_join(index, repo_cache, "INDEX") < 0)
            continue;
        FILE *f = fopen(index, "r");
        if (!f)
            continue;
        char line[512];
        while (fgets(line, sizeof line, f)) {
            char name[128];
            if (line[0] == '#' || sscanf(line, "%127s", name) != 1)
                continue;
            printf("%s\t%s\n", name, names[i]);
        }
        fclose(f);
    }
    return 0;
}

static int cmd_search(const struct config *c, const char *text)
{
    if (ensure_dirs(c) < 0)
        return 1;

    char list_path[PATH_MAX_LEN];
    if (path_join(list_path, c->cache, "REPOS") < 0)
        return 1;
    if (c->repo[0] && fetch_cached(c, "REPOS", list_path, "the repository list") < 0)
        return 1;
    char names[MAX_REPOS][128];
    int nrepos = repos_load(c, list_path, names);
    if (nrepos < 0)
        return 1;

    int found = 0;
    for (int i = 0; i < nrepos; i++) {
        char index[PATH_MAX_LEN];
        if (fetch_repo_index(c, names[i], index) < 0)
            return 1;
        FILE *f = fopen(index, "r");
        if (!f) {
            fprintf(stderr, "paxel: %s: %s\n", index, strerror(errno));
            return 1;
        }

        char line[512];
        while (fgets(line, sizeof line, f)) {
            char name[128], version[128], sha[128], file[128];
            if (line[0] == '#' || sscanf(line, "%127s %127s %127s %127s", name, version, sha, file) != 4)
                continue;
            if (!contains_ci(name, text))
                continue;

            /* show installed state for this name */
            char db_file[PATH_MAX_LEN], installed[128], status[200] = "";
            if (path_join(db_file, c->db, name) == 0 &&
                db_read_version(db_file, installed, sizeof installed) == 0) {
                if (strcmp(installed, version) == 0)
                    snprintf(status, sizeof status, "%sinstalled%s", col_cyan, col_reset);
                else
                    snprintf(status, sizeof status, "%sinstalled: %s%s", col_yellow, installed, col_reset);
            }

            char desc[256];
            snprintf(desc, sizeof desc, "%.255s", index_desc(line));
            desc[strcspn(desc, "\r\n")] = '\0';

            /* powerup/fastfetch 2.72.0 installed
             *     description */
            printf("%s%s%s/%s%s%s%s %s%s%s", col_bold, col_magenta, names[i], col_reset,
                   col_bold, name, col_reset, col_green, version, col_reset);
            if (status[0])
                printf(" %s", status);
            putchar('\n');
            if (desc[0])
                printf("    %s\n", desc);
            found++;
        }
        fclose(f);
    }

    if (!found)
        printf("%sno packages match '%s'%s\n", col_dim, text, col_reset);
    return 0;
}

/* Set by -y: answer yes to the update question. */
static int paxel_yes = 0;

#define MAX_UPDATE 1024

struct upgrade {
    char name[128], from[128], to[128];
};

/* Looks up one installed package. Returns 1 when the repositories have a
 * different version (to is set), 0 when it is up to date, 2 when no repository
 * has it, -1 on error. */
static int plan_update(const struct config *c, const char *name, const char *installed, char *to)
{
    struct entry e;
    char repo[256];
    int r = find_in_repos(c, NULL, name, "", &e, repo);
    if (r < 0)
        return -1;
    if (r > 0)
        return 2;
    if (strcmp(e.version, installed) == 0)
        return 0;
    snprintf(to, 128, "%s", e.version);
    return 1;
}

/* Downloads the repository lists and indexes into the cache, so search and
 * install still work when the mirror cannot be reached. */
static int cmd_sync(const struct config *c, int offline)
{
    if (ensure_dirs(c) < 0)
        return 1;
    char list_path[PATH_MAX_LEN];
    if (path_join(list_path, c->cache, "REPOS") < 0)
        return 1;
    if (c->repo[0] && fetch_fresh(c, "REPOS", list_path) < 0) {
        fprintf(stderr, "paxel: cannot fetch repository list from '%s'\n", c->repo);
        return 1;
    }
    char names[MAX_REPOS][128];
    int n = repos_load(c, list_path, names);
    if (n < 0)
        return 1;

    int rc = 0;
    for (int i = 0; i < n; i++) {
        char repo_cache[PATH_MAX_LEN], rel[PATH_MAX_LEN], index[PATH_MAX_LEN];
        if (path_join(repo_cache, c->cache, names[i]) < 0 || path_join(rel, names[i], "INDEX") < 0 ||
            path_join(index, repo_cache, "INDEX") < 0 || mkdir_p(repo_cache, 0755) < 0) {
            rc = 1;
            continue;
        }
        if (fetch_fresh(c, rel, index) < 0) {
            fprintf(stderr, "paxel: cannot fetch the index of repository '%s'\n", names[i]);
            rc = 1;
            continue;
        }
        int packages = 0;
        FILE *f = fopen(index, "r");
        char line[512];
        while (f && fgets(line, sizeof line, f))
            if (line[0] != '#' && line[0] != '\n')
                packages++;
        if (f)
            fclose(f);
        printf("%s\xe2\x9c\x93%s synced %s: %d package%s\n", col_green, col_reset, names[i],
               packages, packages == 1 ? "" : "s");   /* ✓ */
        if (offline && sync_archives(c, names[i], index) < 0)
            rc = 1;
    }
    return rc;
}

static int cmd_update(const struct config *c, const char *only)
{
    /* the installed packages: one name, or all of them. The names are read
     * first, because installing changes the database folder. */
    static char names[MAX_UPDATE][128];
    int count = 0;
    if (only) {
        char path[PATH_MAX_LEN], installed[128];
        if (!valid_name(only) || path_join(path, c->db, only) < 0 ||
            db_read_version(path, installed, sizeof installed) != 0) {
            fprintf(stderr, "paxel: '%s' is not installed\n", only);
            return 1;
        }
        snprintf(names[count++], sizeof names[0], "%s", only);
    } else {
        DIR *d = opendir(c->db);
        if (!d) {
            if (errno == ENOENT)
                return 0;
            fprintf(stderr, "paxel: %s: %s\n", c->db, strerror(errno));
            return 1;
        }
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.')
                continue;
            if (count >= MAX_UPDATE) {
                fprintf(stderr, "paxel: more than %d installed packages\n", MAX_UPDATE);
                break;
            }
            snprintf(names[count++], sizeof names[0], "%.127s", de->d_name);
        }
        closedir(d);
    }

    /* 1. work out what would change; nothing is installed yet */
    static struct upgrade ups[MAX_UPDATE];
    int nups = 0, rc = 0;
    for (int i = 0; i < count; i++) {
        char path[PATH_MAX_LEN], installed[128], to[128];
        if (path_join(path, c->db, names[i]) < 0 ||
            db_read_version(path, installed, sizeof installed) != 0)
            continue;
        int p = plan_update(c, names[i], installed, to);
        if (p < 0) {
            rc = 1;
        } else if (p == 2) {
            fprintf(stderr, "paxel: %s is not in any repository; skipped\n", names[i]);
        } else if (p == 0) {
            if (only)
                printf("%s\xe2\x9c\x93%s %s %s is up to date\n", col_green, col_reset, names[i], installed);
        } else if (nups < MAX_UPDATE) {
            struct upgrade *u = &ups[nups++];
            snprintf(u->name, sizeof u->name, "%s", names[i]);
            snprintf(u->from, sizeof u->from, "%s", installed);
            snprintf(u->to, sizeof u->to, "%s", to);
        }
    }

    if (nups == 0) {
        if (!only)
            printf("%s\xe2\x9c\x93%s all packages are up to date\n", col_green, col_reset);
        return rc;
    }

    /* 2. list the updates */
    printf("%s==>%s %d update%s available:\n", col_blue, col_reset, nups, nups == 1 ? "" : "s");
    for (int i = 0; i < nups; i++)
        printf("    %s%-20s%s %s -> %s\n", col_bold, ups[i].name, col_reset, ups[i].from, ups[i].to);

    /* 3. ask before installing anything */
    if (!paxel_yes) {
        if (!isatty(STDIN_FILENO)) {
            fputs("paxel: no terminal to ask on; run again with -y to apply the updates\n", stderr);
            return 1;
        }
        printf("Install these updates? [y/N] ");
        fflush(stdout);
        char answer[16] = "";
        if (!fgets(answer, sizeof answer, stdin))
            answer[0] = '\0';
        if (answer[0] != 'y' && answer[0] != 'Y') {
            printf("%scancelled%s\n", col_dim, col_reset);
            return rc;
        }
    }

    /* 4. install them; sudo is only mentioned once the user has said yes */
    fflush(stdout);
    if (check_install_paths(c) < 0)
        return 1;
    for (int i = 0; i < nups; i++) {
        if (install_one(c, ups[i].name, 0) != 0)
            rc = 1;
    }
    return rc;
}

int paxel_verbose = 0;
int paxel_force = 0;
int paxel_keep_makedepends = 0;

int main(int argc, char **argv)
{
    /* -v and -f may appear anywhere; remove them so the rest sees the usual argv */
    int kept = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose"))
            paxel_verbose = 1;
        else if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--force"))
            paxel_force = 1;
        else if (!strcmp(argv[i], "--keep-makedepends"))
            paxel_keep_makedepends = 1;
        else if (!strcmp(argv[i], "-y") || !strcmp(argv[i], "--yes"))
            paxel_yes = 1;
        else
            argv[kept++] = argv[i];
    }
    argc = kept;
    argv[argc] = NULL;

    if (argc < 2) {
        fputs(USAGE, stderr);
        return 1;
    }

    const char *cmd = argv[1];
    if (!strcmp(cmd, "help") || !strcmp(cmd, "-h") || !strcmp(cmd, "--help")) {
        fputs(USAGE, stdout);
        return 0;
    }
    if (!strcmp(cmd, "--version")) {
        printf("paxel %s\n", PAXEL_VERSION);
        return 0;
    }

    struct config c;
    int no_color = 0;
    if (config_load(&c, &no_color) < 0)
        return 1;
    ui_init(no_color);

    if (!strcmp(cmd, "__names") && argc == 2)   /* used by the fish completions */
        return cmd_names(&c);
    if (!strcmp(cmd, "install") && argc == 3)
        return install_one(&c, argv[2], 0);
    if (!strcmp(cmd, "sync") && (argc == 2 || (argc == 3 && !strcmp(argv[2], "--offline"))))
        return cmd_sync(&c, argc == 3);
    if (!strcmp(cmd, "update") && (argc == 2 || argc == 3))
        return cmd_update(&c, argc == 3 ? argv[2] : NULL);
    if (!strcmp(cmd, "uninstall") && argc == 3)
        return cmd_uninstall(&c, argv[2]);
    if (!strcmp(cmd, "list") && argc == 2)
        return cmd_list(&c);
    if (!strcmp(cmd, "build") && argc == 3 && !strcmp(argv[2], "--all"))
        return cmd_build_all(&c);
    if (!strcmp(cmd, "build") && argc == 3)
        return cmd_build(&c, argv[2]);
    if (!strcmp(cmd, "search") && (argc == 2 || argc == 3))
        return cmd_search(&c, argc == 3 ? argv[2] : "");

    fputs(USAGE, stderr);
    return 1;
}
