#!/usr/bin/env python3
"""Rebuilds the SID player cartridge when a source file changes, and sends it to an Ultimate.

Watches the sources of software/6502/sidcrt (the *.asm files and the Makefile),
runs make when one of them changes, and when the build succeeds sends target/sidcrt.bin to the
Ultimate at the given address. The Ultimate uses it for the next SID file that is started, until
it reboots. The MUS player cartridge (muscrt.bin) can't be sent this way.

Only needs Python 3 and make, and works on Windows, Linux and macOS. When the watchdog package
is installed (pip install watchdog), the operating system reports the changes (inotify,
FSEvents, ReadDirectoryChangesW); otherwise the files are checked every half second, which costs
well under a millisecond per check. --poll forces the checks, e.g. on a network drive where
the operating system doesn't report changes.

    python watch.py 192.168.1.64        build and send on every change
    python watch.py 192.168.1.64 --now  also build and send at the start
    python watch.py                     only build

The Ultimate needs "Ultimate DMA Service" enabled in its network settings. When a network
password is set, pass it with --password or in the ULTIMATE_PASSWORD environment variable.
Stop with Ctrl+C.
"""

import argparse
import os
import socket
import struct
import subprocess
import sys
import threading
import time

try:
    from watchdog.events import FileSystemEventHandler
    from watchdog.observers import Observer
except ImportError:
    Observer = None
    FileSystemEventHandler = object

HERE = os.path.dirname(os.path.abspath(__file__))
CART = os.path.join(HERE, "target", "sidcrt.bin")

DMA_PORT = 64                   # Ultimate DMA Service, software/network/socket_dma.cc
SOCKET_CMD_AUTHENTICATE = 0xFF1F
SOCKET_CMD_LOADSIDCRT = 0xFF71
MAX_CART_SIZE = 0x2000          # the firmware copies at most $8000-$9FFF, BASIC follows at $A000

WATCHED_EXTENSIONS = (".asm",)
WATCHED_NAMES = ("Makefile",)
SKIPPED_DIRS = ("target", "tests", "tools", ".git")


def is_source(path):
    """Whether make reads the file: the same files as source_files."""
    rel = os.path.relpath(path, HERE)
    parts = rel.split(os.sep)
    if parts[0] in (os.pardir,) + SKIPPED_DIRS:
        return False
    name = parts[-1]
    return name.endswith(WATCHED_EXTENSIONS) or name in WATCHED_NAMES


def source_files():
    """The files that make reads, below the directory of this script."""
    for root, dirs, files in os.walk(HERE):
        if root == HERE:
            dirs[:] = [d for d in dirs if d not in SKIPPED_DIRS]
        for name in files:
            if name.endswith(WATCHED_EXTENSIONS) or name in WATCHED_NAMES:
                yield os.path.join(root, name)


def snapshot():
    """Modification time and size of every source file, to compare with a later snapshot."""
    state = {}
    for path in source_files():
        try:
            st = os.stat(path)
        except OSError:
            continue  # removed while walking, e.g. an editor's temporary file
        state[path] = (st.st_mtime_ns, st.st_size)
    return state


def changed_files(old, new):
    return sorted(p for p in set(old) | set(new) if old.get(p) != new.get(p))


class Notifier(FileSystemEventHandler):
    """Wakes up wait_for_change when watchdog reports a change of a source file."""

    # not the opened and closed events that watchdog reports on Linux, e.g. when make reads a file
    CHANGES = ("modified", "created", "deleted", "moved")

    def __init__(self):
        super().__init__()
        self.changed = threading.Event()

    def on_any_event(self, event):
        if event.event_type not in self.CHANGES:
            return
        paths = [event.src_path, getattr(event, "dest_path", "")]
        if any(p and is_source(os.fsdecode(p)) for p in paths):
            self.changed.set()

    def wait(self):
        # with a timeout, so that Ctrl+C also stops the wait on Windows
        while not self.changed.wait(1.0):
            pass
        self.changed.clear()  # before the snapshot: a later change sets it again


def start_notifier():
    """Lets the operating system report the changes through watchdog. Returns None when
    watchdog is not installed or can't watch the directory."""
    if Observer is None:
        return None, None
    notifier = Notifier()
    observer = Observer()
    observer.daemon = True
    try:
        observer.schedule(notifier, HERE, recursive=True)
        observer.start()
    except OSError as e:  # e.g. the inotify watch limit on Linux
        print("watchdog can't watch %s (%s), checking the files instead." % (HERE, e))
        return None, None
    return notifier, observer


def wait_for_change(state, notifier, interval, settle):
    """Blocks until a source file changes and no further change comes for 'settle' seconds,
    as an editor can write a file in several steps. Returns the new state and the changes.
    The snapshot decides: an event that doesn't change a source file doesn't build."""
    while True:
        if notifier:
            notifier.wait()
        else:
            time.sleep(interval)
        new = snapshot()
        if new != state:
            break
    while True:
        time.sleep(settle)
        latest = snapshot()
        if latest == new:
            return new, changed_files(state, new)
        new = latest


def build(make):
    print("Building with '%s'..." % " ".join(make), flush=True)
    try:
        result = subprocess.run(make, cwd=HERE)
    except OSError as e:
        print("Cannot run %s: %s" % (make[0], e))
        return False
    return result.returncode == 0


def frame(cmd, payload):
    return struct.pack("<HH", cmd, len(payload)) + payload


def send_cart(host, password, timeout):
    with open(CART, "rb") as f:
        data = f.read()
    if len(data) > MAX_CART_SIZE:
        print("%s is %d bytes, more than the %d bytes the Ultimate takes: not sent."
              % (os.path.relpath(CART, HERE), len(data), MAX_CART_SIZE))
        return False

    print("Sending %s (%d bytes) to %s..." % (os.path.relpath(CART, HERE), len(data), host), flush=True)
    try:
        with socket.create_connection((host, DMA_PORT), timeout=timeout) as s:
            if password:
                s.sendall(frame(SOCKET_CMD_AUTHENTICATE, password.encode("utf-8")))
                reply = s.recv(1)
                if reply != b"\x01":
                    print("The Ultimate refused the network password.")
                    return False
            s.sendall(frame(SOCKET_CMD_LOADSIDCRT, data))
            s.shutdown(socket.SHUT_WR)
            s.recv(1)  # wait until the Ultimate closes the connection: the data is in
    except OSError as e:
        print("Cannot send to %s: %s" % (host, e))
        return False
    return True


def run_once(args):
    if not build(args.make):
        print("Build failed at %s." % time.strftime("%H:%M:%S"))
        return
    print("Build finished at %s." % time.strftime("%H:%M:%S"))
    if args.host and send_cart(args.host, args.password, args.timeout):
        print("Sent at %s." % time.strftime("%H:%M:%S"))


def main():
    parser = argparse.ArgumentParser(
        description="Rebuild the SID player cartridge on every source change and send it to an Ultimate.")
    parser.add_argument("host", nargs="?",
                        help="address of the Ultimate; without it the cartridge is only built")
    parser.add_argument("--now", action="store_true",
                        help="build (and send) at the start, before waiting for a change")
    parser.add_argument("--password", default=os.environ.get("ULTIMATE_PASSWORD", ""),
                        help="network password of the Ultimate (default: $ULTIMATE_PASSWORD)")
    parser.add_argument("--make", default="make",
                        help="the make command, e.g. 'mingw32-make' (default: make)")
    parser.add_argument("--poll", action="store_true",
                        help="check the files for changes, also when watchdog is installed")
    parser.add_argument("--interval", type=float, default=0.5,
                        help="seconds between the checks without watchdog (default: 0.5)")
    parser.add_argument("--timeout", type=float, default=5.0,
                        help="seconds to wait for the Ultimate (default: 5)")
    args = parser.parse_args()
    args.make = args.make.split()

    notifier, observer = (None, None) if args.poll else start_notifier()
    if notifier:
        how = "reported by the system (watchdog)"
    elif Observer is None and not args.poll:
        how = "checked every %g s (install watchdog for system notifications)" % args.interval
    else:
        how = "checked every %g s" % args.interval
    target = ("and sending to %s " % args.host) if args.host else ""
    print("Watching %s, changes %s." % (HERE, how))
    print("Building %son every change (Ctrl+C to stop)." % target, flush=True)

    state = snapshot()
    try:
        if args.now:
            run_once(args)
        while True:
            state, changes = wait_for_change(state, notifier, args.interval, 0.3)
            print()
            for path in changes:
                print("Changed: %s" % os.path.relpath(path, HERE))
            run_once(args)  # a file saved during the build is found by the next check
    except KeyboardInterrupt:
        print("\nStopped.")
        return 0
    finally:
        if observer:
            observer.stop()
            observer.join(2.0)


if __name__ == "__main__":
    sys.exit(main())
