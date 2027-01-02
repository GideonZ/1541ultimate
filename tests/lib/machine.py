"""Which machine a target is, asked of the device rather than configured.

Three machines serve the same REST API and the same menu, and they differ in
ways a suite has to know about:

    Ultimate 64      its own computer, its own keyboard, Assembly 64
    Ultimate II+     a cartridge: no keyboard of its own (see targets.py)
    C64 Ultimate     its own computer, CommoServe, and a launcher menu in
                     front of the file browser

Nothing here is configured or passed on a command line. `GET /v1/info` names
the product, so a run aimed at a host discovers what that host is, and a suite
asks for the property it needs rather than for the model name. That keeps the
model checks out of the suites: a suite that wants to know where the file
browser is asks `menu_opens_on_launcher`, not `is_c64u`.

The answer is a property of the machine and cannot change during a run, so it
is fetched once per host and kept.

Two axes, and they answer different questions
---------------------------------------------

*Capability* is what a machine has. An Ultimate II+ is a cartridge with no
keyboard of its own and no Interface Type to choose. A C64 Ultimate keeps its
file browser inside a launcher, searches CommoServe rather than Assembly 64,
draws rounded window corners and maps the function keys differently. None of
that moves when firmware moves: it is what the product is. Capability is
answered by a property on `Machine`, and by a probe wherever a cheap and
reliable probe exists, which is the rule `api.find_padded_enum` already
follows: it asks the device which of its stores holds a padded enum rather
than assuming a name.

*Firmware vintage* is what a release does. A machine can run a release line
that lags this branch, and a gap like that closes when the fix is backported,
so it describes a release rather than a product.

One question decides which axis a difference belongs to: would flashing this
branch's firmware on the machine give it the behaviour? Yes makes it vintage,
no makes it a capability. A cartridge will never grow a keyboard, so that is a
capability; a lagging release lists long FTP names as soon as it takes the
commit, so that is vintage.

Tagging a check with the fix it needs
-------------------------------------

Vintage is declared rather than probed, and deliberately so: a probe for "does
readmem refuse length=0" is the assertion the check makes, so a check that
probed first would skip in exactly the cases where it would otherwise fail and
prove nothing at all. Capability keeps the probe; vintage gets the table.

FIXES below is that table. Each entry is one outstanding gap: a fix named
after the behaviour a machine gains from it rather than after a date, and the
machine kinds that do not have it yet. A fix every machine has is not in the
table at all. A check declares what it depends on in one line:

    LABEL = "every character of a typed argument reaches the monitor"
    if device.machine.skip_without_fix(
            machine.KEY_INJECTION_LOSES_NO_CHARACTER, LABEL):
        return
    with check(LABEL):
        ...

Where the machine lacks the fix, that line reports the check as SKIP with the
fix name and the machine in the reason, so it stands out in the log and never
reads as a pass. Everywhere else it runs as usual. The same line in front of a
scenario skips the group with one reason, for a scenario whose checks all need
the same fix.

To find out whether a backport has arrived, run with the fix assumed present:

    E2E_ASSUME_FIX=key-injection-loses-no-character  one fix, or a list of them
    E2E_ASSUME_FIX=all                              every fix in the table

`run-tests --assume-fix NAME` sets that variable for the suites it starts. The
tagged checks then run on the machine that was skipping them and either pass,
which says the fix has landed and the entry can be amended, or fail, which
says it has not. `skip_without_fix` tags the check it lets through with the
entry and the machine (`report.note_assumed_fix`), so `tools/stale_gates.py`
can read a run's JSONL afterwards and say which entries a landed backport
made stale without anyone having to comb the log for them.
"""

from __future__ import annotations

import os
import re
from dataclasses import dataclass
from collections.abc import Callable

from report import check_skip, check_start, note_assumed_fix

# The three machines, by the name used in messages and in this module's API.
U64 = "Ultimate 64"
U2 = "Ultimate II+"
C64U = "C64 Ultimate"

# Matched against the `product` field of /v1/info, most specific first: an
# Ultimate 64 reports "Ultimate 64" or "Ultimate 64 Elite", an Ultimate II+
# reports "Ultimate II+" or "Ultimate II+L", and a C64 Ultimate reports
# "C64 Ultimate". "Ultimate 64" is tested after "C64 Ultimate" only for
# clarity; the strings do not overlap.
_PRODUCTS = (
    ("C64 Ultimate", C64U),
    ("Ultimate II", U2),
    ("Ultimate 64", U64),
)


class UnknownMachine(ValueError):
    """A product string this module has no rules for. The message is shown."""


class UnknownFix(ValueError):
    """A fix name the table does not define. The message lists the real ones."""


@dataclass(frozen=True)
class Fix:
    """One firmware fix and the machines that do not have it yet."""

    name: str
    behaviour: str
    lacking: tuple[str, ...]


# The one table. Every entry is an outstanding gap, so an unlisted fix is one
# every machine has and its checks run everywhere.
#
# Amending it when a backport lands: confirm first with
# `run-tests --assume-fix <name>`, which runs the tagged checks on the machine
# that was skipping them, then delete that kind from `lacking`. Delete the
# whole entry once `lacking` would be empty; the checks tagged with it then
# run everywhere again and no suite needs editing.
FIXES: dict[str, Fix] = {}


def _fix(name: str, behaviour: str, lacking: tuple[str, ...]) -> str:
    """Add one entry to the table and hand back its tag, for a named constant."""
    FIXES[name] = Fix(name=name, behaviour=behaviour, lacking=lacking)
    return name

# What tests/e2e/network/ident_service_switch_test.py asserts: turning the
# ident service on makes it answer within a few seconds, live, without a
# restart. Measured on the bench u2 running 3.15: the switch is accepted and
# ident never answers, so the suite fails on its first check.
IDENT_SWITCHES_LIVE = _fix(
    "ident-switches-live",
    "the ident service starts answering when it is switched on, without a "
    "firmware restart",
    (U2,))

# What tests/e2e/network/tcp_port_reuse_test.py asserts. Not measured on a C64
# Ultimate: listed because its releases predate the fix. Delete once it has it.
TCP_PORT_REUSE = _fix(
    "tcp-port-reuse",
    "a new connection from a client port that was used a moment ago comes up at once",
    (C64U,))

# Measured with the argument sweep of tests/e2e/monitor/monitor_test.py, which
# types a command argument character by character and reads the field back
# with nothing re-sent, and an outstanding defect rather than a lagging
# release. On u2@c64u a character goes missing a few times in a thousand: 2
# losses in 89 arguments, about 445 keys, driving the monitor's Jump prompt
# through the ordinary send path, one in 'ABCD' and one in '1010'. Neither is
# a repeated key, so RestBackend._runs_without_a_repeat does not cover it, and
# tests/lib/pacing.py records a sweep from 30ms to 100ms a key that does not
# move the rate, so it is not the harness paying too little for a key either.
# The sweep types 39 arguments a run, so at that rate it fails there more
# often than it passes, and it is the one check in the suite that re-sends
# nothing by design. Every other check reaches its arguments through
# type_into_prompt's retype, which absorbs the same loss.
#
# Listed against the Ultimate II+ because the keys of a cartridge target
# cross the computer's keyboard matrix; a machine that serves machine:input
# itself has no matrix in the path and loses nothing.
KEY_INJECTION_LOSES_NO_CHARACTER = _fix(
    "key-injection-loses-no-character",
    "every character of an injected command argument reaches the monitor, so "
    "a sweep that re-sends nothing can measure the input path",
    (U2,))

# What the #879 regression block of tests/e2e/api/input_test.py asserts, and
# a lagging release rather than an open defect: c72a9cd2 "Stop REST fire2/fire3
# leaking onto the other joystick port (#880)" is in master and the u64 passes
# the block, while the C64 Ultimate lineage has not taken it. The joystick lines
# belong to whichever machine serves the input route, so a cartridge target
# reports the host's gap; tag the block with the input machine, not the device
# under test. Delete this entry once the C64 Ultimate carries the commit.
JOYSTICK_EXTRA_BUTTONS_STAY_ON_THEIR_PORT = _fix(
    "joystick-extra-buttons-stay-on-their-port",
    "a REST fire2 or fire3 press reaches only the POT lines of the port it names, leaving the other port's buttons released",
    (C64U,))

# The same commit, c72a9cd2 (#880), also made a tap and a release of one input
# in a single machine:input batch end released, which is the order the batch
# gives them. Like the entry above it is served by the input machine, and the
# C64 Ultimate lineage leaves the input held. Delete with the entry above.
JOYSTICK_RELEASE_AFTER_TAP_IN_ONE_BATCH_WINS = _fix(
    "joystick-release-after-tap-in-one-batch-wins",
    "a tap followed by a release of the same joystick input in one batch leaves that input released",
    (C64U,))

# The REST mouse events of faff2fa5, which arrived with #914, and which the
# mouse scenario of tests/e2e/api/input_test.py asserts. The machine:input route
# of the C64 Ultimate lineage answers with no mouse state at all, so the first
# check of the scenario fails and every later one would too. Served by the input
# machine, like the two entries above. Delete once the C64 Ultimate carries it.
REST_MOUSE_INPUT = _fix(
    "rest-mouse-input",
    "machine:input accepts mouse events and reports the mouse's state",
    (C64U,))

# What the Paddle Override check of tests/e2e/api/input_test.py asserts (#1215).
# Before the fix the setting was read from a store that does not hold it, and
# the override was always on. Not measured on a C64 Ultimate: listed because its
# releases predate the fix. Served by the input machine. Delete once the C64
# Ultimate carries it.
PADDLE_OVERRIDE_SWITCHES = _fix(
    "paddle-override-switches",
    "with Paddle Override disabled, the POT registers of a SID in a socket are "
    "read from that chip rather than from the machine's own paddle values",
    (C64U,))

# The strict JSON reading of GideonZ/1541ultimate#1193, which the "almost
# valid" and "1.0 or 1e0" checks of tests/e2e/api/input_test.py and the
# malformed-body case of tests/e2e/api/rest_api_coverage_test.py assert. The
# C64 Ultimate lineage still reads a request with the lenient parser and
# accepts `1abc` as 1. machine:input is served by the input machine, so a
# cartridge target reports its computer's gap; /v1/configs is served by the
# device under test. Delete once the C64 Ultimate carries it.
STRICT_REST_JSON = _fix(
    "strict-rest-json",
    "a REST request body that is not exactly valid JSON, or holds a value of "
    "the wrong type, is refused with HTTP 400",
    (C64U,))

# UCI_COMPLETES_AN_REU_COMMAND (issue #740) is closed: measured on an
# Ultimate II+L on c8b7551a, uci_targets_test passes all 37 checks ungated.

# What the "confirming ... preserves its value and all other fields" checks in
# tests/e2e/io/c64/assembly64_test.py assert, and the behaviour
# GideonZ/1541ultimate#865 gave the Assembly 64 query form. The C64 Ultimate
# searches CommoServe, whose form is drawn by a different class in that
# release line and still clears itself.
#
# Measured on a C64 Ultimate 1.2RC, overlay mode, 2026-09-07. With all nine
# fields of the CommoServe File Search form holding values, opening the
# "Category:" dropdown and confirming any item empties every field on the
# form, free-text and preset alike:
#
#   before {'Name:': 'name0', 'Group:': 'group1', 'Handle:': 'handle2',
#           'Event:': 'event3', 'Category:': 'Apps', 'Date:': '1980',
#           'Type:': 'crt', 'Sort:': 'Name', 'Order:': 'Ascending'}
#   after  every one of those nine ''
#
# Three key paths do it: RETURN on the item the menu opens on, DOWN then UP
# then RETURN, and DOWN then RETURN. Leaving the menu with RUN/STOP keeps the
# fields, and so does cycling the same field with "+" and "-", so only the
# context-menu action is affected. An Ultimate 64 Elite on 3.15 keeps every
# field on all three paths.
QUERY_FORM_SURVIVES_DROPDOWN_CONFIRM = _fix(
    "query-form-survives-dropdown-confirm",
    "confirming a preset from the query form's dropdown keeps the values in "
    "the other fields, rather than emptying the whole form",
    (C64U,))

# What the "opens the menu" check in tests/e2e/api/input_test.py asserts, on
# the one machine tests/e2e/lib/menu.py gives a keyboard route into the menu.
# A C64 Ultimate's core reads the keyboard matrix at a RESTORE NMI edge and
# treats CBM held down plus that edge the way it treats the menu button, so
# the combination has to open the menu.
#
# Measured on a C64 Ultimate, 2026-09-07: an injected C= plus RESTORE did not
# open the menu on any of 6 attempts, while machine:menu_button opened it every
# time. The firmware that lacks this fix does not resync the button edge
# detector after the menu closes, so the edge the combination raises is not
# read as a fresh press. tests/e2e/io/c64/deferred_actions_test.py records the
# same limitation for its own menu-reopening checks.
KEYBOARD_COMBINATION_OPENS_MENU = _fix(
    "keyboard-combination-opens-menu",
    "an injected C= plus RESTORE opens the menu, the same way the menu button "
    "does, rather than being ignored",
    (C64U,))

DEBUGREG_REJECTS_INVALID_VALUE = _fix(
    "debugreg-rejects-invalid-value",
    "machine:debugreg answers HTTP 400 to a value that is not two hexadecimal "
    "digits, rather than writing a truncated or zero byte to the register",
    (C64U,))

MEMORY_API_REJECTS_INVALID_ADDRESS = _fix(
    "memory-api-rejects-invalid-address",
    "readmem and writemem answer HTTP 400 to an address that is not valid "
    "hexadecimal, rather than parsing it as $0000 and acting there",
    (C64U, U2))

# GideonZ/1541ultimate#978, in the C64::dma_transfer_frozen every target shares.
FROZEN_SCREEN_DMA = _fix(
    "frozen-screen-dma",
    "REST readmem and writemem of $0400-$07FF reach the C64's own screen while "
    "the menu has the machine frozen, not the screen the menu draws",
    (C64U,))

# Also #978: machine:pause and machine:resume leave a machine the menu holds
# stopped, in the C64_Subsys every target shares.
FROZEN_PAUSE_RESUME = _fix(
    "frozen-pause-resume",
    "machine:pause and machine:resume do nothing while the on-device menu holds "
    "the machine, rather than running the 6510 under the menu",
    (C64U,))

# The rest of #978: Save C64 Memory saves what each machine can reach (RAM on
# an Ultimate 64, the CPU view on a cartridge), and it, REST readmem and the
# monitor agree while frozen. The cartridge half is in shared c64.cc.
MEMORY_VIEWS_AGREE = _fix(
    "memory-views-agree",
    "Save C64 Memory is offered, and it, REST readmem and the machine code "
    "monitor show the same bytes with the menu open or closed",
    (C64U,))

# What the palette-stream scenario in tests/e2e/io/command_interface/uci_targets_test.py
# asserts (#850, #871). The C64 Ultimate's release firmware predates it. A
# machine missing from `lacking` that refuses `palette` on video:start fails
# the scenario rather than skipping it, so a regression cannot pass as "not
# offered here".
VIC_PALETTE_STREAM = _fix(
    "vic-palette-stream",
    "video:start takes palette=0 or 1, and a stream started with palette=1 "
    "carries the runtime palette as packets beside the video",
    (C64U,))

# What tests/e2e/io/c64/magicdesk_plus_cartridge_test.py asserts. Magic Desk
# Plus is new cartridge logic in the FPGA image rather than a fix in the
# application, so no shipped image has it: the Ultimate 64 and C64 Ultimate
# images are prebuilt in external/ and come from another tree, and an Ultimate
# II+ has it only once fpga/ is rebuilt from this branch. All three kinds are
# listed so the suite cannot fail a routine run on a machine that cannot have
# the mapper. Delete a kind once `--assume-fix` passes on it.
MAGIC_DESK_PLUS_MAPPER = _fix(
    "magic-desk-plus-mapper",
    "a Magic Desk Plus cartridge banks with seven bits at $DE00 and serves its "
    "store through the $DF00 window, rather than behaving as a plain Magic Desk",
    (U64, U2, C64U))

# What tests/e2e/io/c64/reu_transfer_test.py asserts of the cycles. It is in the
# REU of the FPGA image, so no shipped image has it. The U64 kinds stay listed:
# there the REU drives the DMA line itself and the change does not apply.
REU_LAST_READ_CYCLE = _fix(
    "reu-last-read-cycle",
    "a REU transfer that ends on a read from the C64 takes one cycle for each "
    "byte and none more",
    (U64, U2, C64U))

# What tests/e2e/io/c64/reu_transfer_test.py asserts of the registers. In the
# REU of the FPGA image as well. Delete a kind once `--assume-fix` passes on it.
REU_VERIFY_ERROR_REGISTERS = _fix(
    "reu-verify-error-registers",
    "after a verify that found a difference the REU has stepped past the byte "
    "and reports the end of the block as a 17xx does",
    (U64, U2, C64U))

# What tests/e2e/io/c64/reu_transfer_test.py asserts of the start. In the REU of
# the FPGA image as well. The U64 kinds stay listed: their REU has a delay that
# can be programmed, and the change leaves it as it is.
REU_START_CYCLE = _fix(
    "reu-start-cycle",
    "a REU transfer moves its first byte in the cycle after the write of the "
    "command",
    (U64, U2, C64U))

# What tests/e2e/io/c64/cpu_port_ram_write_test.py asserts (#1168). It is in the
# FPGA core rather than in the firmware. Measured by the reporter on a C64
# Ultimate 1.2.1, core 1.50: the two RAM cells keep their content. A cartridge
# target reports its computer's gap. Delete once the C64 Ultimate carries it.
CPU_PORT_WRITE_REACHES_RAM = _fix(
    "cpu-port-write-reaches-ram",
    "a CPU write to $00 or $01 stores the byte the VIC-II fetched in that "
    "cycle in the RAM underneath",
    (C64U,))

# Every fix at once, for a sweep that asks whether the lagging line has caught
# up rather than about one behaviour.
ASSUME_ALL = "all"
# Read at import, because run-tests starts each suite as its own process and a
# flag it parsed cannot reach them any other way. Same convention as
# report.py's E2E_SUITE and E2E_JSONL.
ASSUME_ENV = "E2E_ASSUME_FIX"


def parse_assumptions(text: str) -> frozenset[str]:
    """The fix names in a comma or space separated list, checked against the table.

    A typo has to be refused rather than ignored. An assumption naming nothing
    leaves the check skipped, which is the answer the caller was trying to get
    past, and a run that silently did nothing is the hardest kind to notice.
    """
    names = {part for part in re.split(r"[,\s]+", text or "") if part}
    unknown = sorted(name for name in names
                     if name != ASSUME_ALL and name not in FIXES)
    if unknown:
        raise UnknownFix(
            f"no such fix: {', '.join(repr(name) for name in unknown)}; "
            f"tests/lib/machine.py lists {', '.join(sorted(FIXES))} "
            f"and {ASSUME_ALL!r}. A name that has gone from the table is a fix "
            f"every machine has, so its checks already run everywhere")
    return frozenset(names)


_assumed: frozenset[str] = parse_assumptions(os.environ.get(ASSUME_ENV, ""))


def assume(*names: str) -> None:
    """Treat these fixes as present wherever a check asks for one.

    For a harness taking the flag in its own process. The suites it starts as
    child processes are told through ASSUME_ENV, which is read at import.
    """
    global _assumed
    _assumed = _assumed | parse_assumptions(" ".join(names))


def assumed() -> frozenset[str]:
    """The fixes this run has been told to treat as present."""
    return _assumed


def forget_assumptions() -> None:
    """Drop them again, for a test that sets its own."""
    global _assumed
    _assumed = frozenset()


@dataclass(frozen=True)
class Machine:
    """What a device is, and the properties a suite adapts to."""

    kind: str
    product: str
    # What /v1/info reported, when the caller had it. It names the machine in
    # a skip reason and decides nothing: which firmware carries which fix is
    # the table's business, because the two release lines number themselves
    # independently and 1.2.0 is not an older 3.15.
    firmware: str = ""

    @property
    def launcher_browser_entry(self) -> str | None:
        """The launcher entry leading to the file browser, or None.

        A C64 Ultimate does not put the file browser behind the menu button.
        The button opens a launcher listing the browser, the online search and
        the settings screens, and the browser is its first entry. The other
        two machines open the browser directly and have no launcher.
        """
        return "DISK FILE BROWSER" if self.kind == C64U else None

    @property
    def menu_opens_on_launcher(self) -> bool:
        """Whether the menu button opens something other than the browser."""
        return self.launcher_browser_entry is not None

    @property
    def back_presses_to_close_menu(self) -> int:
        """Back presses from the file browser until the menu closes.

        One on most machines: the browser is the top of the object stack, so
        leaving it leaves the menu. Two on a C64 Ultimate, where the launcher
        sits between the browser and the closed menu. A caller uses this to
        prove nothing is stacked on top of the browser, which is a thing the
        screen cannot show: measured on a C64 Ultimate, RUN/STOP in the
        browser returns to the launcher rather than closing the menu.
        """
        return 2 if self.kind == C64U else 1

    @property
    def search_service(self) -> str:
        """The name of the online search this machine offers."""
        return "CommoServe" if self.kind == C64U else "Assembly 64"

    @property
    def search_menu_entry(self) -> str:
        """The menu entry that opens the online search's query form.

        Both services draw the same form: a column of criteria fields over a
        "<<  Submit  >>" button. Where the entry lives differs, which is what
        `search_in_launcher` says.
        """
        return "COMMOSERVE FILE SEARCH" if self.kind == C64U else "Assembly 64"

    @property
    def search_in_launcher(self) -> bool:
        """Whether the search entry is in the launcher or in the task menu.

        A C64 Ultimate lists "COMMOSERVE FILE SEARCH" as the launcher's second
        entry, under the file browser, and its task menu has no search entry at
        all. The other two put "Assembly 64" first in the task menu and have no
        launcher.
        """
        return self.kind == C64U

    @property
    def search_form_title(self) -> str:
        """The title the online search's query form draws."""
        return ("CommoServe File Search" if self.kind == C64U
                else "Assembly 64 Query Form")

    @property
    def machine_task_category(self) -> str:
        """The task-menu category holding Reset, Reboot and the power actions.

        C64_Subsys registers them under "C64 Machine"
        (software/io/c64/c64_subsys.cc). A C64 Ultimate lists the same actions
        under "Power & Reset": read off the device on 2026-09-07, where that
        category offered Reset C64, Reboot C64, Reboot (Clr Mem), Power OFF,
        Power Cycle, Save C64 Memory and Save REU Memory. Only the category
        differs; the action labels are the same on both.
        """
        return "Power & Reset" if self.kind == C64U else "C64 Machine"

    @property
    def rest_workers(self) -> int:
        """How many REST calls this machine can be asked for at once.

        An Ultimate II+ has only a wireless link: three concurrent workers
        through the 77-route sweep took an Ultimate II+L off the network for
        several minutes. The others answer three at a time.
        """
        return 1 if self.kind == U2 else 3

    @property
    def task_menu_key(self) -> str:
        """The key that opens the task menu over the file browser.

        The status row says so: "F1=MENU F3/F5=PGUP/DN F7=HELP" on a C64
        Ultimate, "F5=MENU F1/F7=PGUP/DN F3=HELP" on the others.
        """
        return "F1" if self.kind == C64U else "F5"

    # Which letters the file browser reads as cursor movement follows the
    # "Navigation Style" setting, so it is read from the device; see
    # tests/lib/navigation.py.

    @property
    def page_up_key(self) -> str:
        return "F3" if self.kind == C64U else "F1"

    @property
    def page_down_key(self) -> str:
        return "F5" if self.kind == C64U else "F7"

    @property
    def help_key(self) -> str:
        return "F7" if self.kind == C64U else "F3"

    @property
    def settings_key(self) -> str:
        """The key that opens the settings menu over the file browser.

        F2 on every machine: each keymap of UserInterface::keymapper turns KEY_F2
        into KEY_CONFIG, the C64 Ultimate's as well as the others'
        (software/userinterface/userinterface.cc). Asked for here, beside the
        other function keys, so no caller pins it.
        """
        return "F2"

    @property
    def has_data_streams(self) -> bool:
        """Whether the machine serves the VIC, audio and debug streams.

        socket_dma.cc builds the stream commands, and the debug register that
        selects what the debug stream carries, only under `#ifdef U64`, which the
        C64 Ultimate is built with as well. A cartridge leaves them unanswered.
        """
        return self.kind != U2

    @property
    def reaches_ram_under_rom(self) -> bool:
        """Whether its DMA can read the C64 RAM that BASIC, I/O and KERNAL cover.

        An Ultimate 64 reads RAM directly. A cartridge reaches memory through the
        6510's own $01 mapping, so it sees the ROMs where the CPU sees them.
        """
        return self.kind != U2

    @property
    def described(self) -> str:
        """The machine and its firmware, for a reason someone has to act on."""
        return f"{self.product} {self.firmware}".strip()

    def has_fix(self, name: str) -> bool:
        """Whether this machine's firmware carries the fix `name` tags.

        A name with no table entry is a fix nothing lacks, so it answers True:
        that is what makes deleting a propagated fix from the table a one-line
        edit rather than an edit per tagged check.
        """
        entry = FIXES.get(name)
        if entry is None:
            return True
        return (ASSUME_ALL in _assumed or name in _assumed
                or self.kind not in entry.lacking)

    def lacks_fix(self, name: str) -> bool:
        """Whether a check has to leave out what `name` fixes, for one that narrows instead of skipping.

        Tags the next check, as skip_without_fix does, when the fix is only assumed.
        """
        if self.assumed_fix(name):
            note_assumed_fix(name, self.kind)
        return not self.has_fix(name)

    def missing_fix(self, name: str) -> str | None:
        """Why a check tagged `name` cannot run here, or None when it can."""
        if self.has_fix(name):
            return None
        return f"needs the {name} fix, which {self.described} does not have"

    def assumed_fix(self, name: str) -> bool:
        """Whether `name` answers has_fix() True here only because it was
        assumed, rather than because this machine has it or never lacked it.

        The one case skip_without_fix runs the check instead of skipping it
        without the firmware having actually changed; see note_assumed_fix.
        """
        entry = FIXES.get(name)
        return (entry is not None and self.kind in entry.lacking
                and (ASSUME_ALL in _assumed or name in _assumed))

    def skip_without_fix(self, name: str, label: str) -> bool:
        """Report `label` as skipped, and answer True, when the fix is absent.

        The one line a tagged check needs, and the caller returns on True:

            if device.machine.skip_without_fix(
                    machine.KEY_INJECTION_LOSES_NO_CHARACTER, LABEL):
                return
            with check(LABEL):
                ...

        The skipped check keeps its own numbered line, and the reason on it
        names both the fix and the machine, so a check that did not run is
        never left looking green. Answering with a bool rather than raising is
        what keeps this to the reporting the library already has.
        """
        reason = self.missing_fix(name)
        if reason is None:
            if self.assumed_fix(name):
                note_assumed_fix(name, self.kind)
            return False
        check_start(label)
        check_skip(reason)
        return True

    def __str__(self) -> str:
        return self.product


# What a caller can hand back from `fetch_product`: the product on its own, or
# the product and the firmware version when it has both.
Reported = str | tuple[str, str]


def classify(product: str, firmware: str = "") -> Machine:
    """The machine a `/v1/info` product string names."""
    for needle, kind in _PRODUCTS:
        if needle.lower() in product.lower():
            return Machine(kind=kind, product=product, firmware=firmware)
    raise UnknownMachine(
        f"unknown product {product!r}: this run cannot tell which machine it "
        f"is aimed at, so it cannot choose the right menu layout")


_cache: dict[str, Machine] = {}


def identify(host: str, fetch_product: Callable[[], Reported]) -> Machine:
    """The machine `host` is, fetching its product string at most once.

    `fetch_product` is supplied by the caller rather than built here, so this
    module needs no REST client of its own and a test can drive it without a
    device. It returns the product, or the product and the firmware version as
    a pair when the caller has both: one `/v1/info` answer carries the two, and
    the version is what a skip reason names the machine by.
    """
    cached = _cache.get(host)
    if cached is None:
        reported = fetch_product()
        if isinstance(reported, str):
            cached = classify(reported)
        else:
            product, firmware = reported
            cached = classify(product, firmware)
        _cache[host] = cached
    return cached


def forget(host: str | None = None) -> None:
    """Drop what was learnt, for a test that identifies more than one machine."""
    if host is None:
        _cache.clear()
    else:
        _cache.pop(host, None)
