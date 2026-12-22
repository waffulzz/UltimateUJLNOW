/* Hitachi H8/300H interpreter (advanced mode, 24-bit addresses) for System 12's sound/I-O sub-CPU, an H8/3002.
   On-chip: 512 bytes of RAM, the interrupt controller, the 16-bit timer unit (ITU, 5 channels), SCI status and the
   A/D converter, as far as the sound program uses them. Everything off-chip goes to h8_bus_* (board.c). */
#include "h8.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t g_h8_pc;
static uint32_t er[8];
static uint8_t ccr;
static uint64_t states;          /* clock states run since reset */
static int sleeping;
static uint8_t iram[512];        /* 0xFFFD10-0xFFFF0F */
static uint8_t ioreg[0xE4];      /* 0xFFFF1C-0xFFFFFF */
static int trace, trace_n; /* UJL_H8_TRACE=frame: trace 4000 instructions from that frame */

enum { C = 1, V = 2, Z = 4, N = 8, U = 16, H = 32, UI = 64, I = 128 };

/* ---- on-chip I/O ---- */
#define IO(a) ioreg[(a) - 0xFFFF1C]
enum { SYSCR = 0xFFFFF2, ISCR = 0xFFFFF4, IER = 0xFFFFF5, ISR = 0xFFFFF6, IPRA = 0xFFFFF8, IPRB = 0xFFFFF9,
       TSTR = 0xFFFF60, ADCSR = 0xFFFFE8 };
static const uint32_t itu_base[5] = {0xFFFF64, 0xFFFF6E, 0xFFFF78, 0xFFFF82, 0xFFFF92};
static uint32_t itu_frac[5];     /* prescaler remainder in states */

static uint8_t io_read(uint32_t a) {
    if (a >= 0xFFFFB0 && a <= 0xFFFFBD) {   /* SCI0/1 */
        int r = (int)(a - 0xFFFFB0) % 8;
        if (r == 4) return (uint8_t)(IO(a) | 0x84); /* SSR: TDRE and TEND always set, nothing received */
        if (r == 5) return 0;
    }
    if (a == ADCSR) return (uint8_t)(IO(a) | 0x80);  /* conversions complete at once */
    if (a >= 0xFFFFE0 && a <= 0xFFFFE7) return (a & 1) ? 0 : 0x80; /* analog inputs at mid-scale */
    uint8_t v;
    if (h8_bus_port_read(a, &v)) return v;
    return IO(a);
}

static void io_write(uint32_t a, uint8_t v) {
    for (int c = 0; c < 5; c++)
        if (a == itu_base[c] + 3) { IO(a) &= v; return; } /* TSR: flags clear by writing 0 */
    if (a == ISR) { IO(a) &= v; return; }
    if (h8_bus_port_write(a, v)) return;
    IO(a) = v;
}

/* ---- memory ---- */
static uint8_t rd8(uint32_t a) {
    a &= 0xFFFFFF;
    if (a >= 0xFFFD10 && a < 0xFFFF10) return iram[a - 0xFFFD10];
    if (a >= 0xFFFF1C) return io_read(a);
    return h8_bus_read8(a);
}
static uint16_t rd16(uint32_t a) {
    a &= 0xFFFFFE;
    if (a < 0xFFFD10) return h8_bus_read16(a);
    return (uint16_t)(rd8(a) << 8 | rd8(a + 1));
}
static uint32_t rd32(uint32_t a) { return (uint32_t)rd16(a) << 16 | rd16(a + 2); }
static void wr8(uint32_t a, uint8_t v) {
    a &= 0xFFFFFF;
    if (a >= 0xFFFD10 && a < 0xFFFF10) { iram[a - 0xFFFD10] = v; return; }
    if (a >= 0xFFFF1C) { io_write(a, v); return; }
    h8_bus_write8(a, v);
}
static void wr16(uint32_t a, uint16_t v) {
    a &= 0xFFFFFE;
    if (a < 0xFFFD10) { h8_bus_write16(a, v); return; }
    wr8(a, (uint8_t)(v >> 8)); wr8(a + 1, (uint8_t)v);
}
static void wr32(uint32_t a, uint32_t v) { wr16(a, (uint16_t)(v >> 16)); wr16(a + 2, (uint16_t)v); }

/* ---- registers ---- */
static inline uint8_t  r8(int n)  { return n < 8 ? (uint8_t)(er[n] >> 8) : (uint8_t)er[n - 8]; }
static inline void     w8(int n, uint8_t v) { if (n < 8) er[n] = (er[n] & 0xFFFF00FFu) | (uint32_t)v << 8; else er[n - 8] = (er[n - 8] & 0xFFFFFF00u) | v; }
static inline uint16_t r16(int n) { return n < 8 ? (uint16_t)er[n] : (uint16_t)(er[n - 8] >> 16); }
static inline void     w16(int n, uint16_t v) { if (n < 8) er[n] = (er[n] & 0xFFFF0000u) | v; else er[n - 8] = (er[n - 8] & 0xFFFFu) | (uint32_t)v << 16; }

static uint16_t fetch(void) { uint16_t w = rd16(g_h8_pc); g_h8_pc = (g_h8_pc + 2) & 0xFFFFFF; states += 2; return w; }
static uint32_t fetch32(void) { uint32_t hi = fetch(); return hi << 16 | fetch(); }

/* ---- flags ---- */
static inline void setf(int f, int on) { if (on) ccr |= (uint8_t)f; else ccr &= (uint8_t)~f; }
static inline uint32_t msb(int bits) { return 1u << (bits - 1); }
static inline uint32_t mask(int bits) { return bits == 32 ? 0xFFFFFFFFu : (1u << bits) - 1; }
static void nz(uint32_t v, int bits) { v &= mask(bits); setf(N, (v & msb(bits)) != 0); setf(Z, v == 0); }
static void logic(uint32_t v, int bits) { nz(v, bits); setf(V, 0); }
static uint32_t add(uint32_t a, uint32_t b, int bits, int cin, int keepz) {
    uint64_t r64 = (uint64_t)(a & mask(bits)) + (b & mask(bits)) + (uint32_t)cin;
    uint32_t r = (uint32_t)r64 & mask(bits);
    setf(H, ((a ^ b ^ r) >> (bits - 4)) & 1);
    setf(N, (r & msb(bits)) != 0);
    if (!keepz || r) setf(Z, r == 0);
    setf(V, (((a ^ r) & (b ^ r)) & msb(bits)) != 0);
    setf(C, (r64 >> bits) & 1);
    return r;
}
static uint32_t sub(uint32_t a, uint32_t b, int bits, int cin, int keepz) {
    a &= mask(bits); b &= mask(bits);
    uint64_t r64 = (uint64_t)a - b - (uint32_t)cin;
    uint32_t r = (uint32_t)r64 & mask(bits);
    setf(H, ((a ^ b ^ r) >> (bits - 4)) & 1);
    setf(N, (r & msb(bits)) != 0);
    if (!keepz || r) setf(Z, r == 0);
    setf(V, (((a ^ b) & (a ^ r)) & msb(bits)) != 0);
    setf(C, (r64 >> 63) & 1);
    return r;
}
static uint32_t incdec(uint32_t a, int d, int bits) {
    uint32_t r = (a + (uint32_t)d) & mask(bits);
    nz(r, bits);
    setf(V, d > 0 ? r == msb(bits) && (a & mask(bits)) == msb(bits) - 1 : (a & mask(bits)) == msb(bits) && r == msb(bits) - 1);
    if (d == 2) setf(V, (a & mask(bits)) >= msb(bits) - 2 && (a & mask(bits)) < msb(bits));
    if (d == -2) setf(V, (a & mask(bits)) >= msb(bits) && (a & mask(bits)) < msb(bits) + 2);
    return r;
}
static int cond(int c) {
    int f_c = ccr & C ? 1 : 0, f_z = ccr & Z ? 1 : 0, f_n = ccr & N ? 1 : 0, f_v = ccr & V ? 1 : 0;
    switch (c & 15) {
    case 0: return 1;            case 1: return 0;
    case 2: return !(f_c | f_z); case 3: return f_c | f_z;
    case 4: return !f_c;         case 5: return f_c;
    case 6: return !f_z;         case 7: return f_z;
    case 8: return !f_v;         case 9: return f_v;
    case 10: return !f_n;        case 11: return f_n;
    case 12: return f_n == f_v;  case 13: return f_n != f_v;
    case 14: return !f_z && f_n == f_v;
    default: return f_z || f_n != f_v;
    }
}

static uint32_t sp_push32(uint32_t v) { er[7] -= 4; wr32(er[7], v); return v; }
static uint32_t sp_pop32(void) { uint32_t v = rd32(er[7]); er[7] += 4; return v; }

static void exception(int vec) {
    sp_push32((uint32_t)ccr << 24 | g_h8_pc);
    ccr |= I;
    if (!(IO(SYSCR) & 8)) ccr |= UI;
    g_h8_pc = rd32((uint32_t)vec * 4) & 0xFFFFFF;
    states += 16;
    sleeping = 0;
}

/* ---- shifts ---- */
static uint32_t shift(int op, int variant, uint32_t v, int bits) {
    uint32_t m = mask(bits), sb = msb(bits), r;
    v &= m;
    int cin = ccr & C ? 1 : 0;
    switch (op * 2 + variant) {
    case 0: r = (v << 1) & m; setf(C, (v & sb) != 0); setf(V, 0); break;                              /* SHLL */
    case 1: r = (v << 1) & m; setf(C, (v & sb) != 0); setf(V, ((v ^ r) & sb) != 0); break;            /* SHAL */
    case 2: r = v >> 1; setf(C, v & 1); setf(V, 0); break;                                             /* SHLR */
    case 3: r = (v >> 1) | (v & sb); setf(C, v & 1); setf(V, 0); break;                               /* SHAR */
    case 4: r = ((v << 1) | (uint32_t)cin) & m; setf(C, (v & sb) != 0); setf(V, 0); break;           /* ROTXL */
    case 5: r = ((v << 1) | (v & sb ? 1 : 0)) & m; setf(C, (v & sb) != 0); setf(V, 0); break;         /* ROTL */
    case 6: r = (v >> 1) | (cin ? sb : 0); setf(C, v & 1); setf(V, 0); break;                         /* ROTXR */
    default: r = (v >> 1) | (v & 1 ? sb : 0); setf(C, v & 1); setf(V, 0); break;                      /* ROTR */
    }
    nz(r, bits);
    return r;
}

/* ---- bit operations on a byte; returns 1 if the byte changed (store needed) ---- */
static int bitop(int op, int imm_or_reg, uint8_t *b) {
    int inv = (imm_or_reg & 0x80) != 0, bit = (imm_or_reg >> 4) & 7;
    int cur = (*b >> bit) & 1, cf = ccr & C ? 1 : 0;
    switch (op) {
    case 0x60: case 0x70: *b |= (uint8_t)(1 << bit); return 1;            /* BSET */
    case 0x61: case 0x71: *b ^= (uint8_t)(1 << bit); return 1;            /* BNOT */
    case 0x62: case 0x72: *b &= (uint8_t)~(1 << bit); return 1;           /* BCLR */
    case 0x63: case 0x73: setf(Z, !cur); return 0;                        /* BTST */
    case 0x67: { int v = inv ? !cf : cf; *b = (uint8_t)((*b & ~(1 << bit)) | (v << bit)); return 1; } /* BST/BIST */
    case 0x74: setf(C, cf | (inv ? !cur : cur)); return 0;                /* BOR/BIOR */
    case 0x75: setf(C, cf ^ (inv ? !cur : cur)); return 0;                /* BXOR/BIXOR */
    case 0x76: setf(C, cf & (inv ? !cur : cur)); return 0;                /* BAND/BIAND */
    case 0x77: setf(C, inv ? !cur : cur); return 0;                       /* BLD/BILD */
    }
    return 0;
}
/* register-number forms (60-63) take the bit from a register */
static int bit_arg(int op, int b2) {
    if (op >= 0x60 && op <= 0x63) return (r8(b2 >> 4) & 7) << 4;
    return b2 & 0xF0;
}

static void illegal(uint16_t w) {
    static int n;
    if (n++ < 20) fprintf(stderr, "h8: illegal or unimplemented opcode %04x at %06x\n", w, (g_h8_pc - 2) & 0xFFFFFF);
}

/* memory operand of MOV for the 68-6F/78 and 01 00 prefixed forms: returns address, applies pre/post inc/dec */
static void step(void) {
    uint32_t pc0 = g_h8_pc;
    uint16_t w = fetch();
    int op = w >> 8, b2 = w & 0xFF, hi = b2 >> 4, lo = b2 & 15;
    if (trace > 0 && states >= (uint64_t)trace * 282000ull && trace_n < 4000 && ++trace_n) fprintf(stderr, "h8 %06x: %04x er0=%08x er1=%08x er7=%08x ccr=%02x\n", pc0, w, er[0], er[1], er[7], ccr);
    switch (op) {
    case 0x00: break; /* NOP */
    case 0x01: {
        uint16_t w2 = fetch();
        if (b2 == 0x80) { sleeping = 1; break; }   /* SLEEP (one word) */
    if (b2 == 0x00 || b2 == 0x40) {   /* MOV.L / LDC,STC CCR with memory */
            int o2 = w2 >> 8, c2 = w2 & 0xFF, store = (c2 & 0x80) != 0, rn = c2 & 7, rm = (c2 >> 4) & 7;
            uint32_t a = 0;
            int sz = b2 == 0x00 ? 4 : 2;
            switch (o2) {
            case 0x69: a = er[rm]; break;
            case 0x6B: a = (c2 & 0x20) ? fetch32() & 0xFFFFFF : (uint32_t)(int32_t)(int16_t)fetch(); rn = c2 & 7; break;
            case 0x6D: if (store) { er[rm] -= (uint32_t)sz; a = er[rm]; } else { a = er[rm]; er[rm] += (uint32_t)sz; } break;
            case 0x6F: a = er[rm] + (uint32_t)(int32_t)(int16_t)fetch(); break;
            case 0x78: { uint16_t w3 = fetch(); uint32_t d = fetch32(); a = er[rm] + (uint32_t)((int32_t)(d << 8) >> 8); store = (w3 & 0x80) != 0; rn = w3 & 7; break; }
            default: illegal(w2); return;
            }
            if (b2 == 0x00) {
                if (store) { wr32(a, er[rn]); logic(er[rn], 32); }
                else { er[rn] = rd32(a); logic(er[rn], 32); }
            } else {
                if (store) wr16(a, ccr); else ccr = (uint8_t)rd16(a);
            }
            states += 4;
        } else if (b2 == 0xC0) {            /* MULXS */
            int rs = (w2 >> 4) & 15, rd = w2 & 15;
            if ((w2 >> 8) == 0x50) { int32_t r = (int8_t)r8(rs) * (int8_t)(uint8_t)r16(rd); w16(rd, (uint16_t)r); nz((uint32_t)r, 16); }
            else { int32_t r = (int16_t)r16(rs) * (int16_t)(uint16_t)er[rd & 7]; er[rd & 7] = (uint32_t)r; nz((uint32_t)r, 32); }
            states += 20;
        } else if (b2 == 0xD0) {          /* DIVXS */
            int rs = (w2 >> 4) & 15, rd = w2 & 15;
            if ((w2 >> 8) == 0x51) {
                int8_t d = (int8_t)r8(rs); int16_t n = (int16_t)r16(rd);
                setf(Z, d == 0);
                if (d) { int q = n / d, r = n % d; w16(rd, (uint16_t)((uint8_t)r << 8 | (uint8_t)q)); setf(N, q < 0); }
            } else {
                int16_t d = (int16_t)r16(rs); int32_t n = (int32_t)er[rd & 7];
                setf(Z, d == 0);
                if (d) { int32_t q = n / d, r = n % d; er[rd & 7] = (uint32_t)(uint16_t)r << 16 | (uint16_t)q; setf(N, q < 0); }
            }
            states += 20;
        } else if (b2 == 0xF0) {          /* OR.L / XOR.L / AND.L ERs,ERd */
            int rs = (w2 >> 4) & 7, rd = w2 & 7;
            if ((w2 >> 8) == 0x64) er[rd] |= er[rs];
            else if ((w2 >> 8) == 0x65) er[rd] ^= er[rs];
            else if ((w2 >> 8) == 0x66) er[rd] &= er[rs];
            else { illegal(w2); return; }
            logic(er[rd], 32);
        } else illegal(w);
        break;
    }
    case 0x02: w8(lo, ccr); break;                    /* STC CCR,Rd */
    case 0x03: ccr = r8(lo); break;                   /* LDC Rs,CCR */
    case 0x04: ccr |= (uint8_t)b2; break;             /* ORC */
    case 0x05: ccr ^= (uint8_t)b2; break;             /* XORC */
    case 0x06: ccr &= (uint8_t)b2; break;             /* ANDC */
    case 0x07: ccr = (uint8_t)b2; break;              /* LDC #imm */
    case 0x08: w8(lo, (uint8_t)add(r8(lo), r8(hi), 8, 0, 0)); break;
    case 0x09: w16(lo, (uint16_t)add(r16(lo), r16(hi), 16, 0, 0)); break;
    case 0x0A:
        if (hi & 8) er[lo & 7] = add(er[lo & 7], er[hi & 7], 32, 0, 0);
        else w8(lo, (uint8_t)incdec(r8(lo), 1, 8));
        break;
    case 0x0B:
        switch (hi) {
        case 0x0: er[lo & 7] += 1; break;
        case 0x8: er[lo & 7] += 2; break;
        case 0x9: er[lo & 7] += 4; break;
        case 0x5: w16(lo, (uint16_t)incdec(r16(lo), 1, 16)); break;
        case 0xD: w16(lo, (uint16_t)incdec(r16(lo), 2, 16)); break;
        case 0x7: er[lo & 7] = incdec(er[lo & 7], 1, 32); break;
        case 0xF: er[lo & 7] = incdec(er[lo & 7], 2, 32); break;
        default: illegal(w);
        }
        break;
    case 0x0C: w8(lo, r8(hi)); logic(r8(lo), 8); break;
    case 0x0D: w16(lo, r16(hi)); logic(r16(lo), 16); break;
    case 0x0E: w8(lo, (uint8_t)add(r8(lo), r8(hi), 8, ccr & C, 1)); break;
    case 0x0F:
        if (hi & 8) { er[lo & 7] = er[hi & 7]; logic(er[lo & 7], 32); }
        else {   /* DAA */
            uint8_t v = r8(lo); int c = ccr & C, hc = ccr & H, adj = 0;
            if (c || v > 0x99) { adj |= 0x60; c = 1; }
            if (hc || (v & 15) > 9) adj |= 0x06;
            v = (uint8_t)(v + adj); w8(lo, v); nz(v, 8); setf(C, c);
        }
        break;
    case 0x10: case 0x11: case 0x12: case 0x13: {
        int variant = (hi & 8) ? 1 : 0, sz = hi & 7;
        int kind = op - 0x10;
        if (sz == 0) w8(lo, (uint8_t)shift(kind, variant, r8(lo), 8));
        else if (sz == 1) w16(lo, (uint16_t)shift(kind, variant, r16(lo), 16));
        else if (sz == 3) er[lo & 7] = shift(kind, variant, er[lo & 7], 32);
        else illegal(w);
        break;
    }
    case 0x14: w8(lo, r8(lo) | r8(hi)); logic(r8(lo), 8); break;
    case 0x15: w8(lo, r8(lo) ^ r8(hi)); logic(r8(lo), 8); break;
    case 0x16: w8(lo, r8(lo) & r8(hi)); logic(r8(lo), 8); break;
    case 0x17:
        switch (hi) {
        case 0x0: w8(lo, (uint8_t)~r8(lo)); logic(r8(lo), 8); break;
        case 0x1: w16(lo, (uint16_t)~r16(lo)); logic(r16(lo), 16); break;
        case 0x3: er[lo & 7] = ~er[lo & 7]; logic(er[lo & 7], 32); break;
        case 0x5: w16(lo, r16(lo) & 0xFF); logic(r16(lo), 16); break;
        case 0x7: er[lo & 7] &= 0xFFFF; logic(er[lo & 7], 32); break;
        case 0x8: w8(lo, (uint8_t)sub(0, r8(lo), 8, 0, 0)); break;
        case 0x9: w16(lo, (uint16_t)sub(0, r16(lo), 16, 0, 0)); break;
        case 0xB: er[lo & 7] = sub(0, er[lo & 7], 32, 0, 0); break;
        case 0xD: w16(lo, (uint16_t)(int16_t)(int8_t)r16(lo)); logic(r16(lo), 16); break;
        case 0xF: er[lo & 7] = (uint32_t)(int32_t)(int16_t)er[lo & 7]; logic(er[lo & 7], 32); break;
        default: illegal(w);
        }
        break;
    case 0x18: w8(lo, (uint8_t)sub(r8(lo), r8(hi), 8, 0, 0)); break;
    case 0x19: w16(lo, (uint16_t)sub(r16(lo), r16(hi), 16, 0, 0)); break;
    case 0x1A:
        if (hi & 8) er[lo & 7] = sub(er[lo & 7], er[hi & 7], 32, 0, 0);
        else w8(lo, (uint8_t)incdec(r8(lo), -1, 8));
        break;
    case 0x1B:
        switch (hi) {
        case 0x0: er[lo & 7] -= 1; break;
        case 0x8: er[lo & 7] -= 2; break;
        case 0x9: er[lo & 7] -= 4; break;
        case 0x5: w16(lo, (uint16_t)incdec(r16(lo), -1, 16)); break;
        case 0xD: w16(lo, (uint16_t)incdec(r16(lo), -2, 16)); break;
        case 0x7: er[lo & 7] = incdec(er[lo & 7], -1, 32); break;
        case 0xF: er[lo & 7] = incdec(er[lo & 7], -2, 32); break;
        default: illegal(w);
        }
        break;
    case 0x1C: sub(r8(lo), r8(hi), 8, 0, 0); break;
    case 0x1D: sub(r16(lo), r16(hi), 16, 0, 0); break;
    case 0x1E: w8(lo, (uint8_t)sub(r8(lo), r8(hi), 8, ccr & C, 1)); break;
    case 0x1F:
        if (hi & 8) sub(er[lo & 7], er[hi & 7], 32, 0, 0);
        else {   /* DAS */
            uint8_t v = r8(lo); int adj = 0;
            if (ccr & C) adj |= 0x60;
            if (ccr & H) adj |= 0x06;
            v = (uint8_t)(v - adj); w8(lo, v); nz(v, 8);
        }
        break;
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
    case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D: case 0x2E: case 0x2F:
        w8(op & 15, rd8(0xFFFF00u | (uint32_t)b2)); logic(r8(op & 15), 8); states += 2; break;
    case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
    case 0x38: case 0x39: case 0x3A: case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F:
        wr8(0xFFFF00u | (uint32_t)b2, r8(op & 15)); logic(r8(op & 15), 8); states += 2; break;
    case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
    case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F:
        if (cond(op)) g_h8_pc = (g_h8_pc + (uint32_t)(int32_t)(int8_t)b2) & 0xFFFFFF;
        break;
    case 0x50: w16(lo, (uint16_t)((uint8_t)r16(lo) * r8(hi))); states += 12; break;            /* MULXU.B */
    case 0x51: {                                                                                  /* DIVXU.B */
        uint8_t d = r8(hi); uint16_t n = r16(lo);
        setf(Z, d == 0); setf(N, (d & 0x80) != 0);
        if (d) w16(lo, (uint16_t)((n % d) << 8 | (uint8_t)(n / d)));
        states += 12; break;
    }
    case 0x52: er[lo & 7] = (uint32_t)(uint16_t)er[lo & 7] * r16(hi); states += 20; break;     /* MULXU.W */
    case 0x53: {                                                                                  /* DIVXU.W */
        uint16_t d = r16(hi); uint32_t n = er[lo & 7];
        setf(Z, d == 0); setf(N, (d & 0x8000) != 0);
        if (d) er[lo & 7] = (n % d) << 16 | (uint16_t)(n / d);
        states += 20; break;
    }
    case 0x54: g_h8_pc = sp_pop32() & 0xFFFFFF; states += 6; break;                             /* RTS */
    case 0x55: sp_push32(g_h8_pc); g_h8_pc = (g_h8_pc + (uint32_t)(int32_t)(int8_t)b2) & 0xFFFFFF; states += 4; break;
    case 0x56: { uint32_t v = sp_pop32(); ccr = (uint8_t)(v >> 24); g_h8_pc = v & 0xFFFFFF; states += 6; break; } /* RTE */
    case 0x57: exception(8 + ((b2 >> 4) & 3)); break;                                            /* TRAPA */
    case 0x58: { int16_t d = (int16_t)fetch(); if (cond(hi)) g_h8_pc = (g_h8_pc + (uint32_t)(int32_t)d) & 0xFFFFFF; break; }
    case 0x59: g_h8_pc = er[hi & 7] & 0xFFFFFF; break;
    case 0x5A: g_h8_pc = ((uint32_t)b2 << 16 | fetch()) & 0xFFFFFF; break;
    case 0x5B: g_h8_pc = rd32(b2) & 0xFFFFFF; break;
    case 0x5C: { int16_t d = (int16_t)fetch(); sp_push32(g_h8_pc); g_h8_pc = (g_h8_pc + (uint32_t)(int32_t)d) & 0xFFFFFF; states += 4; break; }
    case 0x5D: sp_push32(g_h8_pc); g_h8_pc = er[hi & 7] & 0xFFFFFF; states += 4; break;
    case 0x5E: { uint32_t t = ((uint32_t)b2 << 16 | fetch()) & 0xFFFFFF; sp_push32(g_h8_pc); g_h8_pc = t; states += 4; break; }
    case 0x5F: { uint32_t t = rd32(b2) & 0xFFFFFF; sp_push32(g_h8_pc); g_h8_pc = t; states += 4; break; }
    case 0x60: case 0x61: case 0x62: case 0x63: case 0x70: case 0x71: case 0x72: case 0x73:
    case 0x67: case 0x74: case 0x75: case 0x76: case 0x77: {
        uint8_t b = r8(lo);
        if (bitop(op, bit_arg(op, b2), &b)) w8(lo, b);
        break;
    }
    case 0x64: w16(lo, r16(lo) | r16(hi)); logic(r16(lo), 16); break;
    case 0x65: w16(lo, r16(lo) ^ r16(hi)); logic(r16(lo), 16); break;
    case 0x66: w16(lo, r16(lo) & r16(hi)); logic(r16(lo), 16); break;
    case 0x68: case 0x69: case 0x6C: case 0x6D: case 0x6E: case 0x6F: {
        int word = op & 1, store = (hi & 8) != 0, rm = hi & 7, rn = lo;
        uint32_t a;
        if (op == 0x6C || op == 0x6D) {
            int sz = word ? 2 : 1;
            if (store) { er[rm] -= (uint32_t)sz; a = er[rm]; } else { a = er[rm]; er[rm] += (uint32_t)sz; }
        } else if (op == 0x6E || op == 0x6F) a = er[rm] + (uint32_t)(int32_t)(int16_t)fetch();
        else a = er[rm];
        if (word) { if (store) wr16(a, r16(rn)); else w16(rn, rd16(a)); logic(r16(rn), 16); }
        else { if (store) wr8(a, r8(rn)); else w8(rn, rd8(a)); logic(r8(rn), 8); }
        states += 2;
        break;
    }
    case 0x6A: case 0x6B: {
        int word = op & 1, store = (hi & 8) != 0, rn = lo;
        uint32_t a;
        if ((hi & 7) == 0) a = (uint32_t)(int32_t)(int16_t)fetch() & 0xFFFFFF;
        else if ((hi & 7) == 2) a = fetch32() & 0xFFFFFF;
        else { illegal(w); break; }
        if (word) { if (store) wr16(a, r16(rn)); else w16(rn, rd16(a)); logic(r16(rn), 16); }
        else { if (store) wr8(a, r8(rn)); else w8(rn, rd8(a)); logic(r8(rn), 8); }
        states += 2;
        break;
    }
    case 0x78: {
        uint16_t w2 = fetch(); uint32_t d = fetch32();
        int word = (w2 >> 8) & 1, store = (w2 & 0x80) != 0, rn = w2 & 15;
        uint32_t a = er[hi & 7] + (uint32_t)((int32_t)(d << 8) >> 8);
        if (word) { if (store) wr16(a, r16(rn)); else w16(rn, rd16(a)); logic(r16(rn), 16); }
        else { if (store) wr8(a, r8(rn)); else w8(rn, rd8(a)); logic(r8(rn), 8); }
        states += 2;
        break;
    }
    case 0x79: {
        uint16_t imm = fetch();
        switch (hi) {
        case 0: w16(lo, imm); logic(imm, 16); break;
        case 1: w16(lo, (uint16_t)add(r16(lo), imm, 16, 0, 0)); break;
        case 2: sub(r16(lo), imm, 16, 0, 0); break;
        case 3: w16(lo, (uint16_t)sub(r16(lo), imm, 16, 0, 0)); break;
        case 4: w16(lo, r16(lo) | imm); logic(r16(lo), 16); break;
        case 5: w16(lo, r16(lo) ^ imm); logic(r16(lo), 16); break;
        case 6: w16(lo, r16(lo) & imm); logic(r16(lo), 16); break;
        default: illegal(w);
        }
        break;
    }
    case 0x7A: {
        uint32_t imm = fetch32(); int rd = lo & 7;
        switch (hi) {
        case 0: er[rd] = imm; logic(imm, 32); break;
        case 1: er[rd] = add(er[rd], imm, 32, 0, 0); break;
        case 2: sub(er[rd], imm, 32, 0, 0); break;
        case 3: er[rd] = sub(er[rd], imm, 32, 0, 0); break;
        case 4: er[rd] |= imm; logic(er[rd], 32); break;
        case 5: er[rd] ^= imm; logic(er[rd], 32); break;
        case 6: er[rd] &= imm; logic(er[rd], 32); break;
        default: illegal(w);
        }
        break;
    }
    case 0x7B: {   /* EEPMOV.B (7B5C 598F) / EEPMOV.W (7BD4 598F) */
        fetch();
        if (b2 == 0x5C) { while (r8(12)) { wr8(er[6], rd8(er[5])); er[5]++; er[6]++; w8(12, (uint8_t)(r8(12) - 1)); states += 4; } }
        else { while (r16(4)) { wr8(er[6], rd8(er[5])); er[5]++; er[6]++; w16(4, (uint16_t)(r16(4) - 1)); states += 4; } }
        break;
    }
    case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
        uint32_t a = (op & 2) ? 0xFFFF00u | (uint32_t)b2 : er[hi & 7];
        uint16_t w2 = fetch();
        int o2 = w2 >> 8, c2 = w2 & 0xFF;
        uint8_t b = rd8(a);
        if (bitop(o2, bit_arg(o2, c2), &b)) wr8(a, b);
        states += 4;
        break;
    }
    default: {
        uint8_t imm = (uint8_t)b2; int rd = op & 15;
        switch (op >> 4) {
        case 0x8: w8(rd, (uint8_t)add(r8(rd), imm, 8, 0, 0)); break;
        case 0x9: w8(rd, (uint8_t)add(r8(rd), imm, 8, ccr & C, 1)); break;
        case 0xA: sub(r8(rd), imm, 8, 0, 0); break;
        case 0xB: w8(rd, (uint8_t)sub(r8(rd), imm, 8, ccr & C, 1)); break;
        case 0xC: w8(rd, r8(rd) | imm); logic(r8(rd), 8); break;
        case 0xD: w8(rd, r8(rd) ^ imm); logic(r8(rd), 8); break;
        case 0xE: w8(rd, r8(rd) & imm); logic(r8(rd), 8); break;
        case 0xF: w8(rd, imm); logic(imm, 8); break;
        default: illegal(w);
        }
    }
    }
}

/* ---- interrupts ---- */
/* returns the highest-priority pending, unmasked vector, or -1 */
static int pending_vector(void) {
    static const struct { int vec; uint32_t reg; uint8_t bit; } prio[] = {
        {12, IPRA, 0x80}, {13, IPRA, 0x40}, {14, IPRA, 0x20}, {15, IPRA, 0x20}, {16, IPRA, 0x10}, {17, IPRA, 0x10},
    };
    int ue = (IO(SYSCR) & 8) != 0;
    int best = -1, best_p = -1;
    /* external IRQ0-5 */
    uint8_t irq = (uint8_t)(IO(ISR) & IO(IER) & 0x3F);
    for (int i = 0; i < 6; i++)
        if (irq & (1 << i)) {
            int p = (IO(prio[i].reg) & prio[i].bit) ? 1 : 0;
            if (p > best_p) { best_p = p; best = prio[i].vec; }
        }
    /* ITU channels: IMIA, IMIB, OVI at 24 + 4c */
    for (int c = 0; c < 5; c++) {
        uint8_t tsr = IO(itu_base[c] + 3), tier = IO(itu_base[c] + 2);
        uint8_t f = (uint8_t)(tsr & tier & 7);
        if (!f) continue;
        int bitp = c < 3 ? (IO(IPRA) >> (2 - c)) & 1 : (IO(IPRB) >> (7 - (c - 3))) & 1;
        int vec = 24 + 4 * c + (f & 1 ? 0 : f & 2 ? 1 : 2);
        if (bitp > best_p) { best_p = bitp; best = vec; }
    }
    if (best < 0) return -1;
    if (ue) return (ccr & I) ? -1 : best;
    if (!(ccr & I)) return best;
    if (best_p == 1 && !(ccr & UI)) return best;
    return -1;
}

static void itu_advance(uint32_t n) {
    uint8_t tstr = IO(TSTR);
    for (int c = 0; c < 5; c++) {
        if (!(tstr & (1 << c))) continue;
        uint32_t b = itu_base[c];
        int psc = IO(b) & 7;
        if (psc > 3) continue; /* external clock */
        uint32_t div = 1u << psc;
        itu_frac[c] += n;
        uint32_t ticks = itu_frac[c] / div;
        itu_frac[c] %= div;
        if (!ticks) continue;
        uint32_t tcnt = (uint32_t)IO(b + 4) << 8 | IO(b + 5);
        uint32_t gra = (uint32_t)IO(b + 6) << 8 | IO(b + 7), grb = (uint32_t)IO(b + 8) << 8 | IO(b + 9);
        int cclr = (IO(b) >> 5) & 3;
        while (ticks) {
            /* distance to the next event */
            uint32_t to_ovf = 0x10000 - tcnt;
            uint32_t to_a = gra >= tcnt ? gra - tcnt + 0 : 0x10000 - tcnt + gra;
            uint32_t to_b = grb >= tcnt ? grb - tcnt + 0 : 0x10000 - tcnt + grb;
            if (to_a == 0) to_a = 0x10000;
            if (to_b == 0) to_b = 0x10000;
            uint32_t step_n = to_ovf;
            if (to_a < step_n) step_n = to_a;
            if (to_b < step_n) step_n = to_b;
            if (step_n > ticks) { tcnt += ticks; ticks = 0; break; }
            ticks -= step_n;
            tcnt += step_n;
            if (tcnt >= 0x10000) { tcnt -= 0x10000; IO(b + 3) |= 4; }
            if (tcnt == gra) { IO(b + 3) |= 1; if (cclr == 1) tcnt = 0; }
            if (tcnt == grb) { IO(b + 3) |= 2; if (cclr == 2) tcnt = 0; }
        }
        IO(b + 4) = (uint8_t)(tcnt >> 8); IO(b + 5) = (uint8_t)tcnt;
    }
}

void h8_irq(int line) {
    if (line < 0 || line > 5) return;
    IO(ISR) |= (uint8_t)(1 << line);
    sleeping = 0;
}

void h8_reset(void) {
    memset(er, 0, sizeof er);
    memset(iram, 0, sizeof iram);
    memset(ioreg, 0, sizeof ioreg);
    ccr = I;
    states = 0;
    sleeping = 0;
    IO(SYSCR) = 0x09;
    IO(0xFFFF61 + 0) = 0;
    for (int c = 0; c < 5; c++) { IO(itu_base[c] + 6) = 0xFF; IO(itu_base[c] + 7) = 0xFF; IO(itu_base[c] + 8) = 0xFF; IO(itu_base[c] + 9) = 0xFF; }
    g_h8_pc = rd32(0) & 0xFFFFFF;
    trace = getenv("UJL_H8_TRACE") ? atoi(getenv("UJL_H8_TRACE")) : 0;
}

uint64_t h8_states(void) { return states; }

void h8_run(uint64_t n) {
    uint64_t end = states + n;
    while (states < end) {
        int v = pending_vector();
        if (v >= 12 && v <= 17) IO(ISR) &= (uint8_t)~(1 << (v - 12)); /* IRQn flag clears on acceptance */
        if (v >= 0) exception(v);
        if (sleeping) {
            /* idle until the next timer event; advance in small steps so timers still fire */
            uint64_t s = end - states < 64 ? end - states : 64;
            states += s;
            itu_advance((uint32_t)s);
            continue;
        }
        uint64_t s0 = states;
        step();
        if (states == s0) states += 2;
        itu_advance((uint32_t)(states - s0));
    }
}
