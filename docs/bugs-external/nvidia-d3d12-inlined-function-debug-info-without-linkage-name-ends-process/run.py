#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the NVIDIA reproduction: an inlined function's debug info without a linkageName fails the compile.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc with clang-cl and compiles shader.hlsl (a ray-tracing library) and compute.hlsl with dxc.
That is the newest Windows SDK's dxc unless --dxc names one, run with `-Zi -Qembed_debug`.
So each container carries its debug module, the ILDB part.
DXC gives the inlined function's DISubprogram a linkageName.
The variant is the same container with that one operand cleared in the ILDB part's bitcode.
The controls: the module rewritten with nothing cleared, the variant with the subprogram's isDefinition cleared as
well, the entry point's linkageName cleared instead, and the variant as a compute pipeline.
Every rewritten container is re-signed with the container digest.
Each container is compiled into a pipeline in a process of its own, with and without the D3D12 debug layer.
Each process runs under a fresh executable name, so the driver's shader cache has nothing for it.
Windows only, since the bug is D3D12's.

    uv run run.py [--dxc <dxc.exe>] [--vendor <hex PCI id>] [--verbose]

Exits 1 when the variant fails with the debug layer and every other arm compiles, 0 when every arm compiles,
2 when inconclusive.
"""

from __future__ import annotations

import argparse
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid
from pathlib import Path

HERE = Path(__file__).parent
SOURCE = HERE / "repro.cc"
SHADER = HERE / "shader.hlsl"
COMPUTE = HERE / "compute.hlsl"

METADATA_BLOCK = 15
METADATA_SUBPROGRAM = 21  # LLVM 3.7: [distinct, scope, name, linkageName, file, line, type, isLocal, isDefinition, ...]
SUBPROGRAM_LINKAGE_NAME = 3
SUBPROGRAM_IS_DEFINITION = 8
SUBPROGRAM_FUNCTION = 15


# ---- an LLVM bitstream reader and an unabbreviated writer, enough to change one operand of a record

class Bits:
    def __init__(self, data: bytes):
        self.data, self.pos = data, 0

    def read(self, n: int) -> int:
        v = 0
        for i in range(n):
            v |= ((self.data[self.pos >> 3] >> (self.pos & 7)) & 1) << i
            self.pos += 1
        return v

    def vbr(self, n: int) -> int:
        v, shift, hi = 0, 0, 1 << (n - 1)
        while True:
            piece = self.read(n)
            v |= (piece & (hi - 1)) << shift
            shift += n - 1
            if not piece & hi:
                return v

    def align32(self) -> None:
        self.pos = (self.pos + 31) & ~31


CHAR6 = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._"


def read_abbrev(b: Bits) -> list:
    ops = []
    for _ in range(b.vbr(5)):
        if b.read(1):
            ops.append(("lit", b.vbr(8)))
        else:
            enc = b.read(3)
            ops.append((("fixed", "vbr")[enc - 1], b.vbr(5)) if enc in (1, 2) else ({3: "array", 4: "char6"}[enc], None))
    return ops


def scalar(b: Bits, op) -> int:
    kind, v = op
    return v if kind == "lit" else b.read(v) if kind == "fixed" else b.vbr(v) if kind == "vbr" else ord(CHAR6[b.read(6)])


def abbreviated(b: Bits, abbrev: list) -> list[int]:
    vals, i = [], 0
    while i < len(abbrev):
        if abbrev[i][0] == "array":
            vals += [scalar(b, abbrev[i + 1]) for _ in range(b.vbr(6))]
            i += 2
        else:
            vals.append(scalar(b, abbrev[i]))
            i += 1
    return vals


def parse_block(b: Bits, width: int, block_id: int, blockinfo: dict[int, list]) -> list:
    abbrevs, items, current = list(blockinfo.get(block_id, [])), [], None
    while True:
        aid = b.read(width)
        if aid == 0:
            b.align32()
            return items
        if aid == 1:
            sub, w = b.vbr(8), b.vbr(4)
            b.align32()
            b.read(32)
            items.append(("block", sub, w, parse_block(b, w, sub, blockinfo)))
        elif aid == 2:
            abbrev = read_abbrev(b)
            (blockinfo.setdefault(current, []) if block_id == 0 else abbrevs).append(abbrev)
        else:
            if aid == 3:
                code, n = b.vbr(6), b.vbr(6)
                ops = [b.vbr(6) for _ in range(n)]
            else:
                vals = abbreviated(b, abbrevs[aid - 4])
                code, ops = vals[0], vals[1:]
            if block_id == 0 and code == 1:
                current = ops[0]
            items.append(("record", code, ops))


class Writer:
    def __init__(self):
        self.bits: list[int] = []

    def write(self, v: int, n: int) -> None:
        self.bits += [(v >> i) & 1 for i in range(n)]

    def vbr(self, v: int, n: int) -> None:
        hi = 1 << (n - 1)
        while True:
            piece, v = v & (hi - 1), v >> (n - 1)
            self.write(piece | hi if v else piece, n)
            if not v:
                return

    def align32(self) -> None:
        self.bits += [0] * (-len(self.bits) % 32)

    def emit_block(self, block_id: int, width: int, items: list, outer: int) -> None:
        self.write(1, outer)
        self.vbr(block_id, 8)
        self.vbr(width, 4)
        self.align32()
        at = len(self.bits)
        self.write(0, 32)
        start = len(self.bits)
        for it in items:
            if it[0] == "block":
                self.emit_block(it[1], it[2], it[3], width)
            else:
                self.write(3, width)
                self.vbr(it[1], 6)
                self.vbr(len(it[2]), 6)
                for o in it[2]:
                    self.vbr(o, 6)
        self.write(0, width)
        self.align32()
        words = (len(self.bits) - start) // 32
        self.bits[at:at + 32] = [(words >> i) & 1 for i in range(32)]

    def to_bytes(self) -> bytes:
        self.align32()
        out = bytearray(len(self.bits) // 8)
        for i, bit in enumerate(self.bits):
            out[i >> 3] |= bit << (i & 7)
        return bytes(out)


# ---- the container digest the runtime checks (bytes 4..20): MD5's rounds with DXBC's own padding, over byte 20 on

_S = [7, 12, 17, 22] * 4 + [5, 9, 14, 20] * 4 + [4, 11, 16, 23] * 4 + [6, 10, 15, 21] * 4
_K = [int(abs(math.sin(i + 1)) * 2**32) & 0xFFFFFFFF for i in range(64)]


def _transform(state: list[int], block: bytes) -> None:
    m = struct.unpack("<16I", block)
    a, b, c, d = state
    for i in range(64):
        if i < 16:
            f, g = (b & c) | (~b & d), i
        elif i < 32:
            f, g = (d & b) | (~d & c), (5 * i + 1) % 16
        elif i < 48:
            f, g = b ^ c ^ d, (3 * i + 5) % 16
        else:
            f, g = c ^ (b | ~d & 0xFFFFFFFF), (7 * i) % 16
        f = (f + a + _K[i] + m[g]) & 0xFFFFFFFF
        a, d, c = d, c, b
        b = (b + (((f << _S[i]) | (f >> (32 - _S[i]))) & 0xFFFFFFFF)) & 0xFFFFFFFF
    for i, v in enumerate((a, b, c, d)):
        state[i] = (state[i] + v) & 0xFFFFFFFF


def digest(container: bytes) -> bytes:
    data = container[20:]
    state = [0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476]
    full = len(data) // 64 * 64
    for at in range(0, full, 64):
        _transform(state, data[at:at + 64])
    rest, bits = data[full:], (len(data) * 8) & 0xFFFFFFFF
    tail = struct.pack("<I", (bits >> 2) | 1)
    if len(rest) >= 56:
        _transform(state, (rest + b"\x80").ljust(64, b"\0"))
        _transform(state, struct.pack("<I", bits) + bytes(56) + tail)
    else:
        _transform(state, (struct.pack("<I", bits) + rest + b"\x80").ljust(60, b"\0") + tail)
    return struct.pack("<4I", *state)


# ---- the variant

def rewrite_debug_module(container: bytes, edit: str) -> tuple[bytes, int]:
    """The container with its ILDB part's bitcode written again unabbreviated and re-signed, its DISubprograms edited.

    `keep` changes none; `inlined` clears the linkageName of each one an entry point inlined (no `function:`).
    `inlined-declaration` does that and clears its isDefinition too.
    `entry` clears the entry point's linkageName alone.
    Returns how many subprograms changed.
    """
    if digest(container) != container[4:20]:
        raise SystemExit("the container's digest is not the one this script computes")
    count = struct.unpack_from("<I", container, 28)[0]
    parts = []
    for off in struct.unpack_from(f"<{count}I", container, 32):
        size = struct.unpack_from("<I", container, off + 4)[0]
        parts.append((container[off:off + 4], container[off + 8:off + 8 + size]))
    ildb = dict(parts)[b"ILDB"]
    program_version, _, magic, dxil_version, bc_offset, bc_size = struct.unpack_from("<II4sIII", ildb, 0)
    b = Bits(ildb[8 + bc_offset:8 + bc_offset + bc_size])
    assert b.read(32) == 0xDEC04342 and b.read(2) == 1
    module_id, module_width = b.vbr(8), b.vbr(4)
    b.align32()
    b.read(32)
    module = parse_block(b, module_width, module_id, {})

    cleared = 0
    for it in module:
        if it[0] == "block" and it[1] == METADATA_BLOCK:
            for r in it[3]:
                if r[0] == "record" and r[1] == METADATA_SUBPROGRAM:
                    ops = r[2]
                    inlined = not ops[SUBPROGRAM_FUNCTION]
                    if not ops[SUBPROGRAM_LINKAGE_NAME] or edit == "keep" or inlined != edit.startswith("inlined"):
                        continue
                    ops[SUBPROGRAM_LINKAGE_NAME] = 0
                    if edit == "inlined-declaration":
                        ops[SUBPROGRAM_IS_DEFINITION] = 0
                    cleared += 1

    w = Writer()
    w.write(0xDEC04342, 32)
    w.emit_block(module_id, module_width, module, 2)
    bitcode = w.to_bytes()
    new_ildb = struct.pack("<II4sIII", program_version, (24 + len(bitcode)) // 4, magic, dxil_version, 16,
                           len(bitcode)) + bitcode
    parts = [(f, new_ildb if f == b"ILDB" else blob) for f, blob in parts]
    header = 32 + 4 * len(parts)
    offsets, body = [], b""
    for f, blob in parts:
        offsets.append(header + len(body))
        body += f + struct.pack("<I", len(blob)) + blob
    out = bytearray(b"DXBC" + bytes(16) + container[20:24] + struct.pack("<II", header + len(body), len(parts))
                    + struct.pack(f"<{len(parts)}I", *offsets) + body)
    out[4:20] = digest(bytes(out))
    return bytes(out), cleared


# ---- the run

def find_dxc() -> Path | None:
    kits = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Windows Kits" / "10" / "bin"
    candidates = sorted(kits.glob("10.*/x64/dxc.exe"), key=lambda p: tuple(int(x) for x in p.parent.parent.name.split(".")))
    return candidates[-1] if candidates else None


def build(workdir: Path) -> Path | None:
    exe = workdir / "repro.exe"
    if not shutil.which("clang-cl"):
        print("no clang-cl on PATH", file=sys.stderr)
        return None
    cmd = ["clang-cl", "/O2", "/std:c++20", "/EHsc", "/MD", "/nologo", str(SOURCE), f"/Fe:{exe}", f"/Fo:{workdir / 'repro.obj'}"]
    out = subprocess.run(cmd, capture_output=True, text=True, cwd=workdir)
    if out.returncode != 0 or not exe.is_file():
        print(out.stdout, out.stderr, file=sys.stderr)
        return None
    return exe


def create_pipeline(exe: Path, container: Path, compute: bool, debug_layer: bool, vendor: str) -> tuple[str, list[str]]:
    """One pipeline in a process of its own, run under a name the driver's shader cache has never seen."""
    fresh = exe.with_name(f"repro-{uuid.uuid4().hex[:12]}.exe")
    shutil.copyfile(exe, fresh)
    cmd = [str(fresh), str(container), "--vendor", vendor]
    cmd += (["--compute"] if compute else []) + (["--debug-layer"] if debug_layer else [])
    try:
        out = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        return "timeout", []
    code = out.returncode & 0xFFFFFFFF
    verdict = {0: "compiled", 2: "no adapter", 3: "refused"}.get(code, f"crashed (exit {code:#x})")
    return verdict, (out.stdout + out.stderr).strip().splitlines()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dxc", type=Path)
    parser.add_argument("--vendor", default="10de")
    parser.add_argument("--verbose", action="store_true", help="print every arm's output")
    args = parser.parse_args()
    if sys.platform != "win32":
        print("D3D12 runs on Windows alone")
        return 2
    dxc = args.dxc or find_dxc()
    if dxc is None:
        print("no Windows SDK dxc found; pass --dxc")
        return 2
    with tempfile.TemporaryDirectory() as tmp:
        workdir = Path(tmp)
        exe = build(workdir)
        if exe is None:
            return 2
        compiled = {}
        for name, target, source in (("library", ["-T", "lib_6_6"], SHADER),
                                     ("compute", ["-T", "cs_6_6", "-E", "cs"], COMPUTE)):
            compiled[name] = workdir / f"{name}.dxil"
            out = subprocess.run([str(dxc), "-nologo", *target, "-Zi", "-Qembed_debug", "-Fo", str(compiled[name]),
                                  str(source)], capture_output=True, text=True)
            if out.returncode != 0:
                print(out.stdout, out.stderr, file=sys.stderr)
                return 2

        # (label, which container, the edit, a compute pipeline)
        arms = [
            ("DXC's library, as it wrote it", "library", None, False),
            ("its debug module rewritten", "library", "keep", False),
            ("inlined linkageName cleared", "library", "inlined", False),
            ("... and isDefinition cleared", "library", "inlined-declaration", False),
            ("entry's linkageName cleared", "library", "entry", False),
            ("compute, inlined cleared", "compute", "inlined", True),
        ]
        results: dict[tuple[str, bool], str] = {}
        for label, name, edit, compute in arms:
            path = compiled[name]
            if edit is not None:
                data, changed = rewrite_debug_module(path.read_bytes(), edit)
                if edit != "keep" and changed == 0:
                    print(f"{label}: dxc wrote no DISubprogram to edit; nothing to test")
                    return 2
                path = workdir / f"{name}-{edit}.dxil"
                path.write_bytes(data)
            for debug_layer in (False, True):
                verdict, lines = create_pipeline(exe, path, compute, debug_layer, args.vendor)
                results[(label, debug_layer)] = verdict
                adapter = next((line for line in lines if line.startswith("adapter:")), "")
                layer = "debug layer" if debug_layer else "no debug layer"
                print(f"{label:30} {layer:15} {verdict:24} {adapter}")
                if args.verbose or verdict not in ("compiled", "no adapter"):
                    for line in lines:  # the debug layer's live-object report at exit says nothing here
                        if not line.startswith(("adapter:", "debug layer (severity 2, id 0)")):
                            print(f"    | {line}")
    verdicts = set(results.values())
    if verdicts & {"no adapter", "timeout"}:
        print("inconclusive: no such adapter, or a run did not finish")
        return 2
    failing = [k for k, v in results.items() if v != "compiled"]
    if failing == [("inlined linkageName cleared", True)]:
        print("REPRODUCED: with the debug layer on, the driver fails a module whose inlined function's "
              "DISubprogram has no linkageName")
        return 1
    if not failing:
        print("not reproduced: every arm compiles")
        return 0
    print("inconclusive: an arm other than the cleared inlined linkageName under the debug layer failed")
    return 2


if __name__ == "__main__":
    sys.exit(main())
