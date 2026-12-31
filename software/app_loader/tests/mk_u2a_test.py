#!/usr/bin/env python3
"""Host test of software/appsdk/tools/mk_u2a.py, with ELF files made here."""

import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "appsdk" / "tools"))

import mk_u2a  # noqa: E402

LOAD = mk_u2a.U2A_LOAD_ADDR
MANIFEST = {"id": "demo", "name": "Demo", "version": "1.0"}


def make_elf(machine=mk_u2a.EM_RISCV, code=b"\x13\0\0\0" * 4, addr=LOAD, start=LOAD + 4, bss=100):
    """A 32-bit ELF with .text, .bss, .symtab and .strtab, and only the fields mk_u2a reads."""
    names = b"\0_app_start\0_bss_end\0"
    bss_addr = addr + len(code)
    syms = bytes(16)
    if start is not None:
        syms += struct.pack("<IIIBBH", 1, start, 0, 0, 0, 1)
    syms += struct.pack("<IIIBBH", 12, bss_addr + bss, 0, 0, 0, 2)
    code_at = 52
    syms_at = code_at + len(code)
    names_at = syms_at + len(syms)
    table_at = names_at + len(names)
    sections = [
        (0,) * 10,
        (0, 1, 6, addr, code_at, len(code), 0, 0, 4, 0),
        (0, 8, 3, bss_addr, 0, bss, 0, 0, 4, 0),
        (0, 2, 0, 0, syms_at, len(syms), 4, 0, 4, 16),
        (0, 3, 0, 0, names_at, len(names), 0, 0, 1, 0),
    ]
    head = b"\x7fELF\x01\x01\x01" + bytes(9)
    head += struct.pack("<HHIIIIIHHHHHH", 2, machine, 1, addr, 0, table_at, 0, 52, 0, 0, 40, len(sections), 0)
    return head + code + syms + names + b"".join(struct.pack("<10I", *s) for s in sections)


class PackerTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)

    def spec(self, arch="riscv32", **kwargs):
        path = self.dir / f"{arch}.elf"
        path.write_bytes(make_elf(**kwargs))
        return f"{arch}={path}"

    def manifest(self, obj):
        path = self.dir / "manifest.json"
        path.write_text(obj if isinstance(obj, str) else json.dumps(obj), encoding="utf-8")
        return path

    def refused(self, text, call, *args):
        with self.assertRaises(mk_u2a.BuildError) as caught:
            call(*args)
        self.assertIn(text, str(caught.exception))

    def test_file_layout(self):
        code = bytes(range(32))
        specs = [self.spec("nios2", machine=mk_u2a.EM_NIOS2), self.spec(code=code)]
        blob, _, size = mk_u2a.build_u2a("Demo", specs, self.manifest(MANIFEST))
        head = struct.unpack_from("<IHHHHHHIII28s8s", blob)
        self.assertEqual(head[:7], (0x50504155, 64, 1, 1, 1, 2, size))
        self.assertEqual(head[7:10], (64, 64 + 48, 0))
        self.assertEqual(head[10].rstrip(b"\0"), b"Demo")
        text = blob[head[8]:head[8] + size]
        self.assertEqual(text[-1], 0)
        self.assertEqual(json.loads(text[:-1]), MANIFEST)
        arch, _, load, entry, offset, length, bss = struct.unpack_from("<HHIIIII", blob, 64 + 24)
        self.assertEqual((arch, load, entry, length, bss), (2, LOAD, 4, 32, 100))
        self.assertEqual(blob[offset:offset + length], code)
        self.assertEqual(offset + length, len(blob))

    def test_without_manifest(self):
        blob, _, size = mk_u2a.build_u2a("Demo", [self.spec()], None)
        self.assertEqual(size, 0)
        self.assertEqual(struct.unpack_from("<I", blob, 24)[0], 0)

    def test_refused_programs(self):
        build = mk_u2a.build_variant
        self.refused("does not match", build, self.spec(machine=mk_u2a.EM_NIOS2))
        self.refused("first section at", build, self.spec(addr=LOAD + 16, start=LOAD + 20))
        self.refused("_app_start not found", build, self.spec(start=None))
        self.refused("outside the payload", build, self.spec(start=LOAD + 16))
        self.refused("exceed the app area", build, self.spec(bss=mk_u2a.U2A_AREA_SIZE))
        self.refused("expected <arch>=<elf>", build, "z80=x.elf")
        self.refused("only once", mk_u2a.build_u2a, "Demo", [self.spec(), self.spec()], None)

    def test_refused_manifests(self):
        def refused(text, obj):
            self.refused(text, mk_u2a.build_manifest, self.manifest(obj))

        refused("'version' is required", {"id": "demo", "name": "Demo"})
        refused("may only contain", {**MANIFEST, "id": "De mo"})
        refused("1..31 bytes", {**MANIFEST, "id": "a" * 32})
        refused("without dot", {**MANIFEST, "filetypes": [{"ext": ".cr", "label": "L", "action": "a"}]})
        refused("at most 8", {**MANIFEST, "tasks": [{}] * 9})
        refused("duplicate key", '{"id": "a", "id": "b"}')
        refused("must be a JSON object", "[]")


if __name__ == "__main__":
    unittest.main()
