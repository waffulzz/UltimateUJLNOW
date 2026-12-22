"""H8/300H (advanced mode) disassembler for the System 12 sub-CPU program.
usage: python -I tools/h8dis.py IMAGE ADDR COUNT [--swap]
IMAGE is a raw ROM image loaded at 0; --swap byte-swaps each word first (ul1vera.11s is stored word-swapped)."""
import sys

BR = ['bra', 'brn', 'bhi', 'bls', 'bcc', 'bcs', 'bne', 'beq', 'bvc', 'bvs', 'bpl', 'bmi', 'bge', 'blt', 'bgt', 'ble']


def r8(n): return ('r%dh' % n) if n < 8 else ('r%dl' % (n - 8))
def r16(n): return ('r%d' % n) if n < 8 else ('e%d' % (n - 8))
def r32(n): return 'er%d' % (n & 7)
def s8(v): return v - 256 if v & 0x80 else v
def s16(v): return v - 65536 if v & 0x8000 else v
def abs16(v): return v | 0xFF0000 if v & 0x8000 else v


def dis(d, pc):
    def w(o): return d[pc + o] << 8 | d[pc + o + 1]
    def l(o): return w(o) << 16 | w(o + 2)
    op, b2 = d[pc], d[pc + 1]
    hi, lo = b2 >> 4, b2 & 15
    if op == 0x00: return 2, 'nop'
    if op == 0x01:
        if b2 == 0x80: return 2, 'sleep'
        w2 = w(2); o2, c2 = w2 >> 8, w2 & 0xFF
        if b2 in (0x00, 0x40):
            sz = 'mov.l' if b2 == 0 else 'ldc/stc.w'
            store = c2 & 0x80; rm = (c2 >> 4) & 7; rn = c2 & 7
            reg = r32(rn) if b2 == 0 else 'ccr'
            if o2 == 0x69: m, n = '@%s' % r32(rm), 4
            elif o2 == 0x6B:
                if c2 & 0x20: m, n = '@0x%06x' % (l(4) & 0xFFFFFF), 8
                else: m, n = '@0x%06x' % abs16(w(4)), 6
            elif o2 == 0x6D: m, n = ('@-%s' % r32(rm)) if store else ('@%s+' % r32(rm)), 4
            elif o2 == 0x6F: m, n = '@(%d,%s)' % (s16(w(4)), r32(rm)), 6
            elif o2 == 0x78:
                w3 = w(4); disp = l(6) & 0xFFFFFF
                if disp & 0x800000: disp -= 0x1000000
                store = w3 & 0x80; rn = w3 & 7
                reg = r32(rn) if b2 == 0 else 'ccr'
                m, n = '@(%d,%s)' % (disp, r32(rm)), 10
            else: return 4, '.word 0x%04x,0x%04x' % (w(0), w2)
            return n, ('%s %s,%s' % (sz, reg, m)) if store else ('%s %s,%s' % (sz, m, reg))
        if b2 == 0xC0: return 4, ('mulxs.b %s,%s' if o2 == 0x50 else 'mulxs.w %s,%s') % ((r8 if o2 == 0x50 else r16)(c2 >> 4), (r16 if o2 == 0x50 else r32)(c2 & 15))
        if b2 == 0xD0: return 4, ('divxs.b %s,%s' if o2 == 0x51 else 'divxs.w %s,%s') % ((r8 if o2 == 0x51 else r16)(c2 >> 4), (r16 if o2 == 0x51 else r32)(c2 & 15))
        if b2 == 0xF0: return 4, '%s %s,%s' % ({0x64: 'or.l', 0x65: 'xor.l', 0x66: 'and.l'}.get(o2, '?'), r32(c2 >> 4), r32(c2))
        return 2, '.word 0x%04x' % w(0)
    simple = {0x02: 'stc ccr,%s' % r8(lo), 0x03: 'ldc %s,ccr' % r8(lo), 0x04: 'orc #0x%02x,ccr' % b2,
              0x05: 'xorc #0x%02x,ccr' % b2, 0x06: 'andc #0x%02x,ccr' % b2, 0x07: 'ldc #0x%02x,ccr' % b2,
              0x08: 'add.b %s,%s' % (r8(hi), r8(lo)), 0x09: 'add.w %s,%s' % (r16(hi), r16(lo)),
              0x0C: 'mov.b %s,%s' % (r8(hi), r8(lo)), 0x0D: 'mov.w %s,%s' % (r16(hi), r16(lo)),
              0x0E: 'addx %s,%s' % (r8(hi), r8(lo)), 0x14: 'or.b %s,%s' % (r8(hi), r8(lo)),
              0x15: 'xor.b %s,%s' % (r8(hi), r8(lo)), 0x16: 'and.b %s,%s' % (r8(hi), r8(lo)),
              0x18: 'sub.b %s,%s' % (r8(hi), r8(lo)), 0x19: 'sub.w %s,%s' % (r16(hi), r16(lo)),
              0x1C: 'cmp.b %s,%s' % (r8(hi), r8(lo)), 0x1D: 'cmp.w %s,%s' % (r16(hi), r16(lo)),
              0x1E: 'subx %s,%s' % (r8(hi), r8(lo)), 0x64: 'or.w %s,%s' % (r16(hi), r16(lo)),
              0x65: 'xor.w %s,%s' % (r16(hi), r16(lo)), 0x66: 'and.w %s,%s' % (r16(hi), r16(lo)),
              0x50: 'mulxu.b %s,%s' % (r8(hi), r16(lo)), 0x51: 'divxu.b %s,%s' % (r8(hi), r16(lo)),
              0x52: 'mulxu.w %s,%s' % (r16(hi), r32(lo)), 0x53: 'divxu.w %s,%s' % (r16(hi), r32(lo)),
              0x54: 'rts', 0x56: 'rte', 0x57: 'trapa #%d' % ((b2 >> 4) & 3),
              0x59: 'jmp @%s' % r32(hi), 0x5D: 'jsr @%s' % r32(hi), 0x5B: 'jmp @@0x%02x' % b2, 0x5F: 'jsr @@0x%02x' % b2}
    if op in simple: return 2, simple[op]
    if op == 0x0A: return 2, ('add.l %s,%s' % (r32(hi), r32(lo))) if hi & 8 else 'inc.b %s' % r8(lo)
    if op == 0x1A: return 2, ('sub.l %s,%s' % (r32(hi), r32(lo))) if hi & 8 else 'dec.b %s' % r8(lo)
    if op == 0x0F: return 2, ('mov.l %s,%s' % (r32(hi), r32(lo))) if hi & 8 else 'daa %s' % r8(lo)
    if op == 0x1F: return 2, ('cmp.l %s,%s' % (r32(hi), r32(lo))) if hi & 8 else 'das %s' % r8(lo)
    if op in (0x0B, 0x1B):
        t = {0: ('adds', '#1', r32), 8: ('adds', '#2', r32), 9: ('adds', '#4', r32), 5: ('inc.w', '#1', r16),
             0xD: ('inc.w', '#2', r16), 7: ('inc.l', '#1', r32), 0xF: ('inc.l', '#2', r32)}.get(hi)
        if not t: return 2, '.word 0x%04x' % w(0)
        m = t[0] if op == 0x0B else t[0].replace('adds', 'subs').replace('inc', 'dec')
        return 2, '%s %s,%s' % (m, t[1], t[2](lo))
    if 0x10 <= op <= 0x13:
        names = [('shll', 'shal'), ('shlr', 'shar'), ('rotxl', 'rotl'), ('rotxr', 'rotr')][op - 0x10]
        sz = hi & 7; reg = {0: r8, 1: r16, 3: r32}.get(sz, r8)
        return 2, '%s.%s %s' % (names[1 if hi & 8 else 0], {0: 'b', 1: 'w', 3: 'l'}.get(sz, '?'), reg(lo))
    if op == 0x17:
        t = {0: ('not.b', r8), 1: ('not.w', r16), 3: ('not.l', r32), 5: ('extu.w', r16), 7: ('extu.l', r32),
             8: ('neg.b', r8), 9: ('neg.w', r16), 0xB: ('neg.l', r32), 0xD: ('exts.w', r16), 0xF: ('exts.l', r32)}.get(hi)
        return 2, ('%s %s' % (t[0], t[1](lo))) if t else '.word 0x%04x' % w(0)
    if 0x20 <= op <= 0x2F: return 2, 'mov.b @0x%06x,%s' % (0xFFFF00 | b2, r8(op & 15))
    if 0x30 <= op <= 0x3F: return 2, 'mov.b %s,@0x%06x' % (r8(op & 15), 0xFFFF00 | b2)
    if 0x40 <= op <= 0x4F: return 2, '%s 0x%06x' % (BR[op & 15], (pc + 2 + s8(b2)) & 0xFFFFFF)
    if op == 0x55: return 2, 'bsr 0x%06x' % ((pc + 2 + s8(b2)) & 0xFFFFFF)
    if op == 0x58: return 4, '%s 0x%06x' % (BR[hi], (pc + 4 + s16(w(2))) & 0xFFFFFF)
    if op == 0x5C: return 4, 'bsr 0x%06x' % ((pc + 4 + s16(w(2))) & 0xFFFFFF)
    if op == 0x5A: return 4, 'jmp @0x%06x' % ((b2 << 16) | w(2))
    if op == 0x5E: return 4, 'jsr @0x%06x' % ((b2 << 16) | w(2))
    BITN = {0x60: 'bset', 0x61: 'bnot', 0x62: 'bclr', 0x63: 'btst', 0x70: 'bset', 0x71: 'bnot', 0x72: 'bclr',
            0x73: 'btst', 0x67: ('bst', 'bist'), 0x74: ('bor', 'bior'), 0x75: ('bxor', 'bixor'),
            0x76: ('band', 'biand'), 0x77: ('bld', 'bild')}

    def bitname(o, c):
        n = BITN.get(o, '?')
        if isinstance(n, tuple): n = n[1 if c & 0x80 else 0]
        arg = r8(c >> 4) if o <= 0x63 else '#%d' % ((c >> 4) & 7)
        return n, arg
    if op in BITN:
        n, arg = bitname(op, b2)
        return 2, '%s %s,%s' % (n, arg, r8(lo))
    if op in (0x68, 0x69, 0x6C, 0x6D, 0x6E, 0x6F):
        sz = 'w' if op & 1 else 'b'; reg = (r16 if op & 1 else r8)(lo); store = hi & 8; rm = r32(hi & 7)
        if op in (0x6C, 0x6D):
            if op == 0x6D and hi == 0xF: return 2, 'push.w %s' % reg
            if op == 0x6D and hi == 0x7: return 2, 'pop.w %s' % reg
            m, n = ('@-%s' % rm) if store else ('@%s+' % rm), 2
        elif op in (0x6E, 0x6F): m, n = '@(%d,%s)' % (s16(w(2)), rm), 4
        else: m, n = '@%s' % rm, 2
        return n, ('mov.%s %s,%s' % (sz, reg, m)) if store else ('mov.%s %s,%s' % (sz, m, reg))
    if op in (0x6A, 0x6B):
        sz = 'w' if op & 1 else 'b'; reg = (r16 if op & 1 else r8)(lo); store = hi & 8
        if hi & 7 == 2: m, n = '@0x%06x' % (l(2) & 0xFFFFFF), 6
        else: m, n = '@0x%06x' % abs16(w(2)), 4
        return n, ('mov.%s %s,%s' % (sz, reg, m)) if store else ('mov.%s %s,%s' % (sz, m, reg))
    if op == 0x78:
        w2 = w(2); disp = l(4) & 0xFFFFFF
        if disp & 0x800000: disp -= 0x1000000
        sz = 'w' if (w2 >> 8) & 1 else 'b'; reg = (r16 if sz == 'w' else r8)(w2 & 15)
        m = '@(%d,%s)' % (disp, r32(hi))
        return 8, ('mov.%s %s,%s' % (sz, reg, m)) if w2 & 0x80 else ('mov.%s %s,%s' % (sz, m, reg))
    if op == 0x79:
        n = ['mov.w', 'add.w', 'cmp.w', 'sub.w', 'or.w', 'xor.w', 'and.w'][hi] if hi < 7 else '?'
        return 4, '%s #0x%04x,%s' % (n, w(2), r16(lo))
    if op == 0x7A:
        n = ['mov.l', 'add.l', 'cmp.l', 'sub.l', 'or.l', 'xor.l', 'and.l'][hi] if hi < 7 else '?'
        return 6, '%s #0x%08x,%s' % (n, l(2), r32(lo))
    if op == 0x7B: return 4, 'eepmov.%s' % ('b' if b2 == 0x5C else 'w')
    if 0x7C <= op <= 0x7F:
        m = ('@0x%06x' % (0xFFFF00 | b2)) if op & 2 else '@%s' % r32(hi)
        o2, c2 = d[pc + 2], d[pc + 3]
        n, arg = bitname(o2, c2)
        return 4, '%s %s,%s' % (n, arg, m)
    names = {8: 'add.b', 9: 'addx', 0xA: 'cmp.b', 0xB: 'subx', 0xC: 'or.b', 0xD: 'xor.b', 0xE: 'and.b', 0xF: 'mov.b'}
    if op >> 4 in names: return 2, '%s #0x%02x,%s' % (names[op >> 4], b2, r8(op & 15))
    return 2, '.word 0x%04x' % w(0)


def main():
    a = sys.argv[1:]
    swap = '--swap' in a
    a = [x for x in a if x != '--swap']
    d = bytearray(open(a[0], 'rb').read())
    if swap:
        for i in range(0, len(d) - 1, 2): d[i], d[i + 1] = d[i + 1], d[i]
    d += b'\0' * 16
    pc, n = int(a[1], 16), int(a[2])
    for _ in range(n):
        ln, text = dis(d, pc)
        print('%06x: %-24s %s' % (pc, d[pc:pc + ln].hex(' '), text))
        pc += ln


if __name__ == '__main__':
    main()
