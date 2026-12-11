#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "paxel.h"

#define USAGE                                                             \
    "usage: paxel <command> [args]\n"                                     \
    "  install <name>[@version]  download, verify and install a package\n" \
    "  remove  <name>            remove an installed package\n"             \
    "  list                      list installed packages\n"                 \
    "  build   [repo/]<name>     build a package from upstream source into PAXEL_REPO\n" \
    "  search  [text]            list repository packages whose name contains text\n" \
    "  help                      show this message\n"                       \
    "\n"                                                                  \
    "options:\n"                                                          \
    "  -v, --verbose  show the full output of build steps\n"              \
    "\n"                                                                  \
    "environment:\n"                                                      \
    "  PAXEL_REPO     repository directory or http(s):// URL (required)\n" \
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

static int config_load(struct config *c)
{
    const char *repo = getenv("PAXEL_REPO");
    if (!repo || !*repo) {
        fputs("paxel: PAXEL_REPO is not set\n", stderr);
        return -1;
    }
    if (snprintf(c->repo, sizeof c->repo, "%s", repo) >= (int)sizeof c->repo) {
        fputs("paxel: PAXEL_REPO is too long\n", stderr);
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
    printf("%s\xe2\x9c\x93%s removed %s\n", col_green, col_reset, name);   /* ✓ */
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

/* Installs the packages listed in the archive's depends file that the
 * repository has and that are not installed yet. Names the repository does
 * not have (system packages such as glibc) are left alone. */
static int install_depends(const struct config *c, const char *stage, const char *index, int depth)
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
        if (!valid_name(dep)) {
            fprintf(stderr, "paxel: bad dependency name '%s'\n", dep);
            rc = -1;
            break;
        }
        char db_file[PATH_MAX_LEN];
        if (path_join(db_file, c->db, dep) < 0) {
            rc = -1;
            break;
        }
        if (file_exists(db_file))
            continue;

        struct entry e;
        int r = repo_lookup(index, dep, "", &e);
        if (r < 0) {
            rc = -1;
        } else if (r == 0) {
            if (depth >= MAX_INSTALL_DEPTH) {
                fprintf(stderr, "paxel: dependencies nested more than %d deep (at %s)\n",
                        MAX_INSTALL_DEPTH, dep);
                rc = -1;
            } else {
                printf("%s==>%s dependency %s\n", col_blue, col_reset, dep);
                if (install_one(c, dep, depth + 1) != 0) {
                    fprintf(stderr, "paxel: cannot install dependency %s\n", dep);
                    rc = -1;
                }
            }
        }
        if (rc != 0)
            break;
    }
    fclose(f);
    return rc;
}

static int install_one(const struct config *c, const char *spec, int depth)
{
    char name[128], want[128];
    int has_want;
    if (split_spec(spec, name, sizeof name, want, sizeof want, &has_want) < 0) {
        fprintf(stderr, "paxel: bad package spec '%s'\n", spec);
        return 1;
    }
    if (ensure_dirs(c) < 0)
        return 1;

    char index[PATH_MAX_LEN], db_file[PATH_MAX_LEN], tmp_db[PATH_MAX_LEN];
    char archive[PATH_MAX_LEN], stage[PATH_MAX_LEN], files[PATH_MAX_LEN], build[PATH_MAX_LEN];

    JOIN(index, c->cache, "INDEX");
    JOIN(db_file, c->db, name);
    JOIN(stage, c->staging, name);
    JOIN(files, stage, "files");
    JOIN(build, stage, "build.sh");
    if (snprintf(tmp_db, sizeof tmp_db, "%s/.%s.tmp", c->db, name) >= (int)sizeof tmp_db)
        return 1;

    /* 1. index */
    if (repo_fetch(c, "INDEX", index) < 0) {
        fprintf(stderr, "paxel: cannot fetch repository index from '%s'\n", c->repo);
        return 1;
    }
    struct entry e;
    int r = repo_lookup(index, name, want, &e);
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
        if (strcmp(installed, e.version) == 0) {
            printf("%s==>%s %s %s is already installed\n", col_blue, col_reset, name, e.version);
            return 0;
        }
        printf("%s==>%s replacing %s %s\n", col_blue, col_reset, name, installed);
        if (remove_package(c, name) < 0)
            return 1;
    }

    /* 3. fetch and verify the archive */
    JOIN(archive, c->cache, e.file);
    printf("%s==>%s fetching %s %s\n", col_blue, col_reset, name, e.version);
    if (repo_fetch(c, e.file, archive) < 0) {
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
    if (install_depends(c, stage, index, depth) < 0) {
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

    /* 6. record manifest, then copy files into the prefix.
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
    char *cp[] = {"cp", "-a", src, (char *)c->prefix, NULL};
    if (run_cmd(NULL, cp, NULL) < 0) {
        fprintf(stderr, "paxel: copying files into '%s' failed; rolling back\n", c->prefix);
        remove_package(c, name);
        rm_tree(stage);
        return 1;
    }

    /* 7. done */
    rm_tree(stage);
    printf("%s\xe2\x9c\x93%s installed %s%s %s%s\n", col_green, col_reset, col_bold, name,
           e.version, col_reset);   /* ✓ */
    return 0;
}

static int cmd_remove(const struct config *c, const char *name)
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

static int cmd_search(const struct config *c, const char *text)
{
    if (ensure_dirs(c) < 0)
        return 1;

    char index[PATH_MAX_LEN];
    JOIN(index, c->cache, "INDEX");
    if (repo_fetch(c, "INDEX", index) < 0) {
        fprintf(stderr, "paxel: cannot fetch repository index from '%s'\n", c->repo);
        return 1;
    }

    FILE *f = fopen(index, "r");
    if (!f) {
        fprintf(stderr, "paxel: %s: %s\n", index, strerror(errno));
        return 1;
    }

    int found = 0;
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
                snprintf(status, sizeof status, "%sinstalled%s", col_green, col_reset);
            else
                snprintf(status, sizeof status, "%sinstalled: %s%s", col_yellow, installed, col_reset);
        }

        printf("%s%-20s%s %-12s %s\n", col_bold, name, col_reset, version, status);
        found++;
    }
    fclose(f);

    if (!found)
        printf("%sno packages match '%s'%s\n", col_dim, text, col_reset);
    return 0;
}

int paxel_verbose = 0;

int main(int argc, char **argv)
{
    ui_init();

    /* -v may come before the command; drop it so the rest sees the usual argv */
    if (argc > 1 && (!strcmp(argv[1], "-v") || !strcmp(argv[1], "--verbose"))) {
        paxel_verbose = 1;
        argv[1] = argv[0];
        argv++;
        argc--;
    }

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
    if (config_load(&c) < 0)
        return 1;

    if (!strcmp(cmd, "install") && argc == 3)
        return install_one(&c, argv[2], 0);
    if (!strcmp(cmd, "remove") && argc == 3)
        return cmd_remove(&c, argv[2]);
    if (!strcmp(cmd, "list") && argc == 2)
        return cmd_list(&c);
    if (!strcmp(cmd, "build") && argc == 3)
        return cmd_build(&c, argv[2]);
    if (!strcmp(cmd, "search") && (argc == 2 || argc == 3))
        return cmd_search(&c, argc == 3 ? argv[2] : "");

    fputs(USAGE, stderr);
    return 1;
}
