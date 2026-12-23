# terminal9-SSH 1.8

The plugin installer installs `inetutils-telnet` if `/usr/bin/telnet` is missing. On Trixie systems without a package entry, it uses a temporary signed Debian 13 index. In Session configuration, select `telehack`, click **Load**, then **Open** to connect to `telehack.com` on port 23.


A PuTTY-style multi-protocol terminal for [Terminal9](https://0hex01.neocities.org),
implemented as a native plugin (`ssh-terminal.so`) and a standalone app
(`ssh-terminal-app`) from one source.

The session configuration mirrors the **PuTTY 0.83** config box: a category
tree on the left, option pages on the right, inside a collapsible
"Session configuration" pane above the terminal notebook.

## Category tree

```
Session
  Logging
Terminal
  Keyboard
  Bell
  Features
Window
  Appearance
  Behaviour
  Translation
  Selection
    Copy
  Colours
Connection
  Data
  Proxy
  Telnet
  Rlogin
  SSH
    Kex
    Host keys
    Cipher
    Auth
      Credentials
      GSSAPI
    TTY
    X11
    Tunnels
    Bugs
    More bugs
  Serial
  SUPDUP
```

## How the mapping works

Rather than reimplementing protocols, each PuTTY option delegates to the
equivalent real backend:

| PuTTY panel | Backing implementation |
|---|---|
| Connection (keepalive, TCP opts, IP version, logical host, pre-connect cmd) | `ssh -o ServerAliveInterval/TCPKeepAlive`, `-4`/`-6`, `HostKeyAlias`, `sh -c` hook |
| Data (username, termtype, env vars) | `ssh` destination, `TERM`, `-o SendEnv/SetEnv` |
| Proxy (SOCKS4/5/HTTP/Telnet/Local, DNS side, auth, diagnostics) | `-o ProxyCommand` via `nc -X` or `socat` |
| SSH (remote cmd, -N, -C, sharing) | argv + `-o ControlMaster/Path/Persist` |
| SSH/Kex, Host keys, Cipher | `-o KexAlgorithms/HostKeyAlgorithms/Ciphers/RekeyLimit` |
| SSH/Auth + Credentials | `-i`, `-o CertificateFile/IdentityAgent/KbdInteractiveAuthentication/PreferredAuthentications` |
| SSH/Auth/GSSAPI | `-o GSSAPI* ` |
| SSH/TTY, X11 | `ssh -T`, `-X`/`-Y` |
| SSH/Tunnels | `-L`/`-R`/`-D`/`-g`, `*:` binding |
| Bugs / More bugs | Handled internally by OpenSSH (shown insensitive) |
| Serial | `socat STDIO,rawer DEV,bBAUD,csN,parenb,…` |
| Telnet | `inetutils-telnet` client with CR/LF key handling |
| Rlogin | `socat` + injected `\0user\0` handshake |
| SUPDUP | `socat` + 36-bit TTYOPT handshake + embedded `%TD`→ANSI filter |
| Terminal/Keyboard | key-event interception; VTE `set_backspace_binding`; PuTTY `format_*` tables ported verbatim |
| Terminal/Bell | VTE audible bell, visual flash, over-use throttling |
| Terminal/Features | bidi/shaping toggles via VTE; remote-title gate |
| Window / Appearance / Behaviour | `vte_terminal_set_size`, scrollbar, cursor shape/blink, font, border, warn-on-close, Alt-Enter fullscreen |
| Translation / Selection / Copy / Colours | `set_encoding` (~55 iconv charsets), CJK width, word-char exceptions, fg/bg/cursor colours, bold style |
| Session/Logging | `tee` pipeline wrapper (printable = ANSI-stripped; all = raw) |

## Protocols

SSH, Telnet, Rlogin, Serial (socat), Raw (nc), SUPDUP — matching PuTTY's
connection-type list. Radios are insensitive when their backing tool is
missing (`ssh`, `telnet`, `socat`, `nc`).

## Saved sessions

Full `key=value` files under `plugin-data/ssh-terminal/sessions/` — every
field persists (tunnels, env vars, host keys, serial config, colours, …).
`sshterm private …` disables persistence.

## Terminal9 integration (text mode)

The window is a `GtkPaned` split: a **real Terminal9 pane on top** and the
PuTTY session tabs in the **split pane below**.

The top terminal is a genuine Terminal9 pane shell: bash launched with
`terminal9.bashrc`, so it has ble.sh autosuggest, encrypted history, the
bash-plugin loader and the full look (Monospace 10 on the Terminal9 green
palette, honoring `~/.config/terminal9/{text-color,background-color}`).
It gets its own `TERMINAL9_PANE_SOCKET`, so all `9*` commands work:

- `9private` / `9clear` are served by the plugin per-terminal
- `9sandbox`, `9vm`, `9netns`, `9save`, `9open`, `9delete`, `9sandbox-net`
  are forwarded to the pane that ran `sshterm`
- `9gui`, `9help`, `9history`, `9paste`, `9ram`, `9signed-*`, `plugin`,
  `list plugins`, `delete plugins` run as-is
- multiline-paste confirmation honors `9paste` in every session VTE

The `ssh` command inside the pane controls the whole window over a unix
socket (`ssh help` lists everything; `sshterm` works too, and
`command ssh` still runs real OpenSSH):

```sh
ssh open -ssh -P 2222 -l admin -i ~/.ssh/id -L 8080:web:80 host
ssh admin@host                     # bare targets connect too
ssh open                           # list saved sessions
ssh work-vpn                       # load a saved session and connect
ssh set encoding ISO-8859-1        # any of ~160 options by name
ssh proto = Telnet                 # `key = value` works as well
ssh tunnel add d 1080              # dynamic (SOCKS) forward
ssh env EDITOR=vim
ssh send "ls -la"                  # type into the current session
ssh sessions / save / delete / keys / get / close / quit
```

Every plugin action — `set`, `open`, `send`, session exits — is echoed
into the pane (`── …` status lines), so GUI and text operations stay in
sync.

## Test server

Opening `sshterm` starts a local Raw TCP server on `127.0.0.1:2324`.
Select **localdemo** in Saved Sessions, click **Load**, then **Open**.
You can also type `ssh open localdemo` in the plugin control pane.
At `test>` try `help`, `echo hello` and `quit`. The server stops when the
window closes. If port 2324 is busy, the window uses a free loopback port
with the same **localdemo** profile. A customized profile takes precedence. Raw connections require `nc` (netcat-openbsd).

Commands: `help`, `echo TEXT`, `time`, `date`, `uptime`, `uname`,
`whoami`, `motd`, `rand`, `about`, `quit`.

Bundled saved sessions (`ssh open` lists them):

| Session    | Target                     | Protocol |
|------------|----------------------------|----------|
| `localdemo`| 127.0.0.1:2324 (test server)| Raw     |
| `localhost`| localhost:22 (local sshd)  | SSH      |
| `telehack` | telehack.com:23 (public)   | Telnet   |

## Install

On Kodachi and Debian 13, Terminal9 3.1 asks for sudo authentication during installation and on each launch. Run the same `plugin` command again to repair missing files.

**Terminal9 plugin** — inside any Terminal9 pane, run `plugin` with the
path to `ssh-terminal9.bash`:

```sh
sudo -k && plugin ~/CascadeProjects/terminal9-kodachi/ssh-terminal9-plugin-1.8/ssh-terminal9.bash
```

That copies the loader to persistent user storage, builds and installs
`ssh-terminal.so` + `ssh-terminal-app` into
`~/.config/terminal9/plugins/`. Then open a window with:

```sh
sshterm [private] [[user@]host[:port]]
```

Either way, `sshterm` is the one command to remember: inside Terminal9 it
opens the plugin window; outside it runs whichever is installed — the
plugin via Terminal9, or the standalone app. We recommend installing the 
plugin version. Install terminal9 if you havent already. No need to run the 
.deb installer.
Https://terminal9.neocities.org

**npm package** — the package carries the loader, the native module, the
standalone binary, `sshterm`, and the bundled saved sessions:

```sh
npm i @0hex01/ssh-terminal9-plugin          # project-local
npm i -g @0hex01/ssh-terminal9-plugin       # puts sshterm + ssh-terminal on PATH
```

Then install the plugin from the package's loader:

```sh
sudo -k && plugin "$(npm root -g)/@0hex01/ssh-terminal9-plugin/ssh-terminal9.bash"
```

**Standalone** — run the .deb installer to get `ssh-terminal` and `sshterm`
on the system path:

```sh
sudo dpkg -i ssh-terminal_1.8_amd64.deb
ssh-terminal
```

(Rebuild the package first with `make deb`.) Or build and run in place
without Terminal9:

```sh
cd path/to/ssh-terminal9-plugin-1.8
make                      # ssh-terminal.so + ssh-terminal-app
./ssh-terminal-app                          # standalone
./ssh-terminal-app user@example.com:2222    # auto-connect
./ssh-terminal-app private user@example.com
./ssh-terminal-app --version
```
