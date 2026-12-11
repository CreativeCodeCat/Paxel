#ifndef PAXEL_MIRROR_H
#define PAXEL_MIRROR_H

#include "paxel.h"

/* repo.c */
#define MAX_REPOS 32
/* Reads repository names, one per line, from a REPOS file. Returns the count, -1 on error. */
int repos_read(const char *path, char names[MAX_REPOS][128]);
int repo_is_url(const char *s);
int fetch_url(const char *url, const char *dest);
int fetch_url_labeled(const char *url, const char *dest, const char *label);
int repo_fetch(const struct config *c, const char *file, const char *dest);
/* Where a repository file lives. rel is "name/file" or a file of the main
 * repository. A name that has a source uses that source's location. Writes the
 * full path or URL to out and sets *is_url. Returns 0, or -1 if too long. */
int repo_locate(const struct config *c, const char *rel, char *out, int *is_url);
int repo_lookup(const char *index_path, const char *name, const char *want,
                struct entry *out);            /* 0 found, 1 missing, -1 error */
int verify_sha256(const char *path, const char *sha256);

#endif
