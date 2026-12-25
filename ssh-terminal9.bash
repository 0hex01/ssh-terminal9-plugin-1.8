# terminal9-reload-on-install
# terminal9-SSH: PuTTY-style SSH terminal plugin for Terminal9.
[[ ${BASH_VERSION-} ]] || return 0

# Kodachi permits some passwordless sudo commands. Check the same operation
# without a ticket, then require fresh validation on every launch.
_terminal9_ssh_authenticate() {
    # Inside a 9sandbox pane sudo cannot run (no_new_privs) and there is no
    # privilege to gate; skip the load-time password check. Installs still
    # authenticate on the host.
    if [[ ${TERMINAL9_SANDBOX-} == 1 && ${1-} != install ]]; then
        return 0
    fi
    if (( EUID == 0 )) || /usr/bin/sudo -n -k -- /usr/bin/id -u >/dev/null 2>&1; then
        printf 'ssh requires a desktop user with password-protected sudo.\n' >&2
        return 1
    fi
    # Terminal9 validates sudo after confirmation. Only installs may reuse it.
    if [[ ${1-} == install ]] && /usr/bin/sudo -n -- /usr/bin/id -u >/dev/null 2>&1; then
        return 0
    fi
    /usr/bin/sudo -k -- /usr/bin/id -u >/dev/null
}

_terminal9_ssh_plugin_source=${BASH_SOURCE[0]}
_terminal9_ssh_plugin_dir=${_terminal9_ssh_plugin_source%/*}
[[ $_terminal9_ssh_plugin_dir == "$_terminal9_ssh_plugin_source" ]] &&
    _terminal9_ssh_plugin_dir=.
_terminal9_ssh_plugin_dir=$(
    cd -- "$_terminal9_ssh_plugin_dir" 2>/dev/null && pwd -P
)
[[ -n $_terminal9_ssh_plugin_dir ]] ||
    _terminal9_ssh_plugin_dir=$HOME/CascadeProjects/ssh-terminal9-plugin
unset _terminal9_ssh_plugin_source

_terminal9_ssh_resolve_root() {
    local candidate
    local installed=${XDG_CONFIG_HOME:-$HOME/.config}/terminal9/plugins
    for candidate in \
        "${SSH_TERMINAL_PLUGIN_ROOT:-}" \
        "$_terminal9_ssh_plugin_dir" \
        "$HOME/CascadeProjects/terminal9-kodachi/ssh-terminal9-plugin-1.8" \
        "$HOME/CascadeProjects/ssh-terminal9-plugin-1.8"; do
        [[ -n $candidate ]] || continue
        [[ $candidate -ef $installed ]] && continue
        if [[ -f $candidate/ssh-terminal-plugin.cpp &&
              -f $candidate/Makefile || -f $candidate/ssh-terminal.so ]]; then
            (cd -- "$candidate" 2>/dev/null && pwd -P)
            return
        fi
    done
}

_terminal9_ssh_resolve_terminal9() {
    if [[ ${TERMINAL9_NATIVE_PLUGIN_SUPPORTED:-} == 1 &&
            -n ${TERMINAL9_BIN:-} && -x $TERMINAL9_BIN ]]; then
        printf '%s\n' "$TERMINAL9_BIN"
        return
    fi
    local host version
    for version in 3.1_kodachi 3.1 3.0_kodachi 3.0 2.8.18 2.8.17 2.8.10 2.8.8 2.8.7 2.8.6 2.8.5; do
        host=$HOME/CascadeProjects/terminal9-$version/terminal9
        if [[ -f $host && -x $host ]]; then
            printf '%s\n' "$host"
            return
        fi
    done
    if [[ -n ${TERMINAL9_BINARY:-} && -x $TERMINAL9_BINARY ]]; then
        printf '%s\n' "$TERMINAL9_BINARY"
    elif [[ -z ${TERMINAL9_PANE_SOCKET:-} ]]; then
        type -P terminal9 || [[ ! -x $HOME/.local/bin/terminal9 ]] ||
            printf '%s\n' "$HOME/.local/bin/terminal9"
    fi
}

_terminal9_ssh_write_cleanup_manifest() {
    local plugin_dir=${XDG_CONFIG_HOME:-$HOME/.config}/terminal9/plugins
    local manifest=$plugin_dir/ssh-terminal9.bash.manifest temporary
    [[ -d $plugin_dir && ! -L $plugin_dir ]] || return 0
    if [[ -e $manifest && ( ! -f $manifest || ! -w $manifest ||
          -L $manifest || -d $manifest ) ]]; then
        printf 'SSH Terminal: unsafe plugin cleanup manifest path: %s\n' \
            "$manifest" >&2
        return 1
    fi
    temporary=$(mktemp "$plugin_dir/.ssh-terminal-cleanup.XXXXXX") || return 1
    {
        printf 'terminal9-plugin-cleanup-v1\n'
        printf '# version 1.8\n'
        printf 'file ssh-terminal.so\n'
        printf 'file ssh-terminal-app\n'
        printf 'file ssh-test-server.py\n'
        printf 'file ssh-localdemo\n'
        printf 'data ssh-terminal\n'
    } > "$temporary" &&
        mv -f -- "$temporary" "$manifest" || {
            rm -f -- "$temporary"
            printf 'SSH Terminal: could not register the plugin cleanup manifest.\n' >&2
            return 1
        }
}

_terminal9_ssh_prepare_module() {
    local root module plugin_dir installed_module
    plugin_dir=${XDG_CONFIG_HOME:-$HOME/.config}/terminal9/plugins
    installed_module=$plugin_dir/ssh-terminal.so
    root=${1:-$(_terminal9_ssh_resolve_root)}
    if [[ -z $root || ! -d $root || $root -ef $plugin_dir || -L $plugin_dir ]]; then
        printf 'Install ssh from its complete source bundle.\n' >&2
        return 1
    fi
    module=$root/ssh-terminal.so
    if [[ ! -f $module || ( -f $root/ssh-terminal-plugin.cpp && ! -x $root/ssh-terminal-app ) ||
          $root/ssh-terminal-plugin.cpp -nt $module ||
          $root/terminal9-window-controls.h -nt $module ||
          $root/terminal9-native-plugin.h -nt $module ||
          $root/Makefile -nt $module ]]; then
        if ! make -C "$root"; then
            printf 'SSH Terminal: could not build the native plugin.\n' >&2
            return 1
        fi
    fi
    [[ -f $module ]] || {
        printf 'SSH Terminal: plugin build did not produce %s.\n' \
            "$module" >&2
        return 1
    }
    if [[ ! -f $installed_module ]] || ! cmp -s "$module" "$installed_module"; then
        if ! install -DTm755 -- "$module" "$installed_module"; then
            printf 'SSH Terminal: could not install the native plugin to %s.\n' \
                "$plugin_dir" >&2
            return 1
        fi
    fi
    # standalone binary alongside the module (like clientweb's helper)
    local app=$root/ssh-terminal-app installed_app=$plugin_dir/ssh-terminal-app
    if [[ -f $app ]] && { [[ ! -x $installed_app ]] || ! cmp -s "$app" "$installed_app"; }; then
        install -DTm755 -- "$app" "$installed_app" || return 1
    fi
    # keep the pane-side command file (9help/sshterm) current too
    local installed_bash=$plugin_dir/ssh-terminal9.bash
    if [[ -f $root/ssh-terminal9.bash ]] && ! cmp -s -- \
            "$root/ssh-terminal9.bash" "$installed_bash" 2>/dev/null; then
        install -DTm600 -- "$root/ssh-terminal9.bash" "$installed_bash" || return 1
    fi
    install -DTm600 -- "$root/test-server.py" "$plugin_dir/ssh-test-server.py" || return 1
    install -DTm600 -- "$root/sessions/localdemo" "$plugin_dir/ssh-localdemo" || return 1
    local sess_dir="${XDG_CONFIG_HOME:-$HOME/.config}/terminal9/plugin-data/ssh-terminal/sessions"
    mkdir -p -- "$sess_dir" || return 1
    # Upgrade only the exact example shipped with the previous release.
    if [[ -f $sess_dir/localdemo && ! -L $sess_dir/localdemo ]] &&
       printf '[session]\nhost=localhost\nport=2323\nproto=3\n' | cmp -s - "$sess_dir/localdemo"; then
        install -Tm600 -- "$root/sessions/localdemo" "$sess_dir/localdemo" || return 1
    fi
    if [[ ! -e $sess_dir/localdemo && ! -L $sess_dir/localdemo ]]; then
        install -Tm600 -- "$root/sessions/localdemo" "$sess_dir/localdemo" || return 1
    fi
    [[ -f $sess_dir/localhost ]] ||
        printf '[session]\nhost=localhost\nport=22\nproto=0\n' \
            > "$sess_dir/localhost"
    [[ -f $sess_dir/telehack ]] ||
        printf '[session]\nhost=telehack.com\nport=23\nproto=1\n' \
            > "$sess_dir/telehack"
    _terminal9_ssh_write_cleanup_manifest
}

_terminal9_ssh_install_telnet() {
    [[ -x /usr/bin/telnet ]] && return 0
    printf 'SSH Terminal: installing the Telnet client for Telehack.\n'
    if /usr/bin/apt-cache show inetutils-telnet >/dev/null 2>&1; then
        /usr/bin/sudo -- /usr/bin/apt-get install -y --no-remove --no-install-recommends inetutils-telnet || return 1
    else
        # Some Kodachi installations omit Debian main. Keep both the source
        # and its authenticated package indexes local to this transaction.
        if ! grep -qx 'VERSION_CODENAME=trixie' /etc/os-release; then
            printf 'SSH Terminal: inetutils-telnet is unavailable in APT.\n' >&2
            return 1
        fi
        /usr/bin/sudo -- /bin/bash -ec '
            work=$(mktemp -d /var/tmp/sshterm-apt.XXXXXXXX)
            cleanup() { rm -rf -- "$work"; }
            trap cleanup EXIT
            mkdir -p "$work/lists/partial"
            echo "deb [signed-by=/usr/share/keyrings/debian-archive-keyring.gpg] https://deb.debian.org/debian trixie main" > "$work/debian.list"
            chmod 755 "$work"
            opts=(-o Dir::Etc::sourcelist="$work/debian.list"
                  -o Dir::Etc::sourceparts=- -o Dir::State::lists="$work/lists"
                  -o Dir::Cache::pkgcache= -o Dir::Cache::srcpkgcache=
                  -o Acquire::Languages=none
                  -o Acquire::IndexTargets::deb::Contents-deb::DefaultEnabled=false)
            /usr/bin/apt-get "${opts[@]}" update --error-on=any
            /usr/bin/apt-get "${opts[@]}" install -y --no-remove --no-install-recommends inetutils-telnet
        ' || return 1
    fi
    [[ -x /usr/bin/telnet ]]
}

# Terminal9 3.1 sources the copied launcher with the original path in scope.
if [[ ${FUNCNAME[1]-} == plugin && -n ${source_file-} ]]; then
    _terminal9_ssh_authenticate install || return 1
    _terminal9_ssh_install_telnet || return 1
    _terminal9_ssh_prepare_module "$(dirname -- "$source_file")" || return 1
fi

sshterm() {
    local target="" private_mode=0 terminal9_bin native_plugin_dir
    while (($#)); do
        case $1 in
            private|--private) private_mode=1 ;;
            -*) printf 'Usage: sshterm [private] [[user@]host[:port]]\n' >&2
                return 2 ;;
            *) target=$1 ;;
        esac
        shift
    done
    _terminal9_ssh_authenticate || return 1
    native_plugin_dir=${XDG_CONFIG_HOME:-$HOME/.config}/terminal9/plugins
    if [[ ! -f $native_plugin_dir/ssh-test-server.py || ! -f $native_plugin_dir/ssh-localdemo ||
          ! -f $native_plugin_dir/ssh-terminal.so ]]; then
        _terminal9_ssh_prepare_module || return 1
    fi
    terminal9_bin=$(_terminal9_ssh_resolve_terminal9)
    if [[ -z $terminal9_bin ]]; then
        printf 'SSH Terminal: native plugins require Terminal9 2.8.5 or newer. Set TERMINAL9_BINARY to its executable.\n' >&2
        return 127
    fi
    # Inherit the spawning pane's privacy: env marks a private plugin pane;
    # 9private status covers a regular pane toggled private after spawn.
    local TERMINAL9_PANE_PRIVATE=${TERMINAL9_PANE_PRIVATE:-}
    if [[ $TERMINAL9_PANE_PRIVATE != 1 &&
          $(9private status 2>/dev/null) == *": on" ]]; then
        TERMINAL9_PANE_PRIVATE=1
    fi
    # Self-owned window: drop the inherited TERM9_OWNER so an ancestor
    # window's close-child-windows cannot reach the plugin window. The
    # plugin window's own pane stamps TERM9_OWNER=<this pid> instead.
    env -u TERM9_OWNER \
        TERMINAL9_WINDOW_PLUGIN=ssh-terminal \
        TERMINAL9_PANE_PRIVATE="${TERMINAL9_PANE_PRIVATE:-}" \
        TERMINAL9_NATIVE_PLUGIN_DIR="$native_plugin_dir" \
        TERMINAL9_WINDOW_TARGET="$target" \
        TERMINAL9_WINDOW_PRIVATE="$private_mode" \
        CLIENTWEB_INITIAL_URL="$target" \
        CLIENTWEB_INITIAL_PRIVATE="$private_mode" \
        /usr/bin/python3 -I "$native_plugin_dir/ssh-test-server.py" --launch \
        "$terminal9_bin" "${XDG_CONFIG_HOME:-$HOME/.config}/terminal9/plugin-data/ssh-terminal/sessions" \
        "$native_plugin_dir/ssh-localdemo" 2324
}

# Extend 9help while this plugin is loaded: register a help section and
# install the shared dispatcher — it prints the stock 9help output followed
# by every registered plugin section. Registering and redefining are
# idempotent, so plugin load/reload order can never drop or duplicate a
# section. Inside the plugin's own pane (where SSH_TERMINAL_SOCKET exists)
# the full `sshterm` command set is listed.
_terminal9_ssh_help_section() {
    printf '\n'
    printf '%s\n' "SSH Terminal (ssh)"
    if [[ -n ${SSH_TERMINAL_SOCKET:-} ]]; then
        # full command reference, straight from the running window
        sshterm help
    else
        cat <<'HELP'
  sshterm [private] [[user@]host[:port]]
      Open the PuTTY+Terminal9 window: a Terminal9 pane on top (all 9*
      commands work) and PuTTY sessions in the split below. Inside that
      pane, `ssh help` / `9help` lists every command and option.
      Test locally: ssh load localdemo, then click Open and type help.
HELP
    fi
}
# Regular Terminal9 panes get plain 9help; only the plugin's own pane
# (identified by its control socket) registers the extra section.
if [[ -n ${SSH_TERMINAL_SOCKET:-} ]]; then
    case " ${TERMINAL9_9HELP_SECTIONS[*]-} " in
        *" _terminal9_ssh_help_section "*) ;;
        *) TERMINAL9_9HELP_SECTIONS+=(_terminal9_ssh_help_section) ;;
    esac
fi
9help() {
    command 9help "$@"
    local fn
    for fn in ${TERMINAL9_9HELP_SECTIONS[@]-}; do
        declare -F "$fn" >/dev/null 2>&1 && "$fn"
    done
}

