# bash completion for paxel.
# Installed to share/bash-completion/completions/paxel by make install.

_paxel() {
    local cur cmd i names
    COMPREPLY=()
    cur="${COMP_WORDS[COMP_CWORD]}"

    # the subcommand is the first word after paxel that is not an option
    cmd=""
    for ((i = 1; i < COMP_CWORD; i++)); do
        case "${COMP_WORDS[i]}" in
            -*) ;;
            *) cmd="${COMP_WORDS[i]}"; break ;;
        esac
    done

    if [[ -z "$cmd" ]]; then
        if [[ "$cur" == -* ]]; then
            COMPREPLY=($(compgen -W "-v --verbose -f --force -y --yes --keep-makedepends" -- "$cur"))
        else
            COMPREPLY=($(compgen -W "install uninstall update sync list build search help" -- "$cur"))
        fi
        return 0
    fi

    case "$cmd" in
        install)
            # package names from the indexes saved by paxel sync; no network
            names=$(paxel __names 2>/dev/null | cut -f1)
            COMPREPLY=($(compgen -W "$names" -- "$cur"))
            ;;
        uninstall)
            names=$(paxel list 2>/dev/null | awk '{print $1}')
            COMPREPLY=($(compgen -W "$names" -- "$cur"))
            ;;
        build)
            COMPREPLY=($(compgen -W "--all -v --verbose -f --force -y --yes --keep-makedepends" -- "$cur"))
            ;;
        sync)
            COMPREPLY=($(compgen -W "--offline -v --verbose" -- "$cur"))
            ;;
        *)
            COMPREPLY=($(compgen -W "-v --verbose -f --force -y --yes --keep-makedepends" -- "$cur"))
            ;;
    esac
    return 0
}

complete -F _paxel paxel
