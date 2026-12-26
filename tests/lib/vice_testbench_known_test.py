#!/usr/bin/env python3
"""The known failures of the machine's own SID must not judge a chip in a socket.

With `--sid sockets` the programs of VICE's testbench meet the chips in the SID
sockets. An entry about the machine's own SID, left in, fails the suite for a
chip that passes and warns only for one that fails. The other entries of the
list stay in effect with either SID.
"""
import sys
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "e2e" / "io" / "c64"))
import vice_testbench_test as suite
from report import suite_fail, suite_ok

KNOWN = suite.parse_known(suite.KNOWN_FAILURES.read_text(encoding="utf-8"))
# One entry about the machine's own SID, and one that has nothing to do with it.
OWN_SID_PROGRAM = "SID/busvalue/busvalue.prg"
OTHER_PROGRAM = "general/Lorenz-2.15/src/cpuport.prg"


def program(path: str) -> suite.Program:
    return suite.Program(path, 1, (), path.removesuffix(".prg"))


def verdict(path: str, value: int, sid: str) -> tuple[str, bool]:
    """How the suite closes the check of the program at `path`, and what judge() returns."""
    with mock.patch.object(suite, "check_ok") as ok, \
            mock.patch.object(suite, "check_warn") as warn, \
            mock.patch.object(suite, "check_fail") as fail:
        met = suite.judge(program(path), value, suite.known_for(KNOWN, sid))
    closed = [name for name, call in (("ok", ok), ("warn", warn), ("fail", fail)) if call.called]
    assert len(closed) == 1, closed
    return closed[0], met


class KnownFailuresTest(unittest.TestCase):
    def test_the_list_holds_both_kinds_of_entry(self):
        self.assertTrue(KNOWN[OWN_SID_PROGRAM].startswith(suite.OWN_SID))
        self.assertFalse(KNOWN[OTHER_PROGRAM].startswith(suite.OWN_SID))

    def test_own_sid_keeps_every_entry(self):
        self.assertEqual(suite.known_for(KNOWN, "own"), KNOWN)

    def test_sockets_leave_out_the_own_sid_entries_only(self):
        left = suite.known_for(KNOWN, "sockets")
        own_sid = {path for path, reason in KNOWN.items() if reason.startswith(suite.OWN_SID)}
        self.assertTrue(own_sid)
        self.assertEqual(set(KNOWN) - set(left), own_sid)
        self.assertTrue(all(path.startswith("SID/") for path in own_sid))
        self.assertEqual({path: KNOWN[path] for path in left}, left)

    def test_a_chip_in_a_socket_is_judged_as_the_list_expects(self):
        self.assertEqual(verdict(OWN_SID_PROGRAM, suite.PASS, "sockets"), ("ok", True))
        self.assertEqual(verdict(OWN_SID_PROGRAM, suite.FAIL, "sockets"), ("fail", False))

    def test_the_own_sid_is_judged_by_its_known_failure(self):
        self.assertEqual(verdict(OWN_SID_PROGRAM, suite.FAIL, "own"), ("warn", True))
        self.assertEqual(verdict(OWN_SID_PROGRAM, suite.PASS, "own"), ("fail", False))

    def test_the_other_known_failures_hold_with_either_sid(self):
        for sid in ("own", "sockets"):
            with self.subTest(sid=sid):
                self.assertEqual(verdict(OTHER_PROGRAM, suite.FAIL, sid), ("warn", True))
                self.assertEqual(verdict(OTHER_PROGRAM, suite.PASS, sid), ("fail", False))


if __name__ == "__main__":
    result = unittest.main(exit=False).result
    if result.wasSuccessful():
        suite_ok("vice_testbench_known_test")
    else:
        suite_fail("vice_testbench_known_test", "known-failure regressions failed")
    raise SystemExit(not result.wasSuccessful())
