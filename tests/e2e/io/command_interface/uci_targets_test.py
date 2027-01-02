#!/usr/bin/env python3
# E2E: Verifies UCI transport state machine, command completion, and reply framing.

"""End-to-end check of the Ultimate Command Interface over the cartridge registers.

Regression guard for GideonZ/1541ultimate#740: CTRL_CMD_LOAD_REU ($08) and
CTRL_CMD_SAVE_REU ($09) never returned, so the command interface stayed BUSY for
every target until the machine was power-cycled.

It also covers the transport state machine, the control target's rejection paths,
and reply framing on the SoftIEC target, whose single-part replies were announced
as "Data More" and left a client waiting for a block that is never sent. On
Ultimate 64 hardware it verifies the runtime RGB palette commands, and the
palette packets a VIC stream opted into with palette=1 carries, and restores the
palette before exiting.

Every expected value here was taken from the firmware and confirmed against a
real device. The manuals under doc/ ("Ultimate Command Interface - Register API",
and the per-target summaries) describe the intended design and are useful
background, but they have drifted from the implementation in places, so they are
not used as the source of truth. Where the two differ, this suite follows the
firmware and says so at the assertion.

The registers live at $DF1B-$DF1F and are reached through REST
machine:readmem / machine:writemem, which perform DMA cycles on the cartridge
bus. No 6502 code is involved.

  $DF1C  write: control (bit 0 PUSH_CMD, bit 1 DATA_ACC, bit 2 ABORT, bit 3 CLR_ERR)
         read:  status  (bit 0 CMD_BUSY, bit 1 DATA_ACC, bit 2 ABORT_P, bit 3 ERROR,
                         bits 4-5 state, bit 6 STAT_AV, bit 7 DATA_AV)
  $DF1D  write: command byte queue;  read: identification ($C9, or $49 on IRQ)
  $DF1E  read:  response data queue
  $DF1F  read:  status data queue

Command bytes go into $DF1D one REST call at a time on purpose: machine:writemem
writes an ascending span, so a single multi-byte write would land on $DF1E onwards.
Only $DF1C is polled for the same reason -- a span read starting there would pop
the response and status queues.

Supported on any Ultimate whose FPGA provides the command interface. The suite
enables the "Command Interface" setting, changes REU settings, and restores all of
them on exit.
"""

import argparse
import ftplib
import itertools
import json
import secrets
import select
import socket
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import assembler  # noqa: E402
import cli  # noqa: E402
from api import UltimateApi  # noqa: E402
import ftp as ftp_lib
import profiles
import rest as rest_lib
import machine as machine_lib
import streams as stream_lib
import targets
from report import (
    FAIL, Failure, OK, SKIP, check, check_skip, check_start, detail,
    format_exception, section, suite_fail, suite_ok, warn)


READMEM_PATH = "/v1/machine:readmem"
WRITEMEM_PATH = "/v1/machine:writemem"
RESET_PATH = "/v1/machine:reset"

CONFIG_CATEGORY = "C64 and Cartridge Settings"
CFG_CMD_IF = "Command Interface"
CFG_REU_ENABLE = "RAM Expansion Unit"
CFG_REU_IMAGE = "REU Preload Image"
CFG_REU_SIZE = "REU Size"
CFG_REU_OFFSET = "REU Preload Offset"
# Everything the suite writes, captured before the first change and put back at the end.
OWNED_SETTINGS = (CFG_CMD_IF, CFG_REU_ENABLE, CFG_REU_IMAGE, CFG_REU_SIZE, CFG_REU_OFFSET)

REG_KERNAL_DEVICE = 0xDF1B
REG_CONTROL = 0xDF1C
REG_COMMAND = 0xDF1D
REG_RESPONSE = 0xDF1E
REG_STATUS = 0xDF1F

CTRL_PUSH_CMD = 0x01
CTRL_DATA_ACC = 0x02
CTRL_ABORT = 0x04
CTRL_CLR_ERR = 0x08

ST_ERROR = 0x08
ST_STATE_MASK = 0x30
ST_STATE_IDLE = 0x00
ST_STATE_BUSY = 0x10
ST_STATE_DATA_LAST = 0x20
ST_STATE_DATA_MORE = 0x30
ST_STAT_AV = 0x40
ST_DATA_AV = 0x80
STATE_NAMES = {ST_STATE_IDLE: "Idle", ST_STATE_BUSY: "Command Busy",
               ST_STATE_DATA_LAST: "Data Last", ST_STATE_DATA_MORE: "Data More"}
STATUS_FLAGS = ((0x01, "CMD_BUSY"), (0x02, "DATA_ACC"), (0x04, "ABORT_P"), (ST_ERROR, "ERROR"),
                (ST_STAT_AV, "STAT_AV"), (ST_DATA_AV, "DATA_AV"))

# Dispatch layer: the low nibble of the first command byte selects the target,
# bit 7 asks for a command that sends no reply at all.
TARGET_NO_REPLY = 0x80
TARGET_CONTROL = 0x04
TARGET_SOFTIEC = 0x05
# 1 and 2 are Ultimate DOS, 3 network, 4 control, 5 SoftIEC, 6 HTTP. $0F is the
# highest target the dispatcher can address and nothing registers there.
TARGET_UNREGISTERED = 0x0F

CTRL_CMD_IDENTIFY = 0x01
CTRL_CMD_LOAD_REU = 0x08
CTRL_CMD_SAVE_REU = 0x09
CTRL_CMD_U64_SAVEMEM = 0x0F
CTRL_CMD_GET_HWINFO = 0x28
CTRL_CMD_GET_DRVINFO = 0x29
CTRL_CMD_LOAD_CONFIG = 0x50
CTRL_CMD_GET_PALETTE = 0x51
CTRL_CMD_SET_PALETTE = 0x52
CTRL_CMD_SET_PALETTE_COLOR = 0x53
CTRL_CMD_RESET_PALETTE = 0x54
# The debug stream's default destination, from the firmware's stream settings.
DEBUG_GROUP = "239.0.1.66"
DEBUG_PORT = 11002
# Longer than the one-second palette repeat, so a leaked opt-in cannot hide.
PALETTE_QUIET_SECONDS = 1.5
# From the device answering to the palette packet arriving. The repeat is a
# second, so only a send on the event itself makes it this soon.
PALETTE_PROMPT_SECONDS = 0.3
# A gap in the video longer than this is the stream stopping, not the network.
VIDEO_STALL_SECONDS = 0.1
PALETTE_BURST_SOURCE = Path(__file__).with_name("vic_palette_burst.asm")
PALETTE_BURST_STATUS = 0xC000
PALETTE_BURST_READY = 0xA4
PALETTE_BURST_RUNNING = 0xA5
PALETTE_BURST_DONE = 0x5A
# 60 frames take 1.0 s on NTSC and 1.2 s on PAL.
PALETTE_BURST_SECONDS = 1.5
PALETTE_BURST_GO = 0xC003
SOFTIEC_CMD_IDENTIFY = 0x01
SOFTIEC_CMD_LOAD_SU = 0x10
SOFTIEC_CMD_GET_FATNAME = 0x22
# GET_DRVINFO reports one three-byte entry (type, bus id, powered) per device. The
# Software IEC drive and the printer are IEC slaves and carry their own type byte.
DRVINFO_ENTRY_BYTES = 3
DRVINFO_CURRENT_BUS_ID = 0x00
DRVINFO_SLAVE_TYPES = {"IEC Drive": 0x0F, "Printer Emulation": 0x50}
SOFTIEC_CMD_GET_IECNAME = 0x23
# No target implements $7F, so it reaches the unknown-command path.
CMD_UNIMPLEMENTED = 0x7F

STATUS_OK = b"00,OK"
STATUS_UNKNOWN_COMMAND = b"21,UNKNOWN COMMAND"
STATUS_INVALID_PARAMS = b"81,INVALID PARAMS"
STATUS_REU_DISABLED = b"84,REU NOT ENABLED"
STATUS_REU_CANNOT_OPEN = b"85,REU FILE CANNOT BE OPENED"
STATUS_REU_NOT_SAVED = b"86,REU OFFSET > SIZE. NOT SAVED"
# The SoftIEC target answers with a single status byte, not with text.
SOFTIEC_OK = b"\x00"
SOFTIEC_FILE_NOT_FOUND = b"\x01"
SOFTIEC_UNKNOWN_COMMAND = b"\x04"
SOFTIEC_NOT_LOADED = b"\x05"

# Any filename bytes will do for the REU commands: the handler takes the image path
# from the "REU Preload Image" setting, not from the command. They are here only to
# push the command past the five-byte minimum length that selects the REU code path.
REU_FILENAME = b"REU.IMG"
# A path that must not exist, so LoadREU fails to open it and writes a status
# string into the reply buffer. That string is what the uppercase conversion in
# control_target.cc used to loop on forever. Absence is asserted, not assumed:
# if the file were there, a correct device would load it and report success.
ABSENT_IMAGE = "/Temp/uci_e2e_absent.reu"
# The smallest REU with a preload offset at its end. SaveREU rejects that before it
# touches storage, so SAVE_REU can be exercised on a path that writes a status
# string without renaming or writing any file.
OVERSIZE_OFFSET_SIZE = "128 KB"
OVERSIZE_OFFSET = "128 KB"
# Issue #740 reproduced the hang with an image present as well as absent. The
# reporter used a 16384-byte file, so this uses the same size. It is uploaded over
# FTP for the run and deleted afterwards.
PRESENT_IMAGE = "/Temp/uci_e2e_present.reu"
PRESENT_IMAGE_BYTES = 16384
# 128 KB REU with no preload offset, so a load of the file above transfers all of it
# and the expected byte count does not depend on the device's configured REU size.
MATRIX_REU_SIZE = "128 KB"
MATRIX_REU_OFFSET = "0 KB"
# The issue sends the filename at offset 2, and once at offset 4 behind two zero
# bytes, to rule out a framing mistake. Neither reaches the handler, which takes the
# path from the setting, but both have to complete.
FILENAME_OFFSETS = (2, 4)
# "#" selects the buffer stream, which GET_FATNAME answers with a fixed string
# without resolving a partition or touching the file system. A plain file name
# would be answered from the current SoftIEC partition, and would report an
# invalid directory on a device whose partition is not set up.
FATNAME_CHANNEL = 0x02
FATNAME_BUFFER_STREAM = b"#"
FATNAME_BUFFER_REPLY = b"/buffer"
# LOAD_SU opens a file for reading. A name that does not exist makes it report
# "file not found" without creating or changing anything. cmd_load_su() reads the
# secondary address, verify flag, load address and end address from bytes 2 to 7
# and starts the name at byte 8, so all six have to be present before the name.
LOAD_SU_MISSING = bytes(6) + b"NOSUCHFILE"
# GET_IECNAME answers a type byte and the CBM name of a host file. An x00 file carries
# its CBM name in a 26 byte header that starts "C64File" and a zero (SI-144). Both files
# go to the RAM disk for the run: one with the header, and one named the same way
# without it.
X00_WRAPPED = "/Temp/UCIGAME.P00"
X00_PLAIN = "/Temp/UCIPLAIN.P00"
X00_CBM_NAME = b"MY GAME"
X00_HEADER = b"C64File\0" + X00_CBM_NAME.ljust(16, b"\0") + b"\0\0"
# The first reply byte is the drive's file type: 0 for a name without a CBM type, 1 PRG.
IEC_TYPE_ANY = 0
IEC_TYPE_PRG = 1
# LOAD_CONFIG and SAVEMEM take a file name from the command. The command buffer is not
# cleared between commands, so each is sent once with a longer name and then with a short
# one, whose name has to end with the command and not run into the rest of the first
# (#1155). A config file of only a comment loads without changing a setting; an empty
# one is not kept on the RAM disk (measured on an Ultimate II+L, 3.15a). These four names
# carry a token of their own run, so the two scenarios never touch a file they did not create.
RUN_ID = secrets.token_hex(4)
CONFIG_FILE = f"/Temp/uci_e2e_{RUN_ID}.cfg"
CONFIG_LONGER_ABSENT = f"/Temp/uci_e2e_{RUN_ID}_a_longer_name_nobody_has.cfg"
SAVEMEM_FILE = f"/Temp/uci_e2e_mem_{RUN_ID}.bin"
SAVEMEM_LONGER = f"/Temp/uci_e2e_mem_{RUN_ID}_saved_under_a_longer_name.bin"
SAVEMEM_PREFIX = SAVEMEM_FILE.rsplit("/", 1)[1].split(".")[0]
STATUS_CANNOT_OPEN_CONFIG = b"88,CANNOT OPEN CONFIG FILE"

BUSY_TIMEOUT_SECONDS = 15.0
BUSY_POLL_SECONDS = 0.05
ABORT_TIMEOUT_SECONDS = 5.0
RELEASE_TIMEOUT_SECONDS = 5.0
# How often a request that can be repeated safely is retried when the device's
# connection pool is momentarily full, and how long to wait in between.
CONNECT_ATTEMPTS = 3
CONNECT_RETRY_SECONDS = 2.0
NO_REPLY_TIMEOUT_SECONDS = 5.0
MAX_QUEUE_BYTES = 1024
RESET_SETTLE_SECONDS = 3.0

TESTS = [
    "transport",
    "control-target",
    "palette",
    "issue-740-matrix",
    "save-reu-offset-past-end",
    "load-reu-disabled",
    "save-reu-disabled",
    "softiec-single-part-reply",
    "get-drvinfo",
    "softiec-x00-name",
    "softiec-setting-modes",
    "load-config-name",
    "savemem-name",
    "palette-stream",
    "interface-usable-after",
]
# What a shallow profile runs: smoke shows that a command and its reply get through.
SMOKE_TESTS = ["transport"]
QUICK_TESTS = [*SMOKE_TESTS, "control-target", "get-drvinfo", "interface-usable-after"]


def tests_for_profile() -> list[str]:
    if profiles.includes(profiles.STANDARD):
        return TESTS
    return QUICK_TESTS if profiles.includes(profiles.QUICK) else SMOKE_TESTS


class Wedged(Failure):
    """The command interface never left Command Busy: issue #740's failure mode."""


def describe_status(status: int) -> str:
    flags = [name for bit, name in STATUS_FLAGS if status & bit]
    state = STATE_NAMES[status & ST_STATE_MASK]
    return f"${status:02X} ({state}{', ' + '|'.join(flags) if flags else ''})"


def as_int32(reply: bytes) -> int:
    return int.from_bytes(reply[:4], "little", signed=True)


class RestSession:
    def __init__(self, host: str, password: str | None, timeout: float) -> None:
        self.target = targets.parse(host)
        self.host = self.target.device
        # The command interface registers are decoded on the C64 expansion bus,
        # not inside the cartridge, so the machine that reads them back has to
        # be the one driving that bus. A cartridge cannot read its own decode
        # through its own DMA cycle: measured on u2@c64u with the interface
        # enabled, $DF1B-$DF1F read back 0B 00 DD 00 1C from the cartridge and
        # 0B 00 C9 00 00 from the computer, where $DF1D = $C9 is the
        # identification byte. Only these registers move; everything else this
        # suite reads is ordinary memory and stays with the cartridge.
        self.register_host = self.target.computer
        self.password = password
        self.timeout = timeout

    def machine(self) -> machine_lib.Machine:
        """Which machine this is, asked once of the device's /v1/info."""
        def fetch() -> tuple[str, str]:
            status, body = self.request("GET", "/v1/info", repeatable=True)
            if status != 200:
                raise Failure(f"GET /v1/info returned HTTP {status}: {body[:200]!r}")
            info = json.loads(body)
            return info.get("product", ""), info.get("firmware_version", "")
        return machine_lib.identify(self.host, fetch)

    def request(self, method: str, path: str, params: dict[str, object] | None = None,
                repeatable: bool = False, host: str | None = None,
                data: bytes | None = None) -> tuple[int, bytes]:
        url = f"http://{host or self.target.host_for(path)}{path}"
        if params:
            url += "?" + urllib.parse.urlencode(params)
        headers = {"X-Password": self.password} if self.password else {}
        if data is not None:
            headers["Content-Type"] = "application/octet-stream"
        request = urllib.request.Request(url, data=data, headers=headers, method=method)
        # Transport and retry policy come from tests/lib/rest.py; see
        # rest.may_retry. `repeatable` is this suite's word for idempotent: a
        # register read applies nothing, so it may go again after the request
        # was sent, while a register write may not.
        try:
            with rest_lib.retrying_urlopen(request, self.timeout,
                                           idempotent=repeatable) as response:
                return response.status, response.read()
        except urllib.error.HTTPError as exc:
            # An HTTP status is an answer, not a transport failure, so it is never
            # retried. HTTPError also holds the connection open until it is
            # collected, and this suite opens one per register access, so close it
            # here rather than later.
            with exc:
                return exc.code, exc.read()
        except (OSError, TimeoutError, urllib.error.URLError) as exc:
            raise Failure(f"{method} {url} failed: {format_exception(exc)}") from exc

    def readmem(self, address: int, length: int, repeatable: bool = False) -> bytes:
        status, body = self.request(
            "GET", READMEM_PATH, params={"address": f"{address:04x}", "length": length},
            repeatable=repeatable, host=self.register_host
        )
        if status != 200 or len(body) != length:
            raise Failure(f"readmem(${address:04X}) failed with HTTP {status}: {body[:200]!r}")
        return body

    def peek(self, address: int, repeatable: bool = False) -> int:
        return self.readmem(address, 1, repeatable)[0]

    def poke(self, address: int, value: int) -> None:
        status, body = self.request(
            "PUT", WRITEMEM_PATH, params={"address": f"{address:04x}", "data": f"{value:02x}"},
            host=self.register_host
        )
        if status != 200:
            raise Failure(f"writemem(${address:04X}, ${value:02X}) failed with HTTP {status}: {body[:200]!r}")

    def get_config(self, category: str) -> dict[str, object]:
        status, body = self.request("GET", f"/v1/configs/{urllib.parse.quote(category)}", repeatable=True)
        if status != 200:
            raise Failure(f"GET config {category!r} failed with HTTP {status}: {body[:200]!r}")
        return json.loads(body.decode("utf-8"))[category]

    def set_config(self, category: str, item: str, value: str) -> None:
        path = f"/v1/configs/{urllib.parse.quote(category)}/{urllib.parse.quote(item)}"
        status, body = self.request("PUT", path, params={"value": value})
        if status != 200:
            raise Failure(f"PUT config {category!r}/{item!r}={value!r} failed with HTTP {status}: {body[:200]!r}")

    def file_info(self, path: str) -> dict[str, object] | None:
        quoted = urllib.parse.quote(path.lstrip("/"))
        status, body = self.request("GET", f"/v1/files/{quoted}:info", repeatable=True)
        if status == 404:
            return None
        if status != 200:
            raise Failure(f"files:info for {path!r} returned HTTP {status}: {body[:200]!r}")
        return json.loads(body.decode("utf-8"))["files"]

    def file_exists(self, path: str) -> bool:
        return self.file_info(path) is not None

    def file_size(self, path: str) -> int:
        info = self.file_info(path)
        if info is None:
            raise Failure(f"{path} does not exist on the device")
        return int(info["size"])

    def reset(self) -> None:
        status, body = self.request("PUT", RESET_PATH)
        if status != 200:
            raise Failure(f"reset failed with HTTP {status}: {body[:200]!r}")

    def run_prg(self, program: bytes) -> None:
        status, body = self.request("POST", "/v1/runners:run_prg", data=program)
        if status != 200:
            raise Failure(f"runners:run_prg returned HTTP {status}: {body[:200]!r}")


class FtpFixture:
    """Files this suite puts on the device, over FTP because REST cannot delete."""

    def __init__(self, host: str, password: str | None, timeout: float) -> None:
        self.host = targets.device_of(host)
        self.password = password or ""
        self.timeout = timeout
        self.created: list[str] = []

    def _open(self) -> ftplib.FTP:
        return ftp_lib.connect(self.host, self.password, self.timeout)

    def _close(self, ftp: ftplib.FTP) -> None:
        ftp_lib.close(ftp)

    def upload(self, path: str, data: bytes) -> None:
        ftp = self._open()
        try:
            ftp_lib.store(ftp, path, data)
            self.created.append(path)
        except Exception as exc:
            raise Failure(f"FTP upload of {path!r} failed: {exc}") from exc
        finally:
            self._close(ftp)

    def track(self, directory: str, prefix: str) -> list[str]:
        """Note for cleanup every file in `directory` whose name starts with `prefix`."""
        ftp = self._open()
        try:
            found = [f"{directory}/{name.rsplit('/', 1)[-1]}"
                     for name in ftp_lib.names(ftp, directory, prefix)]
        finally:
            self._close(ftp)
        self.created.extend(p for p in found if p not in self.created)
        return found

    def cleanup(self) -> bool:
        """Delete what this suite created. Returns False if anything is left."""
        if not self.created:
            return True
        ok = True
        ftp = None
        try:
            ftp = self._open()
            for path in list(self.created):
                try:
                    ftp.delete(path)
                    self.created.remove(path)
                except Exception as exc:
                    warn(f"could not delete {path}: {exc}")
                    ok = False
        except Exception as exc:
            warn(f"FTP cleanup failed: {exc}")
            return False
        finally:
            if ftp is not None:
                self._close(ftp)
        return ok


class Uci:
    """The $DF1C-$DF1F transport, one REST DMA cycle per register access."""

    def __init__(self, session: RestSession, busy_timeout: float) -> None:
        self.session = session
        self.busy_timeout = busy_timeout

    def status(self) -> int:
        # Reading $DF1C has no side effect, unlike the response and status FIFOs.
        return self.session.peek(REG_CONTROL, repeatable=True)

    def control(self, bits: int) -> None:
        self.session.poke(REG_CONTROL, bits)

    def state(self) -> int:
        return self.status() & ST_STATE_MASK

    def release(self) -> bool:
        """Accept any pending data and clear a stale error, until the state is Idle.

        Accepting data from "Data More" returns to Command Busy while the target
        prepares the next block, so this has to keep trying rather than assume one
        write is enough.
        """
        deadline = time.time() + RELEASE_TIMEOUT_SECONDS
        while True:
            self.control(CTRL_DATA_ACC)
            self.control(CTRL_CLR_ERR)
            if self.state() == ST_STATE_IDLE:
                return True
            if time.time() > deadline:
                return False
            time.sleep(BUSY_POLL_SECONDS)

    def abort_to_idle(self) -> bool:
        """Ask the Ultimate to abandon the exchange, the documented way back to Idle."""
        self.control(CTRL_ABORT)
        if not self.wait_for_state(ST_STATE_IDLE, ABORT_TIMEOUT_SECONDS):
            return False
        self.control(CTRL_CLR_ERR)
        return True

    def wait_for_state(self, wanted: int, timeout: float) -> bool:
        deadline = time.time() + timeout
        while True:
            if self.state() == wanted:
                return True
            if time.time() > deadline:
                return False
            time.sleep(BUSY_POLL_SECONDS)

    def require_idle(self, when: str) -> None:
        status = self.status()
        if (status & ST_STATE_MASK) != ST_STATE_IDLE:
            raise Failure(f"command interface is not idle {when}: {describe_status(status)}")
        if status & ST_ERROR:
            raise Failure(f"command interface reports a command error {when}: {describe_status(status)}")

    def push(self, command: bytes) -> None:
        """Queue the command bytes and hand them to the Ultimate."""
        for byte in command:
            self.session.poke(REG_COMMAND, byte)
        self.control(CTRL_PUSH_CMD)

    def wait_for_reply(self, command: bytes) -> int:
        started = time.time()
        while True:
            status = self.status()
            if (status & ST_STATE_MASK) in (ST_STATE_DATA_LAST, ST_STATE_DATA_MORE):
                return status
            if time.time() - started > self.busy_timeout:
                raise Wedged(
                    f"command {command.hex(' ') or '<empty>'} never left Command Busy after "
                    f"{self.busy_timeout:.0f}s: {describe_status(status)}. The command "
                    f"interface is now wedged for every target (issue #740). "
                    f"Measured on u2@c64u, 2026-09-04: machine:reset, machine:reboot "
                    f"and injected keys do not release it, a power cycle always does, "
                    f"and it came back once after a runners:run_prg on the same "
                    f"machine. Try run_prg first, it is much cheaper."
                )
            time.sleep(BUSY_POLL_SECONDS)

    def drain(self) -> tuple[bytes, bytes]:
        return (bytes(self._drain(ST_DATA_AV, REG_RESPONSE, "response")),
                bytes(self._drain(ST_STAT_AV, REG_STATUS, "status")))

    def _drain(self, available_bit: int, register: int, what: str) -> bytearray:
        out = bytearray()
        while self.status() & available_bit:
            out.append(self.session.peek(register))
            if len(out) > MAX_QUEUE_BYTES:
                raise Failure(f"{what} queue did not drain within {MAX_QUEUE_BYTES} bytes: {bytes(out)[:80]!r}")
        return out

    def transact(self, command: bytes) -> tuple[bytes, bytes]:
        """Push one command and return (response data, status text).

        Every command this suite sends is answered in one part, so the reply has to
        arrive in the Data Last state. A single-part reply announced as Data More
        makes a client that follows the protocol accept the data and then wait for a
        block that never comes.
        """
        self.release()
        self.require_idle("before pushing a command")
        started = time.time()
        self.push(command)
        status = self.wait_for_reply(command)
        elapsed = time.time() - started

        if (status & ST_STATE_MASK) != ST_STATE_DATA_LAST:
            raise Failure(
                f"command {command.hex(' ')} replied in state {describe_status(status)}; "
                f"this reply is sent in one part, so the state has to be Data Last"
            )

        data, text = self.drain()
        self.control(CTRL_DATA_ACC)
        self.require_idle("after accepting the reply")
        detail(f"{command.hex(' ') or '<empty>'} -> {elapsed:.2f}s, data {data!r}, status {text!r}")
        return data, text


def expect(uci: Uci, label: str, command: bytes, status: bytes,
           reply: bytes | None = None, reply_prefix: bytes | None = None) -> bytes:
    """Run one command and check the documented status and reply."""
    with check(label):
        got_reply, got_status = uci.transact(command)
        if got_status != status:
            raise Failure(f"{label}: expected status {status!r}, got {got_status!r}")
        if reply is not None and got_reply != reply:
            raise Failure(f"{label}: expected reply {reply!r}, got {got_reply!r}")
        if reply_prefix is not None and not got_reply.startswith(reply_prefix):
            raise Failure(f"{label}: expected a reply starting with {reply_prefix!r}, got {got_reply!r}")
        return got_reply


def expect_uppercase(message: str, scenario: str) -> None:
    """The whole reply text must be uppercased, not just its first character.

    The conversion in control_target.cc used to re-read the same byte forever
    instead of advancing, so it never got past character one.
    """
    lowercase = [c for c in message if c.islower()]
    if lowercase:
        raise Failure(
            f"{scenario}: reply text was not fully uppercased, "
            f"{len(lowercase)} lowercase character(s) in {message!r}"
        )


def run_transport(uci: Uci) -> bool:
    """The transport state machine of the Register API, independent of any target."""
    scenario = "transport"

    # run_task() handles a zero-length command itself: it answers with an empty data
    # block instead of handing anything to a target.
    expect(uci, f"{scenario}: an empty command returns an empty reply", b"", b"", reply=b"")

    # Nothing registers on target $0F, so the dispatcher's placeholder answers.
    expect(uci, f"{scenario}: unregistered target answers IDENTIFY",
           bytes([TARGET_UNREGISTERED, CTRL_CMD_IDENTIFY]), STATUS_OK, reply=b"NO TARGET")
    expect(uci, f"{scenario}: unregistered target rejects anything else",
           bytes([TARGET_UNREGISTERED, CMD_UNIMPLEMENTED]), STATUS_UNKNOWN_COMMAND, reply=b"")

    with check(f"{scenario}: a no-reply command returns straight to Idle"):
        uci.release()
        uci.require_idle("before pushing a no-reply command")
        uci.push(bytes([TARGET_CONTROL | TARGET_NO_REPLY, CTRL_CMD_IDENTIFY]))
        if not uci.wait_for_state(ST_STATE_IDLE, NO_REPLY_TIMEOUT_SECONDS):
            raise Failure(
                f"{scenario}: expected Idle within {NO_REPLY_TIMEOUT_SECONDS:.0f}s of a "
                f"no-reply command, got {describe_status(uci.status())}"
            )
        status = uci.status()
        if status & (ST_DATA_AV | ST_STAT_AV | ST_ERROR):
            raise Failure(
                f"{scenario}: a no-reply command left data, status or an error behind: "
                f"{describe_status(status)}"
            )

    with check(f"{scenario}: pushing while a reply is pending sets and clears ERROR"):
        uci.release()
        uci.push(bytes([TARGET_CONTROL, CTRL_CMD_IDENTIFY]))
        uci.wait_for_reply(b"\x04\x01")
        # Strobe PUSH_CMD on its own. Queueing command bytes first would leave them
        # in the command queue when the push is rejected, and the interface only
        # resets the data and status queues, not that one.
        uci.control(CTRL_PUSH_CMD)
        status = uci.status()
        if not (status & ST_ERROR):
            raise Failure(
                f"{scenario}: pushing a command while the interface was not idle should set "
                f"ERROR, got {describe_status(status)}"
            )
        uci.control(CTRL_CLR_ERR)
        status = uci.status()
        if status & ST_ERROR:
            raise Failure(f"{scenario}: CLR_ERR did not clear the error: {describe_status(status)}")
        # The reply that was already there has to survive the rejected push.
        data, text = uci.drain()
        uci.control(CTRL_DATA_ACC)
        if not data.startswith(b"CONTROL TARGET") or text != STATUS_OK:
            raise Failure(f"{scenario}: the pending reply was damaged: data {data!r}, status {text!r}")
        uci.require_idle("after recovering from a state error")

    with check(f"{scenario}: the next command is not prefixed by leftover bytes"):
        # If anything were left in the command queue, this GET_HWINFO would be read
        # as the IDENTIFY in front of it and would answer with the target name.
        reply, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_HWINFO, 0x00]))
        if text != STATUS_OK:
            raise Failure(f"{scenario}: expected status {STATUS_OK!r}, got {text!r}")
        if not reply or reply.startswith(b"CONTROL TARGET"):
            raise Failure(
                f"{scenario}: GET_HWINFO answered {reply!r}, which is the reply to the "
                f"preceding IDENTIFY; the command queue still held it"
            )

    with check(f"{scenario}: ABORT releases a pending reply back to Idle"):
        uci.release()
        uci.push(bytes([TARGET_CONTROL, CTRL_CMD_IDENTIFY]))
        uci.wait_for_reply(b"\x04\x01")
        if not uci.abort_to_idle():
            raise Failure(
                f"{scenario}: the interface did not return to Idle within "
                f"{ABORT_TIMEOUT_SECONDS:.0f}s of an abort: {describe_status(uci.status())}"
            )

    return True


def run_control_target(uci: Uci) -> bool:
    """Control target identification and the commands it has to reject."""
    scenario = "control-target"
    expect(uci, f"{scenario}: IDENTIFY answers with the target name",
           bytes([TARGET_CONTROL, CTRL_CMD_IDENTIFY]), STATUS_OK, reply_prefix=b"CONTROL TARGET")
    expect(uci, f"{scenario}: an unimplemented command is reported as unknown",
           bytes([TARGET_CONTROL, CMD_UNIMPLEMENTED]), STATUS_UNKNOWN_COMMAND, reply=b"")
    # Both REU commands share one handler that needs at least five command bytes.
    expect(uci, f"{scenario}: LOAD_REU without a filename is rejected, not run",
           bytes([TARGET_CONTROL, CTRL_CMD_LOAD_REU]), STATUS_INVALID_PARAMS, reply=b"")
    expect(uci, f"{scenario}: SAVE_REU without a filename is rejected, not run",
           bytes([TARGET_CONTROL, CTRL_CMD_SAVE_REU]), STATUS_INVALID_PARAMS, reply=b"")
    expect(uci, f"{scenario}: GET_HWINFO rejects a device number it does not have",
           bytes([TARGET_CONTROL, CTRL_CMD_GET_HWINFO, 0x02]), STATUS_INVALID_PARAMS, reply=b"")
    return True


def run_palette(uci: Uci) -> bool:
    """Exercise the U64 runtime palette protocol without changing saved config."""
    scenario = "palette"
    product, status = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_HWINFO, 0x00]))
    if status != STATUS_OK:
        raise Failure(f"{scenario}: could not identify the product: {status!r}")
    # Asked, not inferred from the product name. The name test read "has no U64
    # palette hardware" from a string, and a C64 Ultimate is not called
    # "Ultimate 64", so all nine checks below were skipped on it. Measured on
    # C64 Ultimate 1.2RC: GET_PALETTE answers 00,OK with a valid 48-byte
    # palette, so the hardware is there and the checks belong on it. A machine
    # that genuinely does not serve the command says so, and that is the answer
    # this trusts.
    _, probe_status = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_PALETTE]))
    if probe_status == STATUS_UNKNOWN_COMMAND:
        detail(f"{scenario}: {product.decode('latin-1')} does not serve "
               f"GET_PALETTE; skipped")
        return True

    original = expect(
        uci, f"{scenario}: GET_PALETTE returns 16 RGB colors",
        bytes([TARGET_CONTROL, CTRL_CMD_GET_PALETTE]), STATUS_OK)
    if len(original) != 48:
        raise Failure(f"{scenario}: expected 48 palette bytes, got {len(original)}")

    try:
        with check(f"{scenario}: SET_PALETTE_COLOR changes only the requested color"):
            changed = bytearray(original)
            changed[-3:] = bytes(component ^ 0x5A for component in changed[-3:])
            command = bytes([TARGET_CONTROL, CTRL_CMD_SET_PALETTE_COLOR, 15]) + changed[-3:]
            reply, text = uci.transact(command)
            if text != STATUS_OK or reply:
                raise Failure(f"{scenario}: single-color set returned data {reply!r}, status {text!r}")
            actual, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_PALETTE]))
            if text != STATUS_OK or actual != bytes(changed):
                raise Failure(f"{scenario}: single-color readback was {actual!r}, expected {bytes(changed)!r}")

        expect(uci, f"{scenario}: color index 16 is rejected",
               bytes([TARGET_CONTROL, CTRL_CMD_SET_PALETTE_COLOR, 16, 0, 0, 0]),
               STATUS_INVALID_PARAMS, reply=b"")

        with check(f"{scenario}: SET_PALETTE replaces all 16 RGB colors"):
            replacement = bytes((i * 37 + 11) & 0xFF for i in range(48))
            reply, text = uci.transact(
                bytes([TARGET_CONTROL, CTRL_CMD_SET_PALETTE]) + replacement)
            if text != STATUS_OK or reply:
                raise Failure(f"{scenario}: full set returned data {reply!r}, status {text!r}")
            actual, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_PALETTE]))
            if text != STATUS_OK or actual != replacement:
                raise Failure(f"{scenario}: full-palette readback was {actual!r}, expected {replacement!r}")

        expect(uci, f"{scenario}: short SET_PALETTE payload is rejected",
               bytes([TARGET_CONTROL, CTRL_CMD_SET_PALETTE]) + original[:-1],
               STATUS_INVALID_PARAMS, reply=b"")
        expect(uci, f"{scenario}: GET_PALETTE rejects a payload",
               bytes([TARGET_CONTROL, CTRL_CMD_GET_PALETTE, 0]),
               STATUS_INVALID_PARAMS, reply=b"")

        with check(f"{scenario}: RESET_PALETTE restores the built-in C64 colors"):
            default_palette = bytes.fromhex(
                "000000 f7f7f7 8d2f34 6ad4cd 9835a4 4cb442 2c29b1 efef5d "
                "984e20 5b3800 d1676d 4a4a4a 7b7b7b 9fef93 6d6aef b2b2b2")
            reply, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_RESET_PALETTE]))
            if text != STATUS_OK or reply:
                raise Failure(f"{scenario}: reset returned data {reply!r}, status {text!r}")
            actual, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_PALETTE]))
            if text != STATUS_OK or actual != default_palette:
                raise Failure(f"{scenario}: reset palette readback was {actual!r}, expected {default_palette!r}")

        expect(uci, f"{scenario}: RESET_PALETTE rejects a payload",
               bytes([TARGET_CONTROL, CTRL_CMD_RESET_PALETTE, 0]),
               STATUS_INVALID_PARAMS, reply=b"")
    finally:
        with check(f"{scenario}: restore the original runtime palette"):
            reply, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_SET_PALETTE]) + original)
            if text != STATUS_OK or reply:
                raise Failure(f"{scenario}: restore returned data {reply!r}, status {text!r}")
            actual, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_PALETTE]))
            if text != STATUS_OK or actual != original:
                raise Failure(f"{scenario}: restored palette readback was {actual!r}")
    return True


class VicListener:
    """Drain the VIC stream on a thread of its own.

    A REST call with the stream running takes 80 ms or more, and one PAL frame
    is 50 datagrams every 20 ms, so a socket read only between calls overflows
    any receive buffer Linux grants without raising `net.core.rmem_max`. A
    thread keeps it drained whatever the main thread is waiting on.
    """

    def __init__(self, sock: socket.socket, addresses: set[str]) -> None:
        self.sock = sock
        self.addresses = addresses
        self.lock = threading.Lock()
        self.palettes: list[tuple[float, int, bytes]] = []
        self.video: list[tuple[float, int]] = []
        self.foreign: set[str] = set()
        self.error: Failure | None = None
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, name="vic-listener", daemon=True)

    def _run(self) -> None:
        while not self._stop.is_set():
            ready, _, _ = select.select([self.sock], (), (), 0.1)
            if not ready:
                continue
            try:
                data, sender = self.sock.recvfrom(2048)
            except OSError:
                continue
            now = time.monotonic()
            if sender[0] not in self.addresses:
                with self.lock:
                    self.foreign.add(sender[0])
                continue
            try:
                palette = stream_lib.palette_packet(data)
            except Failure as exc:
                with self.lock:
                    self.error = self.error or exc
                continue
            with self.lock:
                if palette is not None:
                    self.palettes.append((now, *palette))
                elif len(data) == stream_lib.PACKET_SIZE:
                    self.video.append((now, int.from_bytes(data[:2], "little")))

    def start(self) -> None:
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        self._thread.join(timeout=2.0)

    def raise_error(self) -> None:
        with self.lock:
            if self.error is not None:
                raise self.error

    def palettes_since(self, since: float) -> list[tuple[float, int, bytes]]:
        with self.lock:
            return [p for p in self.palettes if p[0] >= since]

    def video_since(self, since: float) -> list[tuple[float, int]]:
        with self.lock:
            return [v for v in self.video if v[0] >= since]

    def wait_palette(self, since: float, expected: bytes | None = None,
                     timeout: float = 2.0) -> tuple[float, int, bytes]:
        """The first palette packet after `since` carrying `expected`, if given."""
        deadline = time.monotonic() + timeout
        while True:
            self.raise_error()
            for packet in self.palettes_since(since):
                if expected is None or packet[2] == expected:
                    return packet
            if time.monotonic() >= deadline:
                seen = self.palettes_since(since)
                if seen:
                    raise Failure(f"last palette packet carried {seen[-1][2].hex()}, "
                                  f"expected {expected.hex() if expected else 'any'}")
                raise Failure(f"no palette packet arrived within {timeout:g} seconds")
            time.sleep(0.01)

    def expect_no_palette(self, seconds: float = PALETTE_QUIET_SECONDS) -> None:
        """Listen longer than one repeat, with video as the positive control."""
        since = time.monotonic()
        time.sleep(seconds)
        self.raise_error()
        video = self.video_since(since)
        if len(video) < 100:
            raise Failure(f"only {len(video)} video packets in {seconds:g} s, so the "
                          f"absence of palette packets proves nothing")
        palettes = self.palettes_since(since)
        if palettes:
            raise Failure(f"{len(palettes)} palette packets arrived on a stream that "
                          f"did not ask for them")


# More opted-in start/stop cycles than lwIP has UDP sockets (MEMP_NUM_UDP_PCB 12).
PALETTE_SOCKET_CYCLES = 20
# A multicast group in 224-231, which #871 moved from unicast to multicast.
PALETTE_LOW_MULTICAST_GROUP = "230.0.1.64"


def expected_burst_color(index: int) -> bytes:
    """Color 6 after the burst fixture's `index`th change, counting from 0."""
    return bytes(((13 * index) & 0xFF, (85 + 29 * index) & 0xFF, (170 + 47 * index) & 0xFF))


def run_palette_stream(session: RestSession, uci: Uci) -> bool:
    """Runtime palette packets on the VIC stream (#850), opted into with palette=1.

    Runs after the command-interface scenarios, so a machine that cannot stream
    to this host costs nothing but this scenario.
    """
    scenario = "palette-stream"
    _, probe_status = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_PALETTE]))
    if probe_status == STATUS_UNKNOWN_COMMAND:
        check_start(f"{scenario}: the machine has a runtime palette")
        check_skip("GET_PALETTE is not served")
        return True
    original, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_PALETTE]))
    if text != STATUS_OK or len(original) != 48:
        raise Failure(f"{scenario}: GET_PALETTE returned {len(original)} bytes, status {text!r}")

    video_address = f"{session.target.video_group}:{session.target.video_port}"
    machine = session.machine()
    if not machine.has_data_streams:
        check_start(f"{scenario}: the machine serves the VIC stream")
        check_skip(f"{machine.described} has no VIC stream")
        return True
    # Declared, not probed: a probe would skip exactly when the feature broke.
    offered = f"{scenario}: the firmware offers palette streams"
    if machine.skip_without_fix(machine_lib.VIC_PALETTE_STREAM, offered):
        return True
    with check(offered):
        status, body = session.request("PUT", "/v1/streams/video:start",
                                       params={"ip": video_address, "palette": 2})
        if status != 400 or b"Palette must be 0 or 1" not in body:
            raise Failure(f"video:start with palette=2 returned HTTP {status}: {body[:200]!r}; "
                          f"expected 400 'Palette must be 0 or 1'")

    api = UltimateApi(session.target, session.password)
    arming = stream_lib.Arming(api, session.target)
    addresses = stream_lib.source_addresses(session.target)
    if not addresses:
        raise Failure(f"{scenario}: could not resolve the VIC stream source address")
    sock = stream_lib.stream_socket(session.target.video_group, session.target.video_port)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 * 1024 * 1024)
    listener = VicListener(sock, addresses)
    listener.start()
    fixture_loaded = False
    fixture_released = False
    try:
        # Whether this host can see the stream at all is a property of the
        # bench, not of the firmware, so it decides a skip rather than a failure.
        if not arming.start("video", palette=0):
            reason = arming.failures.get("video", "")
            if "No Operational Network Interface" not in reason:
                raise Failure(f"{scenario}: video:start failed: {reason}")
            skip = "the VIC stream's network interface has no link"
        else:
            since = time.monotonic()
            time.sleep(1.0)
            skip = None
            if len(listener.video_since(since)) < 100:
                with listener.lock:
                    foreign = sorted(listener.foreign)
                skip = (f"the VIC stream arrives from {', '.join(foreign)}, not from "
                        f"{', '.join(sorted(addresses))}; name that address with -H"
                        if foreign else "no VIC stream packets reach this host")
        if skip:
            check_start(f"{scenario}: the VIC stream reaches this host")
            check_skip(skip)
            return True

        with check(f"{scenario}: a refused palette value leaves the debug stream running"):
            arming.stop("video")
            debug_sock = stream_lib.stream_socket(DEBUG_GROUP, DEBUG_PORT)
            try:
                status, body = session.request("PUT", "/v1/streams/debug:start",
                                               params={"ip": f"{DEBUG_GROUP}:{DEBUG_PORT}"})
                if status != 200:
                    raise Failure(f"debug:start returned HTTP {status}: {body[:200]!r}")
                for stream, value in (("video", 2), ("audio", 1), ("audio", 0)):
                    status, body = session.request(
                        "PUT", f"/v1/streams/{stream}:start",
                        params={"ip": video_address, "palette": value})
                    if status != 400:
                        raise Failure(f"{stream} stream with palette={value} returned "
                                      f"HTTP {status}: {body[:200]!r}")
                tuple(stream_lib.receive([debug_sock], addresses, 0.1))
                debug = sum(1 for _, _, mine in stream_lib.receive([debug_sock], addresses, 0.5)
                            if mine)
                if not debug:
                    raise Failure("the debug stream stopped for a request that was refused")
            finally:
                session.request("PUT", "/v1/streams/debug:stop")
                debug_sock.close()
            if not arming.start("video", palette=0):
                raise Failure(f"video:start failed: {arming.failures.get('video')}")

        with check(f"{scenario}: palette=0 sends no palette packets"):
            listener.expect_no_palette()

        with check(f"{scenario}: a palette change on an ordinary stream sends nothing"):
            changed = bytearray(original)
            changed[-3:] = bytes(component ^ 0x5A for component in changed[-3:])
            reply, text = uci.transact(
                bytes([TARGET_CONTROL, CTRL_CMD_SET_PALETTE_COLOR, 15]) + changed[-3:])
            if text != STATUS_OK or reply:
                raise Failure(f"SET_PALETTE_COLOR returned data {reply!r}, status {text!r}")
            listener.expect_no_palette()

        with check(f"{scenario}: an opted-in start sends the current palette at once"):
            arming.stop("video")
            requested = time.monotonic()
            if not arming.start("video", palette=1):
                raise Failure(f"video:start with palette=1 failed: {arming.failures.get('video')}")
            answered = time.monotonic()
            arrived, generation, _ = listener.wait_palette(requested, bytes(changed))
            if arrived - answered > PALETTE_PROMPT_SECONDS:
                raise Failure(f"the first palette packet came {arrived - answered:.2f} s after "
                              f"the start was answered")

        with check(f"{scenario}: the palette repeats once a second"):
            first = listener.wait_palette(arrived + 0.01, bytes(changed), timeout=2.0)
            second = listener.wait_palette(first[0] + 0.01, bytes(changed), timeout=2.0)
            interval = second[0] - first[0]
            if {first[1], second[1]} != {generation}:
                raise Failure(f"repeats carried generations {first[1]} and {second[1]}, "
                              f"expected {generation}")
            if not 0.8 <= interval <= 1.3:
                raise Failure(f"repeats came {interval:.2f} s apart")

        with check(f"{scenario}: a palette change is sent at once"):
            previous = listener.wait_palette(second[0] + 0.01, bytes(changed), timeout=2.0)
            changed[-3:] = bytes(component ^ 0xFF for component in changed[-3:])
            reply, text = uci.transact(
                bytes([TARGET_CONTROL, CTRL_CMD_SET_PALETTE_COLOR, 15]) + changed[-3:])
            done = time.monotonic()
            if text != STATUS_OK or reply:
                raise Failure(f"SET_PALETTE_COLOR returned data {reply!r}, status {text!r}")
            arrived, generation, _ = listener.wait_palette(previous[0] + 0.01, bytes(changed))
            if arrived - done > PALETTE_PROMPT_SECONDS:
                raise Failure(f"the changed palette came {arrived - done:.2f} s after the change")
            # Only a send on change can arrive before the next repeat is due.
            if done - previous[0] < 0.6 and arrived - previous[0] > 0.9:
                raise Failure(f"the changed palette came {arrived - previous[0]:.2f} s after the "
                              f"last repeat, which is when the repeat was due")

        with check(f"{scenario}: rapid changes are coalesced without stopping the video"):
            session.poke(PALETTE_BURST_GO, 0)
            session.poke(PALETTE_BURST_STATUS, 0)
            session.run_prg(assembler.assemble(PALETTE_BURST_SOURCE))
            fixture_loaded = True
            deadline = time.monotonic() + 5.0
            while session.peek(PALETTE_BURST_STATUS, repeatable=True) != PALETTE_BURST_READY:
                if time.monotonic() >= deadline:
                    raise Failure("the burst fixture did not reach its ready state")
                time.sleep(0.05)
            baseline_palette, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_PALETTE]))
            if text != STATUS_OK:
                raise Failure(f"GET_PALETTE before the burst returned {text!r}")
            _, baseline, _ = listener.wait_palette(time.monotonic(), baseline_palette)
            started = time.monotonic()
            session.poke(PALETTE_BURST_GO, 1)
            # No memory read until the burst is over: on a U64 a read of a running C64 can
            # repeat a command byte that the C64 is writing (#1256), and that change is lost.
            time.sleep(PALETTE_BURST_SECONDS)
            deadline = started + 15.0
            while True:
                result = session.readmem(PALETTE_BURST_STATUS, 3, repeatable=True)
                if result[0] == PALETTE_BURST_DONE:
                    break
                if result[0] not in (PALETTE_BURST_READY, PALETTE_BURST_RUNNING):
                    raise Failure(f"the burst fixture reported status ${result[0]:02X}")
                if time.monotonic() >= deadline:
                    raise Failure("the burst did not finish within 15 seconds")
                time.sleep(0.05)
            finished = time.monotonic()
            session.poke(PALETTE_BURST_GO, 2)
            fixture_released = True
            count = int.from_bytes(result[1:3], "little")
            final_palette, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_PALETTE]))
            if text != STATUS_OK:
                raise Failure(f"GET_PALETTE after the burst returned {text!r}")
            final = listener.wait_palette(started, final_palette)
            samples = [p for p in listener.palettes_since(started) if p[0] <= final[0]]
            video = [v for v in listener.video_since(started) if v[0] <= finished]

            delta = (final[1] - baseline) & 0xFFFF
            if count < 2 or delta != count:
                raise Failure(f"{count} changes advanced the generation by {delta}")
            if final_palette[18:21] != expected_burst_color(count - 1):
                raise Failure(f"color 6 ended as {final_palette[18:21].hex()}, "
                              f"expected {expected_burst_color(count - 1).hex()}")
            for _, sample_generation, sample_palette in samples:
                change = (sample_generation - baseline) & 0xFFFF
                if 1 <= change <= count and sample_palette[18:21] != expected_burst_color(change - 1):
                    raise Failure(f"generation {sample_generation} carried color 6 as "
                                  f"{sample_palette[18:21].hex()}, expected "
                                  f"{expected_burst_color(change - 1).hex()}")
            distinct = len({sample[1] for sample in samples})
            if distinct >= count:
                raise Failure(f"{count} changes produced {distinct} distinct palette packets; "
                              f"nothing was coalesced")
            span = samples[-1][0] - samples[0][0] if len(samples) > 1 else 0.0
            rate = (len(samples) - 1) / span if span > 0 else 0.0
            # Host scheduling can deliver two queued datagrams back to back, so
            # the sustained rate is the stable measure of the wire rate.
            if rate > 55.0:
                raise Failure(f"palette packets came at {rate:.1f} per second, expected at most 55")
            # Datagrams the host drops are the host's; the firmware's part is to
            # keep the video coming, so a stall is what fails.
            stall = max((b[0] - a[0] for a, b in itertools.pairwise(video)), default=0.0)
            if len(video) < 100 or stall > VIDEO_STALL_SECONDS:
                raise Failure(f"{len(video)} video packets during the burst, longest gap "
                              f"{stall * 1000:.0f} ms")
            lost = sum(((b[1] - a[1]) & 0xFFFF) - 1 for a, b in itertools.pairwise(video)
                       if ((b[1] - a[1]) & 0xFFFF) < 0x8000)
            detail(f"{count} changes in {finished - started:.2f} s -> {distinct} palette "
                   f"packets at {rate:.1f}/s; {len(video)} video packets, {lost} lost on "
                   f"the way here, longest gap {stall * 1000:.0f} ms")

        with check(f"{scenario}: RESET_PALETTE reaches an opted-in client at once"):
            session.reset()
            uci.release()
            fixture_loaded = False
            requested = time.monotonic()
            reply, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_RESET_PALETTE]))
            done = time.monotonic()
            if text != STATUS_OK or reply:
                raise Failure(f"RESET_PALETTE returned data {reply!r}, status {text!r}")
            default_palette, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_PALETTE]))
            if text != STATUS_OK:
                raise Failure(f"GET_PALETTE after RESET_PALETTE returned {text!r}")
            arrived, _, _ = listener.wait_palette(requested, default_palette)
            if arrived - done > PALETTE_PROMPT_SECONDS:
                raise Failure(f"the reset palette came {arrived - done:.2f} s after the reset")

        with check(f"{scenario}: a later ordinary start is not opted in"):
            arming.stop("video")
            if not arming.start("video"):
                raise Failure(f"video:start failed: {arming.failures.get('video')}")
            listener.expect_no_palette()

        with check(f"{scenario}: palette packets still arrive after "
                   f"{PALETTE_SOCKET_CYCLES} opted-in starts and stops"):
            # Each opted-in start opens the palette socket and each stop closes
            # it. lwIP has 12 UDP sockets in all, so a socket that is not given
            # back runs the pool dry well within these cycles.
            for cycle in range(1, PALETTE_SOCKET_CYCLES + 1):
                arming.stop("video")
                time.sleep(0.2)
                requested = time.monotonic()
                if not arming.start("video", palette=1):
                    raise Failure(f"cycle {cycle}: video:start with palette=1 failed: "
                                  f"{arming.failures.get('video')}")
                try:
                    listener.wait_palette(requested)
                except Failure as exc:
                    raise Failure(f"cycle {cycle}: {exc}") from exc
            arming.stop("video")

        low_group = PALETTE_LOW_MULTICAST_GROUP
        with check(f"{scenario}: a stream to {low_group}, below 232.0.0.0, is sent as multicast"):
            # #871 widened the multicast test from 232-239 to all of 224.0.0.0/4.
            # Treated as unicast, a group in 224-231 has no ARP answer.
            port = session.target.video_port
            low_sock = stream_lib.stream_socket(low_group, port)
            try:
                status, body = session.request("PUT", "/v1/streams/video:start",
                                               params={"ip": f"{low_group}:{port}"})
                if status != 200:
                    raise Failure(f"video:start to {low_group} returned HTTP {status}: "
                                  f"{body[:200]!r}")
                tuple(stream_lib.receive([low_sock], addresses, 0.1))
                arrived = sum(1 for _, _, mine in
                              stream_lib.receive([low_sock], addresses, 1.0) if mine)
                if arrived < 100:
                    raise Failure(f"{arrived} video packets reached {low_group} in 1 s")
            finally:
                session.request("PUT", "/v1/streams/video:stop")
                low_sock.close()
    finally:
        try:
            if fixture_loaded and not fixture_released:
                # The fixture waits for GO=1 and must not start pushing
                # commands into the queue the restore below uses.
                session.reset()
                uci.release()
            with check(f"{scenario}: restore the original runtime palette"):
                reply, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_SET_PALETTE]) + original)
                if text != STATUS_OK or reply:
                    raise Failure(f"restore returned data {reply!r}, status {text!r}")
                actual, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_PALETTE]))
                if text != STATUS_OK or actual != original:
                    raise Failure(f"restored palette readback was {actual!r}")
        finally:
            arming.stop_all()
            listener.stop()
            sock.close()
    return True


def prime_reply_buffer(uci: Uci) -> None:
    """Leave a non-empty string in the control target's reply buffer.

    CTRL_CMD_GET_HWINFO writes the product name there. The REU commands reuse the
    same buffer, and the handler does not write a status string of its own when the
    REU is disabled, so this is what makes the "no status written" path observable
    rather than dependent on whatever the heap happened to contain.
    """
    reply, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_GET_HWINFO, 0x00]))
    if text != STATUS_OK:
        raise Failure(f"prime reply buffer: expected status {STATUS_OK!r}, got {text!r}")
    if len(reply) < 5 or reply[4] == 0:
        raise Failure(
            f"prime reply buffer: GET_HWINFO returned {reply!r}, which leaves no text at "
            f"offset 4; the following REU checks would not be meaningful"
        )


def load_reu_command(filename_offset: int) -> bytes:
    """The LOAD_REU command as issue #740 sends it, with the name at offset 2 or 4."""
    padding = bytes(filename_offset - 2)
    return bytes([TARGET_CONTROL, CTRL_CMD_LOAD_REU]) + padding + REU_FILENAME


def run_issue_740_matrix(session: RestSession, ftp: "FtpFixture", uci: Uci) -> bool:
    """Walk the four conditions issue #740 reported, and check each one completes.

    The report lists REU enabled and disabled, image present and absent, and the
    filename at offset 2 and at offset 4. All four hung identically. Each row here
    sends the same command the report sends and requires the interface to leave
    Command Busy, return the status that row should produce, and go back to Idle on
    a single DATA_ACC, with no abort and no clear-error needed.
    """
    scenario = "issue-740-matrix"

    with check(f"{scenario}: confirm {ABSENT_IMAGE} does not exist"):
        if session.file_exists(ABSENT_IMAGE):
            raise Failure(
                f"{scenario} needs {ABSENT_IMAGE} to be absent so the load fails to open it, "
                f"but the file exists on this device. Delete it and re-run."
            )
    with check(f"{scenario}: put a {PRESENT_IMAGE_BYTES}-byte image at {PRESENT_IMAGE}"):
        ftp.upload(PRESENT_IMAGE, bytes(PRESENT_IMAGE_BYTES))
        actual = session.file_size(PRESENT_IMAGE)
        if actual != PRESENT_IMAGE_BYTES:
            raise Failure(f"{scenario}: uploaded image is {actual} bytes, expected {PRESENT_IMAGE_BYTES}")
        session.set_config(CONFIG_CATEGORY, CFG_REU_SIZE, MATRIX_REU_SIZE)
        session.set_config(CONFIG_CATEGORY, CFG_REU_OFFSET, MATRIX_REU_OFFSET)

    # (REU setting, image path, expected status, expected transferred count, text prefix)
    rows = [
        ("Enabled", ABSENT_IMAGE, STATUS_REU_CANNOT_OPEN, -1, "REU LOAD: FAILED TO OPEN "),
        ("Disabled", ABSENT_IMAGE, STATUS_REU_DISABLED, -2, None),
        ("Enabled", PRESENT_IMAGE, STATUS_OK, PRESENT_IMAGE_BYTES, "REU LOAD: LOADED "),
    ]
    for reu, image, want_status, want_count, want_prefix in rows:
        for offset in FILENAME_OFFSETS:
            label = f"REU {reu}, image {'present' if image == PRESENT_IMAGE else 'absent'}, name at offset {offset}"
            with check(f"{scenario}: {label}"):
                session.set_config(CONFIG_CATEGORY, CFG_REU_ENABLE, reu)
                session.set_config(CONFIG_CATEGORY, CFG_REU_IMAGE, image)
                command = load_reu_command(offset)
                # transact() fails with the wedge message if the interface stays in
                # Command Busy, and requires Idle after a single DATA_ACC.
                reply, text = uci.transact(command)
                if text != want_status:
                    raise Failure(f"{scenario} [{label}]: expected status {want_status!r}, got {text!r}")
                if as_int32(reply) != want_count:
                    raise Failure(
                        f"{scenario} [{label}]: expected {want_count} bytes transferred, "
                        f"got {as_int32(reply)} from {reply!r}"
                    )
                message = reply[4:].decode("latin-1")
                if want_prefix is None:
                    # The handler writes no status string when the REU is disabled.
                    if reply[4:]:
                        raise Failure(
                            f"{scenario} [{label}]: expected a 4-byte reply, got {len(reply)} bytes "
                            f"{reply!r} (stale text from the previous command)"
                        )
                else:
                    if not message.startswith(want_prefix):
                        raise Failure(f"{scenario} [{label}]: unexpected reply text {message!r}")
                    if image.upper() not in message:
                        raise Failure(
                            f"{scenario} [{label}]: reply text does not name {image.upper()!r}: {message!r}"
                        )
                    expect_uppercase(message, f"{scenario} [{label}]")
    return True


def run_save_reu_offset_past_end(session: RestSession, uci: Uci) -> bool:
    """Exercise SAVE_REU on a path that writes its own status string.

    A save with the preload offset at the end of the REU is rejected before any
    rename, delete or write happens, so this covers the same uppercase conversion
    for SAVE_REU without producing a multi-megabyte file on the device.
    """
    scenario = "save-reu-offset-past-end"
    with check(f"{scenario}: put the preload offset at the end of a 128 KB REU"):
        session.set_config(CONFIG_CATEGORY, CFG_REU_ENABLE, "Enabled")
        session.set_config(CONFIG_CATEGORY, CFG_REU_SIZE, OVERSIZE_OFFSET_SIZE)
        session.set_config(CONFIG_CATEGORY, CFG_REU_OFFSET, OVERSIZE_OFFSET)
    with check(f"{scenario}: SAVE_REU reports the offset and saves nothing"):
        reply, text = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_SAVE_REU]) + REU_FILENAME)
        if text != STATUS_REU_NOT_SAVED:
            raise Failure(f"{scenario}: expected status {STATUS_REU_NOT_SAVED!r}, got {text!r}")
        if as_int32(reply) != -3:
            raise Failure(f"{scenario}: expected -3 transferred, got {as_int32(reply)} from {reply!r}")
        message = reply[4:].decode("latin-1")
        if not message.startswith("REU SAVE: OFFSET "):
            raise Failure(f"{scenario}: unexpected reply text {message!r}")
        expect_uppercase(message, scenario)
    return True


def run_reu_disabled(session: RestSession, uci: Uci, command: int, scenario: str) -> bool:
    """Run LOAD_REU or SAVE_REU with the REU switched off.

    SAVE_REU is only exercised here and in save-reu-offset-past-end, and never
    against an REU that would really be written, because a real save renames the
    existing image and writes the full REU size to storage.
    """
    with check(f"{scenario}: disable the REU"):
        session.set_config(CONFIG_CATEGORY, CFG_REU_ENABLE, "Disabled")
    with check(f"{scenario}: leave text in the reply buffer from a previous command"):
        prime_reply_buffer(uci)
    with check(f"{scenario}: command reports the REU is disabled and replies with 4 bytes"):
        reply, text = uci.transact(bytes([TARGET_CONTROL, command]) + REU_FILENAME)
        if text != STATUS_REU_DISABLED:
            raise Failure(f"{scenario}: expected status {STATUS_REU_DISABLED!r}, got {text!r}")
        # The handler writes no status string on this path, so the reply is the
        # 4-byte transferred count and nothing else. Trailing bytes here mean the
        # previous command's text was measured as this command's reply.
        if len(reply) != 4:
            raise Failure(
                f"{scenario}: expected a 4-byte reply, got {len(reply)} bytes {reply!r} "
                f"(stale text from the previous command)"
            )
        if as_int32(reply) != -2:
            raise Failure(f"{scenario}: expected -2 transferred, got {as_int32(reply)} from {reply!r}")
    return True


def run_softiec_single_part_reply(uci: Uci) -> bool:
    """The SoftIEC target sends every reply in one part, so it must say Data Last.

    Both commands used here are read-only: LOAD_SU on a name that does not exist
    reports "file not found" and GET_FATNAME only asks what a name maps to. They
    cover the empty and the non-empty reply through the same reply buffer.
    """
    scenario = "softiec-single-part-reply"
    with check(f"{scenario}: SoftIEC target answers IDENTIFY"):
        reply, text = uci.transact(bytes([TARGET_SOFTIEC, SOFTIEC_CMD_IDENTIFY]))
        if text == SOFTIEC_NOT_LOADED:
            raise Failure("the SoftIEC drive is not enabled on this device, so this check cannot run")
        if text != STATUS_OK:
            raise Failure(f"{scenario}: expected status {STATUS_OK!r}, got {text!r}")
        if not reply.startswith(b"SOFTWARE IEC TARGET"):
            raise Failure(f"{scenario}: unexpected identification {reply!r}")
    expect(uci, f"{scenario}: LOAD_SU on a missing file completes in one part",
           bytes([TARGET_SOFTIEC, SOFTIEC_CMD_LOAD_SU]) + LOAD_SU_MISSING,
           SOFTIEC_FILE_NOT_FOUND, reply=b"")
    expect(uci, f"{scenario}: GET_FATNAME reply completes in one part",
           bytes([TARGET_SOFTIEC, SOFTIEC_CMD_GET_FATNAME, FATNAME_CHANNEL]) + FATNAME_BUFFER_STREAM,
           SOFTIEC_OK, reply=FATNAME_BUFFER_REPLY)
    expect(uci, f"{scenario}: an unimplemented SoftIEC command is reported as unknown",
           bytes([TARGET_SOFTIEC, CMD_UNIMPLEMENTED]), SOFTIEC_UNKNOWN_COMMAND, reply=b"")
    return True


def run_get_drvinfo(session: RestSession, uci: Uci) -> bool:
    """GET_DRVINFO must send every device it counts, and the same devices as /v1/drives.

    The REST drive list is the reference: it names each device the firmware has
    (drive A and B, then the IEC slaves) with its bus id and whether it is on.
    /v1/drives reports the drives' current bus id, which the command selects with
    a parameter of 0; without a parameter it reports the effective bus id, which
    differs when the device ID is overridden.
    """
    scenario = "get-drvinfo"
    status, body = session.request("GET", "/v1/drives", repeatable=True)
    if status != 200:
        raise Failure(f"{scenario}: GET /v1/drives failed with HTTP {status}: {body[:200]!r}")
    expected = []
    for entry in json.loads(body.decode("utf-8"))["drives"]:
        (name, info), = entry.items()
        expected.append((name, int(info["bus_id"]), bool(info["enabled"])))
    if not any(name in DRVINFO_SLAVE_TYPES for name, _, _ in expected):
        raise Failure(f"{scenario}: /v1/drives lists no IEC slave, so this check cannot run")
    detail(f"{scenario}: /v1/drives lists {expected}")

    default_reply = expect(uci, f"{scenario}: GET_DRVINFO completes",
                           bytes([TARGET_CONTROL, CTRL_CMD_GET_DRVINFO]), STATUS_OK)
    reply = expect(uci, f"{scenario}: GET_DRVINFO with the current bus ids completes",
                   bytes([TARGET_CONTROL, CTRL_CMD_GET_DRVINFO, DRVINFO_CURRENT_BUS_ID]), STATUS_OK)
    with check(f"{scenario}: both forms send the same number of bytes"):
        if len(default_reply) != len(reply):
            raise Failure(f"{scenario}: {len(default_reply)} bytes by default, "
                          f"{len(reply)} with the current bus ids")
    with check(f"{scenario}: the device count matches the bytes sent"):
        if not reply:
            raise Failure(f"{scenario}: empty reply")
        sent = (len(reply) - 1) // DRVINFO_ENTRY_BYTES
        if reply[0] != sent or len(reply) != 1 + DRVINFO_ENTRY_BYTES * sent:
            raise Failure(f"{scenario}: the reply counts {reply[0]} devices but holds "
                          f"{len(reply) - 1} bytes after the count: {reply.hex(' ')}")
    with check(f"{scenario}: every device in /v1/drives has an entry"):
        entries = [(reply[1 + i * 3], reply[2 + i * 3], bool(reply[3 + i * 3]))
                   for i in range(len(reply) // DRVINFO_ENTRY_BYTES)]
        if len(entries) != len(expected):
            raise Failure(f"{scenario}: /v1/drives lists {len(expected)} devices, "
                          f"the reply has {len(entries)}: {reply.hex(' ')}")
        for (name, bus_id, enabled), (kind, address, powered) in zip(expected, entries):
            if (address, powered) != (bus_id, enabled):
                raise Failure(f"{scenario}: {name} is bus id {bus_id}, enabled {enabled}, "
                              f"the entry says {address}, {powered}")
            if name in DRVINFO_SLAVE_TYPES and kind != DRVINFO_SLAVE_TYPES[name]:
                raise Failure(f"{scenario}: {name} has type ${kind:02X}, "
                              f"expected ${DRVINFO_SLAVE_TYPES[name]:02X}")
    return True


def run_softiec_x00_name(ftp: "FtpFixture", uci: Uci) -> bool:
    """GET_IECNAME names an x00 file by the CBM name in its header (SI-144).

    Given a full path, the target reads the header of a file whose extension is P, S, U
    or R and two digits, so a program that lists a directory through the target sees
    the names the drive lists on the bus. Given a name without a directory there is no
    file to read, and the answer comes from the host name. A file that has such an
    extension but no signature is an ordinary file.
    """
    scenario = "softiec-x00-name"
    with check(f"{scenario}: put a P00 file, and a file named like one, on the RAM disk"):
        ftp.upload(X00_WRAPPED, X00_HEADER + b"PAYLOAD")
        ftp.upload(X00_PLAIN, b"not wrapped")
    expect(uci, f"{scenario}: a full path to a P00 file answers the name in its header and PRG",
           bytes([TARGET_SOFTIEC, SOFTIEC_CMD_GET_IECNAME]) + X00_WRAPPED.encode("ascii"),
           SOFTIEC_OK, reply=bytes([IEC_TYPE_PRG]) + X00_CBM_NAME)
    expect(uci, f"{scenario}: the same file without its directory answers the host name",
           bytes([TARGET_SOFTIEC, SOFTIEC_CMD_GET_IECNAME]) + b"UCIGAME.P00",
           SOFTIEC_OK, reply=bytes([IEC_TYPE_ANY]) + b"UCIGAME.P00")
    expect(uci, f"{scenario}: a file without the signature answers its host name",
           bytes([TARGET_SOFTIEC, SOFTIEC_CMD_GET_IECNAME]) + X00_PLAIN.encode("ascii"),
           SOFTIEC_OK, reply=bytes([IEC_TYPE_ANY]) + b"UCIPLAIN.P00")
    return True


def run_load_config_name(session: RestSession, ftp: "FtpFixture", uci: Uci) -> bool:
    """LOAD_CONFIG opens the file the command names, whatever a longer command left (#1155)."""
    scenario = "load-config-name"
    with check(f"{scenario}: put a config file that changes nothing on the RAM disk"):
        if session.file_exists(CONFIG_FILE):
            raise Failure(f"{scenario}: {CONFIG_FILE} is already there and is not this run's to replace")
        ftp.upload(CONFIG_FILE, b"# uci_targets_test\n")
        if not session.file_exists(CONFIG_FILE):
            raise Failure(f"{scenario}: {CONFIG_FILE} is not on the device after the upload")
    expect(uci, f"{scenario}: a longer name that does not exist cannot be opened",
           bytes([TARGET_CONTROL, CTRL_CMD_LOAD_CONFIG]) + CONFIG_LONGER_ABSENT.encode("ascii"),
           STATUS_CANNOT_OPEN_CONFIG)
    expect(uci, f"{scenario}: the shorter name sent next loads its own file",
           bytes([TARGET_CONTROL, CTRL_CMD_LOAD_CONFIG]) + CONFIG_FILE.encode("ascii"),
           STATUS_OK)
    return True


def run_savemem_name(session: RestSession, ftp: "FtpFixture", uci: Uci) -> bool:
    """SAVEMEM writes the file the command names, whatever a longer command left (#1155)."""
    scenario = "savemem-name"
    # Without the terminator even the longer name runs into whatever came before it, so the
    # names written cannot be predicted. Both names start with this run's token, so every file
    # with that prefix is one this run wrote, and only those are cleaned up.
    directory = SAVEMEM_FILE.rsplit("/", 1)[0]
    try:
        with check(f"{scenario}: SAVEMEM with a longer name"):
            _, status = uci.transact(bytes([TARGET_CONTROL, CTRL_CMD_U64_SAVEMEM]) + SAVEMEM_LONGER.encode("ascii"))
            if status == STATUS_UNKNOWN_COMMAND:
                detail(f"{scenario}: SAVEMEM is a U64 command and this machine does not serve it; skipped")
                return True
            if status != STATUS_OK:
                raise Failure(f"{scenario}: expected status {STATUS_OK!r}, got {status!r}")
        expect(uci, f"{scenario}: SAVEMEM with the shorter name sent next",
               bytes([TARGET_CONTROL, CTRL_CMD_U64_SAVEMEM]) + SAVEMEM_FILE.encode("ascii"), STATUS_OK)
        with check(f"{scenario}: the shorter name is the file that was written"):
            if not session.file_exists(SAVEMEM_FILE):
                written = ftp.track(directory, SAVEMEM_PREFIX)
                raise Failure(f"{scenario}: {SAVEMEM_FILE} is missing, written: {', '.join(written) or 'nothing'}")
    finally:
        ftp.track(directory, SAVEMEM_PREFIX)
    return True


SOFTIEC_CATEGORY = "SoftIEC Drive Settings"
SOFTIEC_ENABLE = "IEC Drive"
SOFTIEC_BUS_ID = "Soft Drive Bus ID"
# The number $DF1B holds while the drive is off altogether, which no program opens.
KERNAL_DEVICE_NONE = 31


def softiec_on_bus(session: RestSession) -> bool:
    status, body = session.request("GET", "/v1/drives", repeatable=True)
    if status != 200:
        raise Failure(f"GET /v1/drives failed with HTTP {status}: {body[:200]!r}")
    for entry in json.loads(body.decode("utf-8"))["drives"]:
        if "IEC Drive" in entry:
            return bool(entry["IEC Drive"]["enabled"])
    raise Failure("/v1/drives lists no IEC Drive")


def run_softiec_setting_modes(session: RestSession, uci: Uci) -> bool:
    """"IEC Drive" decides the bus and the UCI side of the drive separately (SI-107, #918).

    Enabled puts the drive on the bus and gives a UCI KERNAL its number at $DF1B. UCI Only
    takes it off the bus and keeps the UCI target answering, which is how a program is shown
    to use UCI and not the bus. Disabled turns off both: the target answers "not loaded" and
    $DF1B holds 31, so the KERNAL sends everything to the bus, where the drive is not.
    """
    scenario = "softiec-setting-modes"
    settings = session.get_config(SOFTIEC_CATEGORY)
    original = str(settings[SOFTIEC_ENABLE])
    device = int(settings[SOFTIEC_BUS_ID])
    modes = (
        ("Enabled", True, True, device),
        ("Disabled", False, False, KERNAL_DEVICE_NONE),
        ("UCI Only", False, True, device),
    )
    try:
        for value, on_bus, serves_uci, kernal_device in modes:
            with check(f"{scenario}: {SOFTIEC_ENABLE} {value}: on the bus {on_bus}, "
                       f"UCI {serves_uci}, $DF1B {kernal_device}"):
                session.set_config(SOFTIEC_CATEGORY, SOFTIEC_ENABLE, value)
                seen_bus = softiec_on_bus(session)
                seen_device = session.peek(REG_KERNAL_DEVICE, repeatable=True) & 0x1F
                _reply, text = uci.transact(bytes([TARGET_SOFTIEC, SOFTIEC_CMD_IDENTIFY]))
                detail(f"on the bus {seen_bus}, $DF1B {seen_device}, IDENTIFY status {text!r}")
                if seen_bus != on_bus:
                    raise Failure(f"the drive list says on the bus {seen_bus}, expected {on_bus}")
                if seen_device != kernal_device:
                    raise Failure(f"$DF1B holds {seen_device}, expected {kernal_device}")
                wanted = STATUS_OK if serves_uci else SOFTIEC_NOT_LOADED
                if text != wanted:
                    raise Failure(f"IDENTIFY answered status {text!r}, expected {wanted!r}")
    finally:
        session.set_config(SOFTIEC_CATEGORY, SOFTIEC_ENABLE, original)
    return True


def run_interface_usable_after(uci: Uci) -> bool:
    expect(uci, "interface-usable-after: the control target still answers IDENTIFY",
           bytes([TARGET_CONTROL, CTRL_CMD_IDENTIFY]), STATUS_OK, reply_prefix=b"CONTROL TARGET")
    return True


def release_interface(uci: Uci) -> bool:
    """Leave the command interface idle and error-free, whatever the scenarios did.

    Accepting the data is tried first because it is the ordinary way to finish an
    exchange; an abort is the documented fallback that forces the state machine back
    to Idle when a reply cannot be drained.
    """
    try:
        if not uci.release():
            uci.abort_to_idle()
        status = uci.status()
        if (status & ST_STATE_MASK) != ST_STATE_IDLE or (status & ST_ERROR):
            warn(f"command interface left in {describe_status(status)}, "
                 f"wanted Idle with no error")
            return False
        return True
    except Exception as exc:
        warn(f"could not release the command interface: {exc}")
        return False


def restore_settings(session: RestSession, original: dict[str, str], keep_config: bool) -> bool:
    """Put every setting the suite wrote back, and prove it took effect."""
    if not original or keep_config:
        return True
    try:
        for item, value in original.items():
            session.set_config(CONFIG_CATEGORY, item, value)
        current = session.get_config(CONFIG_CATEGORY)
        wrong = {k: str(current.get(k)) for k, v in original.items() if str(current.get(k)) != v}
        if wrong:
            warn(f"settings not restored, still {wrong}, wanted {original}")
            return False
        detail(f"restored {CONFIG_CATEGORY}: {original}")
        return True
    except Exception as exc:
        warn(f"cleanup failed: {exc}")
        return False


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Verify the UCI transport state machine, that CTRL_CMD_LOAD_REU / "
                    "CTRL_CMD_SAVE_REU complete and leave the interface usable (issue #740), "
                    "and that SoftIEC replies are framed as single-part."
    )
    cli.add_device_arguments(parser, password=None, timeout=30.0, colour=False)
    parser.add_argument("-b", "--busy-timeout", type=float, default=BUSY_TIMEOUT_SECONDS,
                        help="How long a single command may stay in Command Busy before it counts as wedged.")
    parser.add_argument("--test", action="append", choices=["all", *TESTS])
    parser.add_argument("--no-reset", action="store_true",
                        help="Skip resetting the C64 before the test (use an already-stable machine).")
    parser.add_argument("--keep-config", action="store_true",
                        help="Don't restore the original Command Interface and REU settings on exit.")
    args = parser.parse_args()

    if not args.test:
        selected = tests_for_profile()
        if len(selected) < len(TESTS):
            print(f"the {profiles.current()} profile runs {', '.join(selected)}; "
                  f"--profile {profiles.STANDARD} runs all {len(TESTS)} scenarios")
    else:
        selected = TESTS if "all" in args.test else [t for t in TESTS if t in args.test]
    session = RestSession(args.host, args.password, args.timeout)
    ftp = FtpFixture(args.host, args.password, args.timeout)
    uci = Uci(session, args.busy_timeout)

    original: dict[str, str] = {}
    results: dict[str, bool] = {}
    cleanup_ok = True
    # $DF1C only belongs to the command interface once the setting is on; before
    # that the address is the REU's, so the suite must not write to it.
    interface_enabled = False
    # The SoftIEC drive as the device had it, when this suite switched it on.
    softiec_original: str | None = None

    def run(name: str, fn, *fn_args) -> None:
        if name not in selected:
            return
        results[name] = False  # so an aborted scenario reports FAIL, not "not reached"
        results[name] = fn(*fn_args)

    try:
        if not args.no_reset:
            with check("reset the C64 so the command interface starts idle"):
                session.reset()
                time.sleep(RESET_SETTLE_SECONDS)

        with check(f"read {CONFIG_CATEGORY!r}"):
            config = session.get_config(CONFIG_CATEGORY)
            missing = [k for k in OWNED_SETTINGS if k not in config]
            if missing:
                raise Failure(f"this device has no {', '.join(missing)} setting; it cannot run this suite")
            original = {k: str(config[k]) for k in OWNED_SETTINGS}
            detail(f"current: {original}")

        with check("enable the Command Interface registers at $DF1B-$DF1F"):
            session.set_config(CONFIG_CATEGORY, CFG_CMD_IF, "Enabled")
            interface_enabled = True
            uci.release()

        # Asked of the machine rather than assumed from the setting: measured
        # on a C64 Ultimate 1.2.0, the setting reads "Enabled" while the whole
        # register window reads $FF, which is the bus floating because nothing
        # answers there. An Ultimate 64 answers $02 $FF $02 $02 $02 at the
        # same five addresses even with the setting off. Every check below
        # drives those registers, so there is nothing to test where they are
        # not present.
        if all(session.peek(0xDF1B + offset) == 0xFF for offset in range(5)):
            check_start("this machine answers at the Command Interface registers")
            if session.machine().kind != machine_lib.C64U:
                raise Failure(f"$DF1B-$DF1F all read $FF; on {session.machine().described} "
                              f"the command interface has to answer there")
            check_skip("$DF1B-$DF1F all read $FF, so no command interface is "
                       "present at those addresses on this machine")
            suite_ok("uci_targets_test")
            return 0

        with check("the command interface is idle once enabled"):
            uci.require_idle("after enabling the command interface")
            identification = session.peek(REG_COMMAND)
            if identification not in (0xC9, 0x49):
                raise Failure(
                    f"$DF1D read back ${identification:02X}, expected the command interface "
                    f"identification $C9 (or $49 while an interrupt is pending)"
                )

        # The SoftIEC scenarios need the drive loaded. A machine that ships with
        # it off (an Ultimate II+L does) would otherwise fail them for a setting
        # this suite never looked at.
        with check("the SoftIEC drive is switched on for the SoftIEC scenarios"):
            current = str(session.get_config(SOFTIEC_CATEGORY)[SOFTIEC_ENABLE])
            if current != "Enabled":
                session.set_config(SOFTIEC_CATEGORY, SOFTIEC_ENABLE, "Enabled")
                softiec_original = current
            detail(f"{SOFTIEC_ENABLE}: {current}")

        run("transport", run_transport, uci)
        run("control-target", run_control_target, uci)
        run("palette", run_palette, uci)
        run("issue-740-matrix", run_issue_740_matrix, session, ftp, uci)
        run("save-reu-offset-past-end", run_save_reu_offset_past_end, session, uci)
        run("load-reu-disabled", run_reu_disabled, session, uci, CTRL_CMD_LOAD_REU, "load-reu-disabled")
        run("save-reu-disabled", run_reu_disabled, session, uci, CTRL_CMD_SAVE_REU, "save-reu-disabled")
        run("softiec-single-part-reply", run_softiec_single_part_reply, uci)
        run("get-drvinfo", run_get_drvinfo, session, uci)
        run("softiec-x00-name", run_softiec_x00_name, ftp, uci)
        run("softiec-setting-modes", run_softiec_setting_modes, session, uci)
        run("load-config-name", run_load_config_name, session, ftp, uci)
        run("savemem-name", run_savemem_name, session, ftp, uci)
        run("palette-stream", run_palette_stream, session, uci)
        run("interface-usable-after", run_interface_usable_after, uci)

    except Failure as exc:
        suite_fail("uci_targets_test", format_exception(exc))
    finally:
        # A failed scenario can leave the interface holding a reply, so hand the
        # data back before the settings go home. Both steps have to succeed, and
        # both run even if the first one fails.
        released = release_interface(uci) if interface_enabled else True
        restored = restore_settings(session, original, args.keep_config)
        if softiec_original is not None and not args.keep_config:
            try:
                session.set_config(SOFTIEC_CATEGORY, SOFTIEC_ENABLE, softiec_original)
            except Failure as exc:
                detail(f"could not put {SOFTIEC_ENABLE} back to {softiec_original}: {exc}")
                restored = False
        removed = ftp.cleanup()
        cleanup_ok = released and restored and removed

    section("summary")
    all_ok = cleanup_ok
    for name in selected:
        outcome = results.get(name)
        state = OK if outcome else (FAIL if outcome is False else SKIP)
        if outcome is not True:
            all_ok = False
        detail(f"{name}: {state}")
    detail(f"cleanup: {OK if cleanup_ok else FAIL}")

    if all_ok:
        suite_ok("uci_targets_test")
        return 0
    suite_fail("uci_targets_test", "see the summary above")
    return 1


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Failure as exc:
        suite_fail("uci_targets_test", format_exception(exc))
        raise SystemExit(1)
