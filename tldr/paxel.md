# paxel

> A small package manager that installs packages from a repository and builds them from source.
> More information: <https://github.com/CreativeCodeCat/Paxel>.

- Install a package (and its dependencies):

`paxel install {{package}}`

- Install a specific version:

`paxel install {{package}}@{{version}}`

- Reinstall a package even if this version is already installed:

`paxel install --force {{package}}`

- Uninstall a package:

`paxel uninstall {{package}}`

- List installed packages:

`paxel list`

- Search the repositories for packages whose name contains some text:

`paxel search {{text}}`

- Show upgrades and install them after asking:

`paxel update`

- Save the repository indexes so they can be used offline:

`paxel sync`

- Download every package archive too, for offline use:

`paxel sync --offline`

- Build a package from its recipe, and leave its makedepends installed afterwards:

`paxel build --keep-makedepends {{repo/package}}`

- Build every recipe in `pkgs/` that is not built yet:

`paxel build --all`

- Build with the full output of each step shown:

`paxel build --verbose {{repo/package}}`
