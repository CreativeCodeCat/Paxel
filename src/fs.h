#ifndef PAXEL_FS_H
#define PAXEL_FS_H

#include <stdio.h>
#include <sys/types.h>

/* fs.c */
int mkdir_p(const char *path, mode_t mode);
int path_join(char *out, const char *a, const char *b);
int file_exists(const char *path);
int valid_name(const char *s);
int list_files(const char *base, FILE *out);

#endif
