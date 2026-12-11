#ifndef PAXEL_BUILD_H
#define PAXEL_BUILD_H

#include "paxel.h"

/* build.c: build a package from upstream source into the local repo */
int cmd_build(const struct config *c, const char *name);
/* build --all: builds every recipe under pkgs/ that is not built yet. */
int cmd_build_all(const struct config *c);

#endif
