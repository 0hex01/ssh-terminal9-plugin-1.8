#!/usr/bin/env python3
"""Loopback Raw TCP demo for the Terminal9 PuTTY and SSH plugins."""
import errno
import os
from pathlib import Path
import random
import select
import socketserver
import subprocess
import sys
import time

MOTD = "May your connections be swift and your packets unfragmented."

HELP = """Commands:
  help            show this list
  echo TEXT       echo TEXT back
  time            current time
  date            current date
  uptime          system uptime
  uname           system info
  whoami          your username
  motd            message of the day
  rand            random number 1-100
  about           what this server is
  quit / exit     disconnect"""


def run_cmd(cmd):
    c = cmd.strip()
    low = c.lower()
    if not low:
        return None
    if low in ("help", "?"):
        return HELP
    if low.startswith("echo"):
        return c[4:].strip() or ""
    if low == "time":
        return time.strftime("%H:%M:%S")
    if low == "date":
        return time.strftime("%A, %B %d %Y")
    if low == "uptime":
        return subprocess.getoutput("uptime").strip()
    if low == "uname":
        return subprocess.getoutput("uname -a").strip()
    if low == "whoami":
        return subprocess.getoutput("whoami").strip()
    if low == "motd":
        return MOTD
    if low == "rand":
        return str(random.randint(1, 100))
    if low == "about":
        return "Terminal9 test server — a Raw/TCP echo of basic commands."
    if low in ("quit", "exit", "bye"):
        return "QUIT"
    return f"unknown command: {c}  (try `help`)"


class Handler(socketserver.StreamRequestHandler):
    def handle(self):
        self.wfile.write(
            b"\r\nWelcome to the Terminal9 test server!\r\n"
            b"Type 'help' for commands.\r\n\r\ntest> ")
        while True:
            line = self.rfile.readline(4097)
            if not line or len(line) > 4096:
                return
            try:
                cmd = line.decode("utf-8", "replace").strip()
            except Exception:
                return
            resp = run_cmd(cmd)
            if resp == "QUIT":
                self.wfile.write(b"bye!\r\n")
                return
            if resp is None:
                self.wfile.write(b"test> ")
                continue
            self.wfile.write(resp.replace("\n", "\r\n").encode() +
                             b"\r\ntest> ")


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def serve_window(server, lifetime):
    # Terminal9 forks on launch. Only the window retains the write end after
    # the launcher exits. EOF also handles a failed launch or window crash.
    os.setsid()
    with open(os.devnull, 'r+b') as null:
        for fd in (0, 1, 2):
            os.dup2(null.fileno(), fd)
    while True:
        ready, _, _ = select.select([lifetime, server], [], [])
        if lifetime in ready:
            return
        server.handle_request()


def launch(host, directory, template_path, port):
    try:
        os.environ.pop('TERMINAL9_SSH_DEMO_PORT', None)
        template = template_path.read_bytes()
        directory.mkdir(parents=True, mode=0o700, exist_ok=True)
        profile = directory / 'localdemo'
        try:
            with profile.open('xb') as stream:
                stream.write(template)
        except FileExistsError:
            if profile.is_symlink() or not profile.is_file() or profile.read_bytes() != template:
                print('Keeping your customized localdemo profile.', flush=True)
                return subprocess.call([host])
        try:
            server = Server(('127.0.0.1', port), Handler)
        except OSError as exc:
            if exc.errno != errno.EADDRINUSE:
                raise
            # Another window may already own the default port.
            server = Server(('127.0.0.1', 0), Handler)
    except OSError as exc:
        print(f'Terminal9 local test unavailable: {exc}', file=sys.stderr)
        return subprocess.call([host])

    with server:
        actual = server.server_address[1]
        # Give each window its own endpoint while sharing the saved profile.
        os.environ['TERMINAL9_SSH_DEMO_PORT'] = str(actual)
        print(f'Raw TCP test on 127.0.0.1:{actual} — load localdemo and select Open.', flush=True)
        lifetime, window = os.pipe()
        os.set_inheritable(window, True)
        if os.fork() == 0:
            os.close(window)
            serve_window(server, lifetime)
            os._exit(0)
        os.close(lifetime)
    os.execv(host, [host])


if __name__ == '__main__':
    if sys.argv[1:2] == ['--launch']:
        os.umask(0o077)
        sys.exit(launch(sys.argv[2], Path(sys.argv[3]), Path(sys.argv[4]), int(sys.argv[5])))
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 2324
    with Server(('127.0.0.1', port), Handler) as srv:
        print(f'test server on 127.0.0.1:{port}')
        srv.serve_forever()
