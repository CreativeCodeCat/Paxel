# paxel

A small package manager written in C. Every external program is started with
`fork`, `exec` and `wait`; `system()` is never used.

paxel installs packages from a repository, and builds packages from upstream
source using recipes in `pkgs/`. Recipes use a simple format described below.

## Build

```
make
```

Needs a C11 compiler and `make`. The tools used by the recipes (tar, zstd,
curl, sha256sum, sh, patch, and so on) must be installed for the packages that
use them.

`make install` installs the binary, the man page (`man paxel`), the fish
completions (`completions/paxel.fish`) and the reef completions
(`completions/paxel.json`, to `/usr/share/reef/vendor_completions.d`; change
it with `REEF_COMPLETIONS_DIR`). `PREFIX` defaults to `/usr/local`. The
tldr page is in `tldr/paxel.md`, for a tldr client that reads local pages.

## Usage

```
paxel install [repo/]<name>[@version]   download, verify and install a package
paxel uninstall <name>                  uninstall an installed package
paxel update [name]                     list upgrades, ask, then install them
paxel sync                              save the repository indexes for offline use
paxel list                              list installed packages
paxel build [repo/]<name>               build a package from pkgs/ into the repository
paxel build --all                       build every pkgs/ package not already built
paxel search [text]                     list repository packages whose name contains text
paxel help                              show usage
```

Options can go anywhere on the line:

- `-v` / `--verbose` shows the full output of build steps.
- `-f` / `--force` reinstalls a package even when that version is installed.
- `-y` / `--yes` answers yes to questions, such as the update prompt.
- `build` uninstalls the `makedepends` that it installed, once the build is done.
  `--keep-makedepends` leaves them installed. Packages that were already installed
  are never removed. Cleanup also runs when the build fails. The packages a
  makedepend pulled in through its own `depends` are not removed.

`install`, `search` and `update` download the current indexes each time. If
the mirror cannot be reached, they use the copy saved by the last `paxel sync`
and print a warning. A package whose archive was downloaded before (and still
matches its checksum) can be installed without the mirror.

Output is coloured when stdout is a terminal. Set `NO_COLOR` to turn colour off.

## Configuration

The repository location is needed. It is read from, in order:

1. the `PAXEL_MIRROR` environment variable, and
2. `mirror = ...` in `$XDG_CONFIG_HOME/paxel/paxel.conf`
   (default `~/.config/paxel/paxel.conf`).

```
# ~/.config/paxel/paxel.conf
[core]
mirror = https://mirror.example.org/paxel
no_color = true

[repos]
enabled = sprite powerup
source = mylocal = /home/wayne/my-repo
```

`mirror` is a directory, or an `http(s)://` URL. `install` and `search` need it
to be readable; `build` needs a local directory. `mirror` can be left out when
`[repos]` has `source` lines: then only those sources are used. `build` writes
into a `source` that has the same name as the package's repo, so a local source
works without `mirror`. Packages for a repo with neither a local source nor
`mirror` cannot be built.

`no_color = true` turns colour off, the same as setting `NO_COLOR`.

`enabled` in `[repos]` limits install, search, update and sync to the
repositories named there (spaces or commas; repeat the line to add more). Without
it, every repository in `REPOS` is used. A name that `REPOS` does not list is an
error. `build` is not limited by it.

`source = name = location` adds a repository with its own location, such as a
local directory or another URL. Its `INDEX` and archives sit directly in
`location`. Sources are added to the repositories from `REPOS`; a source with the
same name as one in `REPOS` replaces it. Repeat the line to add more sources.

Other environment variables:

| Variable       | Default       | Meaning                              |
|----------------|---------------|--------------------------------------|
| `PAXEL_PREFIX` | `~/.local`    | where package files are installed    |
| `PAXEL_ROOT`   | `~/.paxel`    | state: cache, installed-package db, build and staging areas |

## Repository layout

A repository is a directory, or a web directory with the same layout:

```
REPOS                              names of the repositories, one per line
sprite/INDEX                         one line per package in the repository
sprite/hello-2.12.1.pkg.list.tar.zst
arcade/INDEX
arcade/xmenu-2021.12.01.pkg.list.tar.zst
```

Each `INDEX` line is `name version sha256 file [description]`. The last
matching line wins when no version is given.

`install` looks a name up in every repository in `REPOS`. A bare name must be
in exactly one repository; otherwise use `repo/name`. `search` lists packages
from all of them.

A package archive has `files/`, the files to install relative to the prefix,
`depends`, one dependency name per line, and `install` if the recipe has an
install script. Archives are built with fixed
ownership and timestamps, so the same recipe gives the same archive and
checksum.

## Packages (`pkgs/`)

Recipes are grouped by repository: `pkgs/<repo>/<name>/PKGFILE`. Local files
used by a recipe sit next to it.

```
pkgs/sprite/hello/PKGFILE
pkgs/sprite/linux/PKGFILE          and config.x86_64, a local source
pkgs/powerup/fastfetch/PKGFILE
pkgs/arcade/anymeal/PKGFILE
pkgs/retro/steam/PKGFILE      and steam.sh, a local source
```

A PKGFILE has one `[name]` section per package:

```
[hello]
version = 2.12.1
desc = Prints a friendly greeting
depends = libfoo                 optional: installed first, if the repository has it
source = https://ftpmirror.gnu.org/hello/hello-2.12.1.tar.gz sha256=<hex>
source = patch-name.patch sha256=<hex>

prepare {
  patch -Np1 < patch-name.patch
}

build {
  ./configure --prefix=/
  make
}

package {
  make install DESTDIR="$PAXEL_STAGE"
}
```

- `version` is required, and `desc` is optional. `desc` is shown by `search`.
- `source` is repeatable. A URL is downloaded. A relative path is a local file,
  copied from the directory the PKGFILE is in. Every source needs a
  `sha256=<hex>` value, which is checked before the file is used.
  `.tar*` sources are unpacked with the top-level directory removed.
- `install = <file>` names an install script. The file must also be a `source`
  (a local file is typical). It is stored in the archive and run after the files
  are copied into the prefix, with the prefix as the current directory and
  `$PAXEL_PREFIX` and `$PAXEL_NAME` set. The script is sourced by `sh`, and
  `post_install` is called if it defines one, otherwise `post_upgrade`. It only
  runs when `PAXEL_PREFIX` is `/`; other prefixes print a note and skip it. A failure
  prints a warning; the files stay installed. Only use scripts you trust, because
  they run as the user who runs `install`, which is root when the prefix is `/`.
- `makedepends = name ...` lists packages needed only to build. `build` installs
  the ones the repositories have before it starts, the same way `install` handles
  `depends`. They are not written to the archive, so `install` does not install
  them. Names no repository has are left to the system.
  `build` removes them again after the build, unless `--keep-makedepends` is given.
- `prepare`, `build` and `package` are shell blocks, run with `sh -e` in the
  build directory. `package` is required. The blocks can use `$PAXEL_SRC`,
  `$PAXEL_STAGE` (the directory that becomes `files/`), `$PAXEL_PREFIX`,
  `$PAXEL_NAME` and `$PAXEL_VERSION`. `CFLAGS` is `-O2 -g` with paths
  remapped, and `SOURCE_DATE_EPOCH=0`.

`build` never builds dependencies. It installs the `makedepends` that the
repository has and that are not installed yet, and `install` installs the packages
listed in `depends` the same way. Names the repository does not have, such as
`glibc`, are left to the system.

Dependencies are not version-checked. Build tools that the repository does not
have must already be present on the machine.

## Layout of the source

```
src/main.c    commands, install and uninstall
src/proc.c    fork, exec and wait
src/ui.c      progress lines and colour
src/repo.c    repository files, URLs, checksums
src/build.c   PKGFILE parser and package builds
src/fs.c      paths and file helpers
*.h           one header per module; paxel.h holds the shared structs
```

## Licence

GPL-3.0. See [LICENSE](LICENSE).
