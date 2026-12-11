#ifndef PAXEL_H
#define PAXEL_H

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

/* Set by -v (main.c): show command output instead of logging it. */
extern int paxel_verbose;
/* Set by -f (main.c): reinstall even when this version is already installed. */
extern int paxel_force;

#endif
