#ifndef PAXEL_H
#define PAXEL_H

#define PAXEL_VERSION "0.1.0"
#define PATH_MAX_LEN 4096

#define PAXEL_MAX_ENABLED 32
#define PAXEL_MAX_SOURCES 16

/* A repository with its own location, from "source = name = location" in
 * paxel.conf. Its INDEX and archives sit directly in location. */
struct source_def {
    char name[128];
    char location[PATH_MAX_LEN];
};

struct config {
    int nenabled;                           /* 0: every repository is used         */
    char enabled[PAXEL_MAX_ENABLED][128];   /* from "enabled = ..." in paxel.conf   */
    int nsources;
    struct source_def sources[PAXEL_MAX_SOURCES];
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

/* Set by -v (main.c): show command output instead of logging it. */
extern int paxel_verbose;
/* Set by -f (main.c): reinstall even when this version is already installed. */
extern int paxel_force;

/* Set by --keep-makedepends (main.c): build leaves the makedepends it installed. */
extern int paxel_keep_makedepends;

/* main.c: installs one dependency name from the repositories when it is not
 * installed yet. kind is "dependency" or "makedepend", for the messages.
 * Names no repository has are left to the system.
 * Returns 1 when it installed the package now, 0 when nothing was needed or the
 * name is not in a repository, -1 on error. */
int install_dependency(const struct config *c, const char *dep, const char *kind, int depth);
/* main.c: uninstalls a package by name. 0 on success, -1 on error. */
int remove_installed(const struct config *c, const char *name);

#endif
