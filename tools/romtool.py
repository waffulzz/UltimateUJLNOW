"""UJL NOW! board ROM helper.

  python -I tools/romtool.py prog ROMDIR OUT        build the 4 MB program image (ul1vera.2l/2p byte-interleaved)
  python -I tools/romtool.py extract ROMDIR OUTDIR  program image, unpacked overlays (OUTDIR/ov/ovNN.bin),
                                                     interleaved flash images rom0.bin / rom1.bin
  python -I tools/romtool.py dis IMAGE BASE START [N] disassemble N instructions at address START
                                                     (IMAGE is loaded at BASE, both hex)
"""
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "recomp"))
from mips import Insn  # noqa: E402

PROG_BASE = 0xBFC00000  # program ROM, boot vector (KSEG1 view of 0x1fc00000)


def build_prog(romdir):
    lo = open(os.path.join(romdir, "ul1vera.2l"), "rb").read()
    hi = open(os.path.join(romdir, "ul1vera.2p"), "rb").read()
    assert len(lo) == len(hi) == 0x200000
    out = bytearray(0x400000)
    out[0::2] = lo
    out[1::2] = hi
    return bytes(out)


OVERLAY_DIR = 0xC0000  # program-image offset of the packed overlay directory
MAIN_ROM, MAIN_SIZE = 0x28000, 0x76600  # game executable: ROM 0x28000..0x9e600, runs at RAM 0x80010000
MAIN_BASE = MAIN_ENTRY = 0x80010000
OVERLAY_BASE = 0x80311898  # every unpacked overlay runs here


def le32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def unpack_lzss(src):
    """Board overlay packing: u32 size, u32 packed end, then LZSS (4 KB window, cursor 4078, 3..18 byte copies)."""
    size, end = le32(src, 0), le32(src, 4)
    out, window, cur, at, flags = bytearray(), bytearray(4096), 4078, 8, 0
    while len(out) < size:
        flags >>= 1
        if not flags & 0x100:
            flags = src[at] | 0xFF00
            at += 1
        if flags & 1:
            vals = [src[at]]
            at += 1
        else:
            a, b = src[at], src[at + 1]
            at += 2
            frm = a | ((b & 0xF0) << 4)
            vals = []
            for i in range((b & 15) + 3):
                v = window[(frm + i) & 4095]
                vals.append(v)
                window[cur] = v
                cur = (cur + 1) & 4095
            out += bytes(vals)
            continue
        out += bytes(vals)
        window[cur] = vals[0]
        cur = (cur + 1) & 4095
    assert at <= end
    return bytes(out[:size])


def overlay_spans(prog):
    spans, i = [], 0
    while True:
        s, e = le32(prog, OVERLAY_DIR + 4 * i), le32(prog, OVERLAY_DIR + 4 * (i + 1))
        if not 0x400 <= s < e <= len(prog) - OVERLAY_DIR:
            return spans
        spans.append((OVERLAY_DIR + s, OVERLAY_DIR + e))
        i += 1


def flash_files(image):
    """Flash pair (ul1rom0l/0u) directory: u32 start offsets, file k spans [k]..[k+1]."""
    files, i = [], 0
    while True:
        s, e = le32(image, 4 * i), le32(image, 4 * (i + 1))
        if not s < e <= len(image):
            return files
        files.append((s, e))
        i += 1


def build_flash(romdir, lo_name, hi_name):
    lo = open(os.path.join(romdir, lo_name), "rb").read()
    hi = open(os.path.join(romdir, hi_name), "rb").read()
    out = bytearray(len(lo) * 2)
    out[0::2] = lo
    out[1::2] = hi
    return bytes(out)


def dis(data, base, start, n):
    for i in range(n):
        a = start + 4 * i
        off = a - base
        if not 0 <= off <= len(data) - 4:
            break
        w = struct.unpack_from("<I", data, off)[0]
        print(f"{a:08x}: {w:08x}  {Insn(a, w)}")


def main(argv):
    if len(argv) >= 3 and argv[0] == "prog":
        open(argv[2], "wb").write(build_prog(argv[1]))
    elif len(argv) >= 3 and argv[0] == "extract":
        prog = build_prog(argv[1])
        os.makedirs(os.path.join(argv[2], "ov"), exist_ok=True)
        open(os.path.join(argv[2], "prog.bin"), "wb").write(prog)
        # the game executable's code+data (ROM 0x28000 -> RAM 0x80010000), without the packed overlays
        open(os.path.join(argv[2], "main.bin"), "wb").write(prog[MAIN_ROM:MAIN_ROM + MAIN_SIZE])
        for i, (s, e) in enumerate(overlay_spans(prog)):
            data = unpack_lzss(prog[s:e])
            open(os.path.join(argv[2], "ov", f"ov{i:02d}.bin"), "wb").write(data)
            print(f"ov{i:02d}: packed {e - s:7d} -> {len(data):7d}")
        flash = build_flash(argv[1], "ul1rom0l.ic12", "ul1rom0u.ic11")
        open(os.path.join(argv[2], "rom0.bin"), "wb").write(flash)
        open(os.path.join(argv[2], "rom1.bin"), "wb").write(build_flash(argv[1], "ul1rom1l.ic10", "ul1rom1u.ic9"))
        for i, (s, e) in enumerate(flash_files(flash)):
            print(f"rom0 file {i:2d}: {s:#08x} {e - s:8d}")
    elif len(argv) >= 4 and argv[0] == "dis":
        data = open(argv[1], "rb").read()
        dis(data, int(argv[2], 16), int(argv[3], 16), int(argv[4]) if len(argv) > 4 else 64)
    else:
        print(__doc__)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
