#!/usr/bin/env python3
"""E2E: a client that uses its port again for a new connection is served at once.

The device keeps a connection that it closed first in TIME-WAIT for 120 s. A client
is free to use the port again before that, and picks one of its own accord now and
then. The second connection has to come up like the first.

    ./run-tests --suite tcp-port-reuse u64
"""

import argparse
import errno
import socket
import sys
import time
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import cli  # noqa: E402
import machine as machine_lib  # noqa: E402
import targets  # noqa: E402
from api import UltimateApi  # noqa: E402
from report import (Failure, check, detail, format_exception, note_assumed_fix,  # noqa: E402
                    suite_fail, suite_ok, suite_skip)

SUITE = "tcp_port_reuse_test"
CONNECT_S = 0.8         # less than the 1 s after which a client repeats an unanswered SYN
ROUNDS = 5
CLOSE_S = 2.0           # how long the end of the old connection may take on a slow link


class NoConnection(Failure):
    """The connect got no answer within CONNECT_S."""

    def __init__(self, local_port: int) -> None:
        super().__init__(f"no connection from port {local_port} within {CONNECT_S} s")
        self.local_port = local_port


def get(host: str, port: int, password: str | None, local_port: int = 0) -> tuple[int, float]:
    """One GET /v1/version on a connection of its own: `(client port, seconds to connect)`.

    It reads to the end, so the device closes first and the client keeps nothing of the connection."""
    with socket.socket() as sock:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind(("", local_port))
        local_port = sock.getsockname()[1]
        sock.settimeout(CONNECT_S)
        deadline = time.monotonic() + CLOSE_S
        while True:
            started = time.monotonic()
            try:
                sock.connect((host, port))
                break
            except TimeoutError:
                raise NoConnection(local_port) from None
            except OSError as exc:      # this computer still waits for the last acknowledgement of the old connection
                if exc.errno != errno.EADDRNOTAVAIL or started > deadline:
                    raise
            time.sleep(0.02)
        seconds = time.monotonic() - started
        sock.settimeout(5.0)
        secret = f"X-Password: {password}\r\n" if password else ""
        sock.sendall(f"GET /v1/version HTTP/1.1\r\nHost: {host}\r\n{secret}Connection: close\r\n\r\n".encode())
        answer = b""
        while data := sock.recv(4096):
            answer += data
        if not answer.startswith(b"HTTP/1.1 200"):
            raise Failure(f"GET /v1/version answered {answer[:60]!r}")
        return local_port, seconds


def used_again(host: str, port: int, password: str | None) -> None:
    slowest = 0.0
    lost: list[int] = []
    done = 0
    while done < ROUNDS:
        try:
            local_port, _ = get(host, port, password)
            for _ in range(2):
                slowest = max(slowest, get(host, port, password, local_port)[1])
            done += 1
        except NoConnection as exc:
            # One can be a packet that was lost. The device still waits for the end of that handshake, so take a new port.
            lost.append(exc.local_port)
            if len(lost) > 1:
                raise Failure(f"no connection from the ports {lost} within {CONNECT_S} s") from None
    detail(f"slowest connect from a port used before: {slowest * 1000:.0f} ms")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser, timeout=5.0, colour=False)
    args = parser.parse_args()
    target = targets.device_of(args.host)
    info = UltimateApi(args.host, args.password or None, args.timeout).info()
    machine = machine_lib.identify(target, lambda: (str(info.product), str(info.firmware_version)))
    absent = machine.missing_fix(machine_lib.TCP_PORT_REUSE)
    if absent:
        suite_skip(SUITE, absent)
        return 0
    if machine.assumed_fix(machine_lib.TCP_PORT_REUSE):
        note_assumed_fix(machine_lib.TCP_PORT_REUSE, machine.kind)
    try:
        with check("a new connection from a port that was used a moment ago"):
            used_again(target, targets.parse(args.host).rest_port, args.password or None)
    except (Failure, OSError) as exc:
        suite_fail(SUITE, format_exception(exc))
        return 1
    suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
