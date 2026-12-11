# Fish completions for paxel.
# Install to ~/.config/fish/completions/paxel.fish, or let the package put it in
# the vendor completions directory.

function __paxel_needs_command
    set -l cmd (commandline -opc)
    test (count $cmd) -eq 1
end

function __paxel_using_command
    set -l cmd (commandline -opc)
    test (count $cmd) -gt 1; and contains -- $cmd[2] $argv
end

function __paxel_installed
    paxel list 2>/dev/null | string replace -r '\s.*' ''
end

# "name<TAB>repo" lines from the saved indexes; fish shows the repo as the description
function __paxel_packages
    paxel __names 2>/dev/null
end

# paxel takes no file arguments, so never offer file names
complete -c paxel -f

# commands
complete -c paxel -n __paxel_needs_command -a install -d 'download, verify and install a package'
complete -c paxel -n __paxel_needs_command -a uninstall -d 'uninstall an installed package'
complete -c paxel -n __paxel_needs_command -a update -d 'list upgrades and install them after asking'
complete -c paxel -n __paxel_needs_command -a sync -d 'save the repository indexes'
complete -c paxel -n __paxel_needs_command -a list -d 'list installed packages'
complete -c paxel -n __paxel_needs_command -a build -d 'build a package from pkgs/ into the repository'
complete -c paxel -n __paxel_needs_command -a search -d 'list repository packages whose name contains text'
complete -c paxel -n __paxel_needs_command -a help -d 'show usage'

# options, anywhere on the line
complete -c paxel -s v -l verbose -d 'show the full output of build steps'
complete -c paxel -s f -l force -d 'reinstall even if this version is already installed'
complete -c paxel -s y -l yes -d 'answer yes to questions'
complete -c paxel -l keep-makedepends -d 'build: leave the makedepends it installed in place'

# sync
complete -c paxel -n '__paxel_using_command sync' -l offline -d 'also download every package'

# build
complete -c paxel -n '__paxel_using_command build' -a --all -d 'build every package not built yet'

# uninstall: installed packages
complete -c paxel -n '__paxel_using_command uninstall' -a '(__paxel_installed)' -d 'installed package'

# install: package names from the saved indexes (run paxel sync to refresh them)
complete -c paxel -n '__paxel_using_command install' -a '(__paxel_packages)'
