#include "cpu.h"

#include <cmath>
#include <cstdio>
#include <iterator>

namespace cpu {

static inline uint32_t maskOf(int bits) { return bits == 32 ? 0xffffffffu : ((1u << bits) - 1); }
static inline uint32_t signOf(int bits) { return 1u << (bits - 1); }
static inline int32_t sx8(uint8_t v) { return (int8_t)v; }
static inline int32_t sx16(uint16_t v) { return (int16_t)v; }

std::string CPU::where() const {
    char b[64];
    snprintf(b, sizeof b, "%08X", startEip);
    return b;
}

void CPU::fault_(const char* msg) {
    if (!fault.empty()) return;
    char b[256];
    snprintf(b, sizeof b, "%s at %s (icount %llu)", msg, where().c_str(), (unsigned long long)icount);
    fault = b;
    if (log) log(fault);
}

CPU::ModRM CPU::decodeModRM() {
    ModRM m;
    uint8_t b = fetch8();
    m.mod = b >> 6;
    m.reg = (b >> 3) & 7;
    m.rm = b & 7;
    m.isReg = m.mod == 3;
    m.seg = DS;
    m.off = 0;
    if (m.isReg) return m;
    if (!ad32) {
        uint16_t off = 0;
        switch (m.rm) {
            case 0: off = bx() + si(); break;
            case 1: off = bx() + di(); break;
            case 2: off = bp() + si(); m.seg = SS; break;
            case 3: off = bp() + di(); m.seg = SS; break;
            case 4: off = si(); break;
            case 5: off = di(); break;
            case 6:
                if (m.mod == 0) off = fetch16();
                else { off = bp(); m.seg = SS; }
                break;
            case 7: off = bx(); break;
        }
        if (m.mod == 1) off += (uint16_t)sx8(fetch8());
        else if (m.mod == 2) off += fetch16();
        m.off = off;
    } else {
        uint32_t off = 0;
        if (m.rm == 4) {
            uint8_t sib = fetch8();
            int base = sib & 7, idx = (sib >> 3) & 7, sc = sib >> 6;
            if (base == 5 && m.mod == 0) off = fetch32();
            else {
                off = r[base];
                if (base == ESP || base == EBP) m.seg = SS;
            }
            if (idx != 4) off += r[idx] << sc;
        } else if (m.rm == 5 && m.mod == 0) {
            off = fetch32();
        } else {
            off = r[m.rm];
            if (m.rm == EBP) m.seg = SS;
        }
        if (m.mod == 1) off += (uint32_t)sx8(fetch8());
        else if (m.mod == 2) off += fetch32();
        m.off = off;
    }
    if (segov >= 0) m.seg = segov;
    return m;
}

uint8_t CPU::rm8(const ModRM& m) { return m.isReg ? reg8(m.rm) : mem.rb(ea(m)); }
uint16_t CPU::rm16(const ModRM& m) { return m.isReg ? (uint16_t)r[m.rm] : mem.rw(ea(m)); }
uint32_t CPU::rm32(const ModRM& m) { return m.isReg ? r[m.rm] : mem.rd(ea(m)); }
void CPU::wrm8(const ModRM& m, uint8_t v) { if (m.isReg) setreg8(m.rm, v); else mem.wb(ea(m), v); }
void CPU::wrm16(const ModRM& m, uint16_t v) { if (m.isReg) setw(m.rm, v); else mem.ww(ea(m), v); }
void CPU::wrm32(const ModRM& m, uint32_t v) { if (m.isReg) r[m.rm] = v; else mem.wd(ea(m), v); }

static inline bool parity(uint8_t v) {
    v ^= v >> 4; v ^= v >> 2; v ^= v >> 1;
    return !(v & 1);
}

void CPU::setSZP(uint32_t v, int bits) {
    flags &= ~(F_SF | F_ZF | F_PF);
    v &= maskOf(bits);
    if (v == 0) flags |= F_ZF;
    if (v & signOf(bits)) flags |= F_SF;
    if (parity((uint8_t)v)) flags |= F_PF;
}

bool CPU::cond(int cc) const {
    bool r_;
    switch (cc >> 1) {
        case 0: r_ = flags & F_OF; break;
        case 1: r_ = flags & F_CF; break;
        case 2: r_ = flags & F_ZF; break;
        case 3: r_ = (flags & F_CF) || (flags & F_ZF); break;
        case 4: r_ = flags & F_SF; break;
        case 5: r_ = flags & F_PF; break;
        case 6: r_ = !!(flags & F_SF) != !!(flags & F_OF); break;
        default: r_ = (flags & F_ZF) || (!!(flags & F_SF) != !!(flags & F_OF)); break;
    }
    return (cc & 1) ? !r_ : r_;
}

uint32_t CPU::alu(int op, uint32_t a, uint32_t b, int bits) {
    uint32_t mask = maskOf(bits), sign = signOf(bits);
    a &= mask; b &= mask;
    uint64_t res = 0;
    uint32_t cf = flags & F_CF ? 1 : 0;
    uint32_t f = flags & ~(F_CF | F_OF | F_AF);
    switch (op) {
        case 0:  // ADD
        case 2:  // ADC
            res = (uint64_t)a + b + (op == 2 ? cf : 0);
            if (res > mask) f |= F_CF;
            if ((a ^ (uint32_t)res) & (b ^ (uint32_t)res) & sign) f |= F_OF;
            if ((a ^ b ^ (uint32_t)res) & 0x10) f |= F_AF;
            break;
        case 3:  // SBB
        case 5:  // SUB
        case 7:  // CMP
        {
            uint64_t sub = (uint64_t)b + (op == 3 ? cf : 0);
            res = (uint64_t)a - sub;
            if ((uint64_t)a < sub) f |= F_CF;
            if ((a ^ b) & (a ^ (uint32_t)res) & sign) f |= F_OF;
            if ((a ^ b ^ (uint32_t)res) & 0x10) f |= F_AF;
            break;
        }
        case 1: res = a | b; break;
        case 4: res = a & b; break;
        case 6: res = a ^ b; break;
    }
    flags = f;
    uint32_t rv = (uint32_t)res & mask;
    setSZP(rv, bits);
    return rv;
}

uint32_t CPU::incdec(bool dec, uint32_t a, int bits) {
    uint32_t mask = maskOf(bits), sign = signOf(bits);
    a &= mask;
    uint32_t res = (dec ? a - 1 : a + 1) & mask;
    uint32_t f = flags & ~(F_OF | F_AF);
    if (!dec && res == sign) f |= F_OF;
    if (dec && a == sign) f |= F_OF;
    if ((a ^ res) & 0x10) f |= F_AF;
    flags = f;
    setSZP(res, bits);
    return res;
}

uint32_t CPU::shift(int op, uint32_t v, unsigned cnt, int bits) {
    uint32_t mask = maskOf(bits), sign = signOf(bits);
    v &= mask;
    cnt &= 31;
    if (cnt == 0) return v;
    uint32_t res = v;
    bool cf = flags & F_CF;
    switch (op) {
        case 0: {  // ROL
            unsigned c = cnt % bits;
            res = c ? ((v << c) | (v >> (bits - c))) & mask : v;
            cf = res & 1;
            flags = (flags & ~(F_CF | F_OF)) | (cf ? F_CF : 0);
            if (((res & sign) != 0) != cf) flags |= F_OF;
            return res;
        }
        case 1: {  // ROR
            unsigned c = cnt % bits;
            res = c ? ((v >> c) | (v << (bits - c))) & mask : v;
            cf = res & sign;
            flags = (flags & ~(F_CF | F_OF)) | (cf ? F_CF : 0);
            if (((res & sign) != 0) != ((res & (sign >> 1)) != 0)) flags |= F_OF;
            return res;
        }
        case 2: {  // RCL
            unsigned c = cnt % (bits + 1);
            for (unsigned i = 0; i < c; i++) {
                bool out = res & sign;
                res = ((res << 1) | (cf ? 1 : 0)) & mask;
                cf = out;
            }
            flags = (flags & ~(F_CF | F_OF)) | (cf ? F_CF : 0);
            if (((res & sign) != 0) != cf) flags |= F_OF;
            return res;
        }
        case 3: {  // RCR
            unsigned c = cnt % (bits + 1);
            bool of = ((res & sign) != 0) != cf;
            for (unsigned i = 0; i < c; i++) {
                bool out = res & 1;
                res = (res >> 1) | (cf ? sign : 0);
                cf = out;
            }
            flags = (flags & ~(F_CF | F_OF)) | (cf ? F_CF : 0) | (of ? F_OF : 0);
            return res;
        }
        case 4:
        case 6: {  // SHL/SAL
            uint64_t r64 = (uint64_t)v << cnt;
            cf = cnt <= (unsigned)bits ? ((r64 >> bits) & 1) : false;
            res = (uint32_t)r64 & mask;
            flags &= ~(F_CF | F_OF | F_AF);
            if (cf) flags |= F_CF;
            if (((res & sign) != 0) != cf) flags |= F_OF;
            setSZP(res, bits);
            return res;
        }
        case 5: {  // SHR
            cf = cnt <= (unsigned)bits ? ((v >> (cnt - 1)) & 1) : false;
            res = cnt >= 32 ? 0 : (v >> cnt);
            flags &= ~(F_CF | F_OF | F_AF);
            if (cf) flags |= F_CF;
            if (v & sign) flags |= F_OF;
            setSZP(res, bits);
            return res;
        }
        case 7: {  // SAR
            int32_t sv = (v & sign) ? (int32_t)(v | ~mask) : (int32_t)v;
            unsigned c = cnt > 31 ? 31 : cnt;
            cf = (sv >> (c - 1)) & 1;
            res = (uint32_t)(sv >> c) & mask;
            flags &= ~(F_CF | F_OF | F_AF);
            if (cf) flags |= F_CF;
            setSZP(res, bits);
            return res;
        }
    }
    return res;
}

void CPU::grp3(const ModRM& m, int bits) {
    uint32_t mask = maskOf(bits);
    switch (m.reg) {
        case 0:
        case 1: {  // TEST imm
            uint32_t v = bits == 8 ? rm8(m) : bits == 16 ? rm16(m) : rm32(m);
            uint32_t imm = bits == 8 ? fetch8() : bits == 16 ? fetch16() : fetch32();
            alu(4, v, imm, bits);
            break;
        }
        case 2: {  // NOT
            if (bits == 8) wrm8(m, ~rm8(m));
            else if (bits == 16) wrm16(m, ~rm16(m));
            else wrm32(m, ~rm32(m));
            break;
        }
        case 3: {  // NEG
            uint32_t v = bits == 8 ? rm8(m) : bits == 16 ? rm16(m) : rm32(m);
            uint32_t res = alu(5, 0, v, bits);
            if (v) flags |= F_CF; else flags &= ~F_CF;
            if (bits == 8) wrm8(m, (uint8_t)res);
            else if (bits == 16) wrm16(m, (uint16_t)res);
            else wrm32(m, res);
            break;
        }
        case 4:
        case 5: {  // MUL / IMUL
            bool sgn = m.reg == 5;
            if (bits == 8) {
                uint8_t v = rm8(m);
                uint16_t res;
                bool ov;
                if (sgn) { int16_t p = (int16_t)(int8_t)r[EAX] * (int8_t)v; res = (uint16_t)p; ov = p != (int8_t)p; }
                else { res = (uint16_t)((uint8_t)r[EAX] * v); ov = res >> 8; }
                setw(EAX, res);
                flags = (flags & ~(F_CF | F_OF)) | (ov ? (F_CF | F_OF) : 0);
            } else if (bits == 16) {
                uint16_t v = rm16(m);
                uint32_t res;
                bool ov;
                if (sgn) { int32_t p = (int32_t)(int16_t)r[EAX] * (int16_t)v; res = (uint32_t)p; ov = p != (int16_t)p; }
                else { res = (uint32_t)(uint16_t)r[EAX] * v; ov = res >> 16; }
                setw(EAX, (uint16_t)res);
                setw(EDX, (uint16_t)(res >> 16));
                flags = (flags & ~(F_CF | F_OF)) | (ov ? (F_CF | F_OF) : 0);
            } else {
                uint32_t v = rm32(m);
                uint64_t res;
                bool ov;
                if (sgn) { int64_t p = (int64_t)(int32_t)r[EAX] * (int32_t)v; res = (uint64_t)p; ov = p != (int32_t)p; }
                else { res = (uint64_t)r[EAX] * v; ov = res >> 32; }
                r[EAX] = (uint32_t)res;
                r[EDX] = (uint32_t)(res >> 32);
                flags = (flags & ~(F_CF | F_OF)) | (ov ? (F_CF | F_OF) : 0);
            }
            break;
        }
        case 6:
        case 7: {  // DIV / IDIV
            bool sgn = m.reg == 7;
            if (bits == 8) {
                uint8_t v = rm8(m);
                if (!v) { doInt(0); return; }
                uint16_t a = (uint16_t)r[EAX];
                if (sgn) {
                    int q = (int16_t)a / (int8_t)v, rr = (int16_t)a % (int8_t)v;
                    if (q > 127 || q < -128) { doInt(0); return; }
                    setw(EAX, (uint16_t)(((uint8_t)rr << 8) | (uint8_t)q));
                } else {
                    unsigned q = a / v, rr = a % v;
                    if (q > 255) { doInt(0); return; }
                    setw(EAX, (uint16_t)((rr << 8) | q));
                }
            } else if (bits == 16) {
                uint16_t v = rm16(m);
                if (!v) { doInt(0); return; }
                uint32_t a = ((uint32_t)dx() << 16) | ax();
                if (sgn) {
                    int32_t q = (int32_t)a / (int16_t)v, rr = (int32_t)a % (int16_t)v;
                    if (q > 32767 || q < -32768) { doInt(0); return; }
                    setw(EAX, (uint16_t)q); setw(EDX, (uint16_t)rr);
                } else {
                    uint32_t q = a / v, rr = a % v;
                    if (q > 0xffff) { doInt(0); return; }
                    setw(EAX, (uint16_t)q); setw(EDX, (uint16_t)rr);
                }
            } else {
                uint32_t v = rm32(m);
                if (!v) { doInt(0); return; }
                uint64_t a = ((uint64_t)r[EDX] << 32) | r[EAX];
                if (sgn) {
                    int64_t q = (int64_t)a / (int32_t)v, rr = (int64_t)a % (int32_t)v;
                    if (q > 0x7fffffffLL || q < -0x80000000LL) { doInt(0); return; }
                    r[EAX] = (uint32_t)q; r[EDX] = (uint32_t)rr;
                } else {
                    uint64_t q = a / v, rr = a % v;
                    if (q > 0xffffffffULL) { doInt(0); return; }
                    r[EAX] = (uint32_t)q; r[EDX] = (uint32_t)rr;
                }
            }
            break;
        }
    }
    (void)mask;
}

void CPU::doInt(uint8_t vec) {
    if (interrupt && interrupt(*this, vec)) return;
    char b[64];
    snprintf(b, sizeof b, "unhandled interrupt %02X", vec);
    fault_(b);
}

// ---------------------------------------------------------------------------
// string instructions
void CPU::strop(uint8_t op) {
    int bits = (op & 1) ? (op32 ? 32 : 16) : 8;
    int sz = bits / 8;
    int srcSeg = segov >= 0 ? segov : DS;
    int d = (flags & F_DF) ? -sz : sz;
    auto getSI = [&]() -> uint32_t { return ad32 ? r[ESI] : si(); };
    auto getDI = [&]() -> uint32_t { return ad32 ? r[EDI] : di(); };
    auto addSI = [&](int v) { if (ad32) r[ESI] += v; else setw(ESI, si() + v); };
    auto addDI = [&](int v) { if (ad32) r[EDI] += v; else setw(EDI, di() + v); };
    auto getCX = [&]() -> uint32_t { return ad32 ? r[ECX] : cx(); };
    auto decCX = [&]() { if (ad32) r[ECX]--; else setw(ECX, cx() - 1); };
    auto rd = [&](uint32_t a) -> uint32_t { return bits == 8 ? mem.rb(a) : bits == 16 ? mem.rw(a) : mem.rd(a); };
    auto wr = [&](uint32_t a, uint32_t v) { if (bits == 8) mem.wb(a, (uint8_t)v); else if (bits == 16) mem.ww(a, (uint16_t)v); else mem.wd(a, v); };
    auto acc = [&]() -> uint32_t { return r[EAX] & maskOf(bits); };
    auto setacc = [&](uint32_t v) { if (bits == 8) setreg8(0, (uint8_t)v); else if (bits == 16) setw(EAX, (uint16_t)v); else r[EAX] = v; };

    bool isCmp = (op & 0xfe) == 0xa6 || (op & 0xfe) == 0xae;
    for (;;) {
        if (rep && getCX() == 0) break;
        switch (op & 0xfe) {
            case 0xa4: wr(s[ES].base + getDI(), rd(s[srcSeg].base + getSI())); addSI(d); addDI(d); break;
            case 0xa6: alu(7, rd(s[srcSeg].base + getSI()), rd(s[ES].base + getDI()), bits); addSI(d); addDI(d); break;
            case 0xaa: wr(s[ES].base + getDI(), acc()); addDI(d); break;
            case 0xac: setacc(rd(s[srcSeg].base + getSI())); addSI(d); break;
            case 0xae: alu(7, acc(), rd(s[ES].base + getDI()), bits); addDI(d); break;
            case 0x6c: wr(s[ES].base + getDI(), 0xffffffff); addDI(d); break;  // INS
            case 0x6e: addSI(d); break;  // OUTS
        }
        if (!rep) break;
        decCX();
        if (isCmp) {
            bool z = flags & F_ZF;
            if (rep == 1 && !z) break;
            if (rep == 2 && z) break;
        }
    }
}

// ---------------------------------------------------------------------------
// main decoder
uint32_t CPU::call(uint32_t fn, std::initializer_list<uint32_t> args) {
    uint32_t saveEip = eip;
    uint32_t espStart = r[ESP];
    uint32_t n = (uint32_t)args.size();
    for (auto it = std::rbegin(args); it != std::rend(args); ++it) push32(*it);
    push32(returnAddr);
    eip = fn;
    depth++;
    // The callee returns to the sentinel with ESP = espStart (stdcall) or espStart - 4n (cdecl).
    // Nested native->guest calls run deeper in the stack, so the ESP check tells them apart.
    while (!halted && fault.empty()) {
        if (eip == returnAddr && r[ESP] >= espStart - 4 * n) break;
        step();
        if ((icount & 0xfffff) == 0 && periodic) periodic();
    }
    depth--;
    r[ESP] = espStart;
    eip = saveEip;
    return r[EAX];
}

void CPU::run() {
    while (!halted && fault.empty()) {
        step();
        if ((icount & 0xfffff) == 0 && periodic) periodic();
    }
}

void CPU::step() {
    if (eip - trapBase < trapSize) {
        startEip = eip;
        trap(*this, eip);
        return;
    }
    icount++;
    startEip = eip;
    segov = -1;
    op32 = ad32 = true;
    rep = 0;
    uint8_t op;
    for (;;) {
        op = fetch8();
        switch (op) {
            case 0x26: segov = ES; continue;
            case 0x2e: segov = CS; continue;
            case 0x36: segov = SS; continue;
            case 0x3e: segov = DS; continue;
            case 0x64: segov = FS; continue;
            case 0x65: segov = GS; continue;
            case 0x66: op32 = false; continue;
            case 0x67: ad32 = false; continue;
            case 0xf0: continue;
            case 0xf2: rep = 2; continue;
            case 0xf3: rep = 1; continue;
        }
        break;
    }
    const int vbits = op32 ? 32 : 16;

    if (op < 0x40 && (op & 7) < 6) {
        int aop = op >> 3;
        switch (op & 7) {
            case 0: { ModRM m = decodeModRM(); uint8_t res = (uint8_t)alu(aop, rm8(m), reg8(m.reg), 8); if (aop != 7) wrm8(m, res); return; }
            case 1: { ModRM m = decodeModRM(); uint32_t res = alu(aop, rmv(m), regv(m.reg), vbits); if (aop != 7) wrmv(m, res); return; }
            case 2: { ModRM m = decodeModRM(); uint8_t res = (uint8_t)alu(aop, reg8(m.reg), rm8(m), 8); if (aop != 7) setreg8(m.reg, res); return; }
            case 3: { ModRM m = decodeModRM(); uint32_t res = alu(aop, regv(m.reg), rmv(m), vbits); if (aop != 7) setregv(m.reg, res); return; }
            case 4: { uint8_t res = (uint8_t)alu(aop, (uint8_t)r[EAX], fetch8(), 8); if (aop != 7) setreg8(0, res); return; }
            case 5: { uint32_t imm = op32 ? fetch32() : fetch16(); uint32_t res = alu(aop, regv(EAX), imm, vbits); if (aop != 7) setregv(EAX, res); return; }
        }
    }

    switch (op) {
        case 0x06: pushv(s[ES].sel); return;
        case 0x07: loadSeg(ES, (uint16_t)popv()); return;
        case 0x0e: pushv(s[CS].sel); return;
        case 0x0f: op0F(); return;
        case 0x16: pushv(s[SS].sel); return;
        case 0x17: loadSeg(SS, (uint16_t)popv()); return;
        case 0x1e: pushv(s[DS].sel); return;
        case 0x1f: loadSeg(DS, (uint16_t)popv()); return;
        case 0x27: {  // DAA
            uint8_t al = (uint8_t)r[EAX], old = al;
            bool cf = flags & F_CF, af = flags & F_AF;
            bool ncf = false;
            if ((al & 0xf) > 9 || af) { al += 6; af = true; } else af = false;
            if (old > 0x99 || cf) { al += 0x60; ncf = true; }
            setreg8(0, al);
            setSZP(al, 8);
            flags = (flags & ~(F_CF | F_AF)) | (ncf ? F_CF : 0) | (af ? F_AF : 0);
            return;
        }
        case 0x2f: {  // DAS
            uint8_t al = (uint8_t)r[EAX], old = al;
            bool cf = flags & F_CF, af = flags & F_AF;
            bool ncf = false;
            if ((al & 0xf) > 9 || af) { al -= 6; af = true; } else af = false;
            if (old > 0x99 || cf) { al -= 0x60; ncf = true; }
            setreg8(0, al);
            setSZP(al, 8);
            flags = (flags & ~(F_CF | F_AF)) | (ncf ? F_CF : 0) | (af ? F_AF : 0);
            return;
        }
        case 0x37: case 0x3f: {  // AAA / AAS
            uint16_t ax_ = ax();
            if ((ax_ & 0xf) > 9 || (flags & F_AF)) {
                if (op == 0x37) ax_ = (uint16_t)(ax_ + 0x106); else ax_ = (uint16_t)(ax_ - 0x106);
                flags |= F_AF | F_CF;
            } else flags &= ~(F_AF | F_CF);
            setw(EAX, ax_ & 0xff0f);
            return;
        }
    }
    if (op >= 0x40 && op <= 0x4f) {
        int reg = op & 7;
        uint32_t res = incdec(op >= 0x48, regv(reg), vbits);
        setregv(reg, res);
        return;
    }
    if (op >= 0x50 && op <= 0x57) {
        int reg = op & 7;
        if (reg == ESP) { uint32_t v = regv(ESP); pushv(v); } else pushv(regv(reg));
        return;
    }
    if (op >= 0x58 && op <= 0x5f) { uint32_t v = popv(); setregv(op & 7, v); return; }
    if (op >= 0x70 && op <= 0x7f) {
        int8_t d = (int8_t)fetch8();
        if (cond(op & 15)) eip += d;
        return;
    }
    if (op >= 0x91 && op <= 0x97) {
        int reg = op & 7;
        uint32_t t = regv(reg);
        setregv(reg, regv(EAX));
        setregv(EAX, t);
        return;
    }
    if (op >= 0xb0 && op <= 0xb7) { setreg8(op & 7, fetch8()); return; }
    if (op >= 0xb8 && op <= 0xbf) { setregv(op & 7, op32 ? fetch32() : fetch16()); return; }
    if (op >= 0xd8 && op <= 0xdf) { fpuOp(op, -1); return; }

    switch (op) {
        case 0x60: {  // PUSHA
            uint32_t t = regv(ESP);
            pushv(regv(EAX)); pushv(regv(ECX)); pushv(regv(EDX)); pushv(regv(EBX));
            pushv(t); pushv(regv(EBP)); pushv(regv(ESI)); pushv(regv(EDI));
            return;
        }
        case 0x61: {  // POPA
            setregv(EDI, popv()); setregv(ESI, popv()); setregv(EBP, popv()); popv();
            setregv(EBX, popv()); setregv(EDX, popv()); setregv(ECX, popv()); setregv(EAX, popv());
            return;
        }
        case 0x62: { decodeModRM(); return; }  // BOUND (no check)
        case 0x63: { ModRM m = decodeModRM(); (void)m; flags &= ~F_ZF; return; }  // ARPL
        case 0x68: pushv(op32 ? fetch32() : fetch16()); return;
        case 0x6a: pushv((uint32_t)sx8(fetch8())); return;
        case 0x69:
        case 0x6b: {
            ModRM m = decodeModRM();
            int32_t a = op32 ? (int32_t)rm32(m) : sx16(rm16(m));
            int32_t b = op == 0x6b ? sx8(fetch8()) : (op32 ? (int32_t)fetch32() : sx16(fetch16()));
            int64_t p = (int64_t)a * b;
            bool ov;
            if (op32) { ov = p != (int32_t)p; r[m.reg] = (uint32_t)p; }
            else { ov = p != (int16_t)p; setw(m.reg, (uint16_t)p); }
            flags = (flags & ~(F_CF | F_OF)) | (ov ? (F_CF | F_OF) : 0);
            return;
        }
        case 0x6c: case 0x6d: case 0x6e: case 0x6f: strop(op); return;
        case 0x80: case 0x82: {
            ModRM m = decodeModRM();
            uint8_t imm = fetch8();
            uint8_t res = (uint8_t)alu(m.reg, rm8(m), imm, 8);
            if (m.reg != 7) wrm8(m, res);
            return;
        }
        case 0x81: case 0x83: {
            ModRM m = decodeModRM();
            uint32_t imm = op == 0x83 ? (uint32_t)sx8(fetch8()) : (op32 ? fetch32() : fetch16());
            uint32_t res = alu(m.reg, rmv(m), imm, vbits);
            if (m.reg != 7) wrmv(m, res);
            return;
        }
        case 0x84: { ModRM m = decodeModRM(); alu(4, rm8(m), reg8(m.reg), 8); return; }
        case 0x85: { ModRM m = decodeModRM(); alu(4, rmv(m), regv(m.reg), vbits); return; }
        case 0x86: { ModRM m = decodeModRM(); uint8_t t = rm8(m); wrm8(m, reg8(m.reg)); setreg8(m.reg, t); return; }
        case 0x87: { ModRM m = decodeModRM(); uint32_t t = rmv(m); wrmv(m, regv(m.reg)); setregv(m.reg, t); return; }
        case 0x88: { ModRM m = decodeModRM(); wrm8(m, reg8(m.reg)); return; }
        case 0x89: { ModRM m = decodeModRM(); wrmv(m, regv(m.reg)); return; }
        case 0x8a: { ModRM m = decodeModRM(); setreg8(m.reg, rm8(m)); return; }
        case 0x8b: { ModRM m = decodeModRM(); setregv(m.reg, rmv(m)); return; }
        case 0x8c: {
            ModRM m = decodeModRM();
            uint16_t v = s[m.reg % 6].sel;
            if (m.isReg && op32) r[m.rm] = v; else wrm16(m, v);
            return;
        }
        case 0x8d: {
            ModRM m = decodeModRM();
            setregv(m.reg, m.off);
            return;
        }
        case 0x8e: { ModRM m = decodeModRM(); loadSeg(m.reg % 6, rm16(m)); return; }
        case 0x8f: { uint32_t v = popv(); ModRM m = decodeModRM(); wrmv(m, v); return; }
        case 0x90: return;
        case 0x98: if (op32) r[EAX] = (uint32_t)sx16(ax()); else setw(EAX, (uint16_t)sx8((uint8_t)r[EAX])); return;
        case 0x99:
            if (op32) r[EDX] = (r[EAX] & 0x80000000u) ? 0xffffffffu : 0;
            else setw(EDX, (ax() & 0x8000) ? 0xffff : 0);
            return;
        case 0x9b: return;  // WAIT
        case 0x9c: if (op32) push32(flags & 0x00fcffff); else push16((uint16_t)flags); return;
        case 0x9d: {
            uint32_t v = op32 ? pop32() : pop16();
            uint32_t keep = op32 ? 0 : (flags & 0xffff0000u);
            flags = keep | (v & (op32 ? 0x00fcffffu : 0xffffu)) | 2;
            flags &= ~0x8000u;
            return;
        }
        case 0x9e: flags = (flags & ~0xd5u) | ((r[EAX] >> 8) & 0xd5) | 2; return;
        case 0x9f: setreg8(4, (uint8_t)((flags & 0xd5) | 2)); return;
        case 0xa0: case 0xa1: case 0xa2: case 0xa3: {
            uint32_t off = ad32 ? fetch32() : fetch16();
            int sg = segov >= 0 ? segov : DS;
            uint32_t a = s[sg].base + off;
            if (op == 0xa0) setreg8(0, mem.rb(a));
            else if (op == 0xa1) setregv(EAX, op32 ? mem.rd(a) : mem.rw(a));
            else if (op == 0xa2) mem.wb(a, (uint8_t)r[EAX]);
            else { if (op32) mem.wd(a, r[EAX]); else mem.ww(a, ax()); }
            return;
        }
        case 0xa4: case 0xa5: case 0xa6: case 0xa7: case 0xaa: case 0xab: case 0xac: case 0xad: case 0xae: case 0xaf:
            strop(op);
            return;
        case 0xa8: alu(4, (uint8_t)r[EAX], fetch8(), 8); return;
        case 0xa9: alu(4, regv(EAX), op32 ? fetch32() : fetch16(), vbits); return;
        case 0xc0: case 0xc1: case 0xd0: case 0xd1: case 0xd2: case 0xd3: {
            ModRM m = decodeModRM();
            int bits = (op & 1) ? vbits : 8;
            unsigned cnt = (op <= 0xc1) ? fetch8() : (op <= 0xd1 ? 1 : (uint8_t)r[ECX]);
            uint32_t v = bits == 8 ? rm8(m) : rmv(m);
            uint32_t res = shift(m.reg, v, cnt, bits);
            if (bits == 8) wrm8(m, (uint8_t)res); else wrmv(m, res);
            return;
        }
        case 0xc2: { uint16_t n = fetch16(); eip = popv(); r[ESP] += n; return; }
        case 0xc3: eip = popv(); return;
        case 0xc4: case 0xc5: {
            ModRM m = decodeModRM();
            uint32_t a = ea(m);
            uint32_t off = op32 ? mem.rd(a) : mem.rw(a);
            uint16_t sel = mem.rw(a + (op32 ? 4 : 2));
            setregv(m.reg, off);
            loadSeg(op == 0xc4 ? ES : DS, sel);
            return;
        }
        case 0xc6: { ModRM m = decodeModRM(); wrm8(m, fetch8()); return; }
        case 0xc7: { ModRM m = decodeModRM(); wrmv(m, op32 ? fetch32() : fetch16()); return; }
        case 0xc8: {  // ENTER
            uint16_t size = fetch16();
            uint8_t level = fetch8() & 31;
            push32(r[EBP]);
            uint32_t frame = r[ESP];
            if (level > 0) {
                for (int i = 1; i < level; i++) { r[EBP] -= 4; push32(mem.rd(r[EBP])); }
                push32(frame);
            }
            r[EBP] = frame;
            r[ESP] -= size;
            return;
        }
        case 0xc9: r[ESP] = r[EBP]; r[EBP] = pop32(); return;
        case 0xcc: doInt(3); return;
        case 0xcd: doInt(fetch8()); return;
        case 0xce: if (flags & F_OF) doInt(4); return;
        case 0xd4: {  // AAM
            uint8_t base = fetch8();
            if (!base) { doInt(0); return; }
            uint8_t al = (uint8_t)r[EAX];
            setw(EAX, (uint16_t)(((al / base) << 8) | (al % base)));
            setSZP(al % base, 8);
            return;
        }
        case 0xd5: {  // AAD
            uint8_t base = fetch8();
            uint8_t v = (uint8_t)((uint8_t)r[EAX] + ((r[EAX] >> 8) & 0xff) * base);
            setw(EAX, v);
            setSZP(v, 8);
            return;
        }
        case 0xd6: setreg8(0, (flags & F_CF) ? 0xff : 0); return;
        case 0xd7: {
            int sg = segov >= 0 ? segov : DS;
            uint32_t off = ad32 ? (r[EBX] + (uint8_t)r[EAX]) : (uint16_t)(bx() + (uint8_t)r[EAX]);
            setreg8(0, mem.rb(s[sg].base + off));
            return;
        }
        case 0xe0: case 0xe1: case 0xe2: case 0xe3: {
            int8_t d = (int8_t)fetch8();
            bool take;
            if (op == 0xe3) take = ad32 ? r[ECX] == 0 : cx() == 0;
            else {
                uint32_t c;
                if (ad32) c = --r[ECX]; else { setw(ECX, cx() - 1); c = cx(); }
                take = c != 0;
                if (op == 0xe0) take = take && !(flags & F_ZF);
                if (op == 0xe1) take = take && (flags & F_ZF);
            }
            if (take) eip += d;
            return;
        }
        case 0xe4: case 0xe5: setregv(EAX, 0xffffffff); fetch8(); return;
        case 0xe6: case 0xe7: fetch8(); return;
        case 0xec: case 0xed: setregv(EAX, 0xffffffff); return;
        case 0xee: case 0xef: return;
        case 0xe8: {
            int32_t d = op32 ? (int32_t)fetch32() : sx16(fetch16());
            pushv(eip);
            eip += d;
            return;
        }
        case 0xe9: { int32_t d = op32 ? (int32_t)fetch32() : sx16(fetch16()); eip += d; return; }
        case 0xeb: { int8_t d = (int8_t)fetch8(); eip += d; return; }
        case 0xf4: halted = true; fault_("HLT executed"); return;
        case 0xf5: flags ^= F_CF; return;
        case 0xf6: { ModRM m = decodeModRM(); grp3(m, 8); return; }
        case 0xf7: { ModRM m = decodeModRM(); grp3(m, vbits); return; }
        case 0xf8: flags &= ~F_CF; return;
        case 0xf9: flags |= F_CF; return;
        case 0xfa: flags &= ~F_IF; return;
        case 0xfb: flags |= F_IF; return;
        case 0xfc: flags &= ~F_DF; return;
        case 0xfd: flags |= F_DF; return;
        case 0xfe: {
            ModRM m = decodeModRM();
            if (m.reg > 1) { fault_("bad FE opcode"); return; }
            wrm8(m, (uint8_t)incdec(m.reg == 1, rm8(m), 8));
            return;
        }
        case 0xff: {
            ModRM m = decodeModRM();
            switch (m.reg) {
                case 0: case 1: wrmv(m, incdec(m.reg == 1, rmv(m), vbits)); return;
                case 2: { uint32_t t = rmv(m); pushv(eip); eip = t; return; }
                case 4: eip = rmv(m); return;
                case 6: pushv(rmv(m)); return;
            }
            fault_("bad FF opcode");
            return;
        }
    }
    char b[64];
    snprintf(b, sizeof b, "unimplemented opcode %02X", op);
    fault_(b);
}

void CPU::op0F() {
    uint8_t op = fetch8();
    const int vbits = op32 ? 32 : 16;
    if (op >= 0x80 && op <= 0x8f) {
        int32_t d = op32 ? (int32_t)fetch32() : sx16(fetch16());
        if (cond(op & 15)) eip += d;
        return;
    }
    if (op >= 0x90 && op <= 0x9f) { ModRM m = decodeModRM(); wrm8(m, cond(op & 15) ? 1 : 0); return; }
    if (op >= 0xc8 && op <= 0xcf) {
        uint32_t v = r[op & 7];
        r[op & 7] = (v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24);
        return;
    }
    switch (op) {
        case 0x31: {  // RDTSC
            uint64_t t = icount * 2;
            r[EAX] = (uint32_t)t; r[EDX] = (uint32_t)(t >> 32);
            return;
        }
        case 0x06: return;
        case 0xa0: pushv(s[FS].sel); return;
        case 0xa1: loadSeg(FS, (uint16_t)popv()); return;
        case 0xa2:  // CPUID: report a plain i486-class CPU without extensions
            if (r[EAX] == 0) { r[EAX] = 1; r[EBX] = 0x756e6547; r[EDX] = 0x49656e69; r[ECX] = 0x6c65746e; }
            else { r[EAX] = 0x0480; r[EBX] = 0; r[ECX] = 0; r[EDX] = 0x1; }
            return;
        case 0xa8: pushv(s[GS].sel); return;
        case 0xa9: loadSeg(GS, (uint16_t)popv()); return;
        case 0xa3: case 0xab: case 0xb3: case 0xbb: case 0xba: {
            ModRM m = decodeModRM();
            int which;
            int32_t bitoff;
            if (op == 0xba) { which = m.reg - 4; bitoff = fetch8(); if (which < 0) { fault_("bad 0F BA"); return; } }
            else {
                which = op == 0xa3 ? 0 : op == 0xab ? 1 : op == 0xb3 ? 2 : 3;
                bitoff = op32 ? (int32_t)r[m.reg] : sx16((uint16_t)r[m.reg]);
            }
            ModRM mm = m;
            if (!m.isReg && op != 0xba) {
                int32_t unit = bitoff >> (op32 ? 5 : 4);
                mm.off += unit * (op32 ? 4 : 2);
                if (!ad32) mm.off &= 0xffff;
                bitoff &= vbits - 1;
            } else bitoff &= vbits - 1;
            uint32_t v = rmv(mm);
            bool bit = (v >> bitoff) & 1;
            if (bit) flags |= F_CF; else flags &= ~F_CF;
            if (which == 1) v |= 1u << bitoff;
            else if (which == 2) v &= ~(1u << bitoff);
            else if (which == 3) v ^= 1u << bitoff;
            if (which) wrmv(mm, v);
            return;
        }
        case 0xa4: case 0xa5: case 0xac: case 0xad: {
            ModRM m = decodeModRM();
            unsigned cnt = (op == 0xa4 || op == 0xac) ? fetch8() : (uint8_t)r[ECX];
            cnt &= 31;
            if (!cnt) return;
            uint32_t dst = rmv(m), src = regv(m.reg);
            uint32_t res;
            bool cf;
            int bits = vbits;
            if (cnt > (unsigned)bits) cnt = bits;
            if (op <= 0xa5) {  // SHLD
                uint64_t comb = ((uint64_t)dst << bits) | src;
                res = (uint32_t)((comb << cnt) >> bits) & maskOf(bits);
                cf = (dst >> (bits - cnt)) & 1;
            } else {  // SHRD
                uint64_t comb = ((uint64_t)src << bits) | dst;
                res = (uint32_t)(comb >> cnt) & maskOf(bits);
                cf = (dst >> (cnt - 1)) & 1;
            }
            flags &= ~(F_CF | F_OF);
            if (cf) flags |= F_CF;
            setSZP((uint32_t)res, vbits);
            wrmv(m, (uint32_t)res);
            return;
        }
        case 0xaf: {
            ModRM m = decodeModRM();
            int64_t p = op32 ? (int64_t)(int32_t)r[m.reg] * (int32_t)rm32(m) : (int64_t)sx16((uint16_t)r[m.reg]) * sx16(rm16(m));
            bool ov = op32 ? p != (int32_t)p : p != (int16_t)p;
            setregv(m.reg, (uint32_t)p);
            flags = (flags & ~(F_CF | F_OF)) | (ov ? (F_CF | F_OF) : 0);
            return;
        }
        case 0xb0: case 0xb1: {
            ModRM m = decodeModRM();
            int bits = op == 0xb0 ? 8 : vbits;
            uint32_t v = bits == 8 ? rm8(m) : rmv(m);
            uint32_t acc = r[EAX] & maskOf(bits);
            alu(7, acc, v, bits);
            if (acc == v) { if (bits == 8) wrm8(m, reg8(m.reg)); else wrmv(m, regv(m.reg)); }
            else { if (bits == 8) setreg8(0, (uint8_t)v); else setregv(EAX, v); }
            return;
        }
        case 0xb2: case 0xb4: case 0xb5: {
            ModRM m = decodeModRM();
            uint32_t a = ea(m);
            uint32_t off = op32 ? mem.rd(a) : mem.rw(a);
            uint16_t sel = mem.rw(a + (op32 ? 4 : 2));
            setregv(m.reg, off);
            loadSeg(op == 0xb2 ? SS : op == 0xb4 ? FS : GS, sel);
            return;
        }
        case 0xb6: { ModRM m = decodeModRM(); setregv(m.reg, rm8(m)); return; }
        case 0xb7: { ModRM m = decodeModRM(); setregv(m.reg, rm16(m)); return; }
        case 0xbe: { ModRM m = decodeModRM(); setregv(m.reg, (uint32_t)sx8(rm8(m))); return; }
        case 0xbf: { ModRM m = decodeModRM(); setregv(m.reg, (uint32_t)sx16(rm16(m))); return; }
        case 0xbc: case 0xbd: {
            ModRM m = decodeModRM();
            uint32_t v = rmv(m);
            if (!v) { flags |= F_ZF; return; }
            flags &= ~F_ZF;
            int idx = 0;
            if (op == 0xbc) { while (!((v >> idx) & 1)) idx++; }
            else { idx = vbits - 1; while (!((v >> idx) & 1)) idx--; }
            setregv(m.reg, (uint32_t)idx);
            return;
        }
        case 0xc0: case 0xc1: {
            ModRM m = decodeModRM();
            int bits = op == 0xc0 ? 8 : vbits;
            uint32_t d = bits == 8 ? rm8(m) : rmv(m);
            uint32_t sv = bits == 8 ? reg8(m.reg) : regv(m.reg);
            uint32_t res = alu(0, d, sv, bits);
            if (bits == 8) { setreg8(m.reg, (uint8_t)d); wrm8(m, (uint8_t)res); }
            else { setregv(m.reg, d); wrmv(m, res); }
            return;
        }
    }
    char b[64];
    snprintf(b, sizeof b, "unimplemented opcode 0F %02X", op);
    fault_(b);
}

// ---------------------------------------------------------------------------
// x87
double ext80ToDouble(const uint8_t* p) {
    uint64_t mant = 0;
    for (int i = 7; i >= 0; i--) mant = (mant << 8) | p[i];
    uint16_t se = p[8] | (p[9] << 8);
    bool neg = se & 0x8000;
    int exp = se & 0x7fff;
    double v;
    if (exp == 0 && mant == 0) v = 0.0;
    else if (exp == 0x7fff) v = (mant << 1) ? NAN : INFINITY;
    else v = ldexp((double)mant, exp - 16383 - 63);
    return neg ? -v : v;
}

void doubleToExt80(double v, uint8_t* p) {
    uint64_t mant = 0;
    uint16_t se = 0;
    if (std::signbit(v)) se = 0x8000;
    double a = fabs(v);
    if (a == 0.0) {
    } else if (std::isinf(a)) {
        se |= 0x7fff;
        mant = 0x8000000000000000ULL;
    } else if (std::isnan(a)) {
        se |= 0x7fff;
        mant = 0xc000000000000000ULL;
    } else {
        int e;
        double f = frexp(a, &e);  // a = f * 2^e, f in [0.5,1)
        mant = (uint64_t)ldexp(f, 64);
        se |= (uint16_t)(e - 1 + 16383);
    }
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(mant >> (8 * i));
    p[8] = (uint8_t)se;
    p[9] = (uint8_t)(se >> 8);
}

int64_t CPU::fpuRound(double v) const {
    switch ((fpu.cw >> 10) & 3) {
        case 0: return (int64_t)nearbyint(v);
        case 1: return (int64_t)floor(v);
        case 2: return (int64_t)ceil(v);
        default: return (int64_t)trunc(v);
    }
}

// kind: 0 m32real, 1 m32int, 2 m64real, 3 m16int, 4 m64int, 5 m80real
double CPU::fpuReadMem(const ModRM& m, int kind) {
    uint32_t a = ea(m);
    switch (kind) {
        case 0: { uint32_t v = mem.rd(a); float f; memcpy(&f, &v, 4); return f; }
        case 1: return (int32_t)mem.rd(a);
        case 2: { uint64_t v = mem.rd(a) | ((uint64_t)mem.rd(a + 4) << 32); double d; memcpy(&d, &v, 8); return d; }
        case 3: return (int16_t)mem.rw(a);
        case 4: { uint64_t v = mem.rd(a) | ((uint64_t)mem.rd(a + 4) << 32); return (double)(int64_t)v; }
        case 5: { uint8_t b[10]; for (int i = 0; i < 10; i++) b[i] = mem.rb(a + i); return ext80ToDouble(b); }
    }
    return 0;
}

void CPU::fpuWriteMem(const ModRM& m, int kind, double v) {
    uint32_t a = ea(m);
    switch (kind) {
        case 0: { float f = (float)v; uint32_t u; memcpy(&u, &f, 4); mem.wd(a, u); break; }
        case 1: {
            double rv = (double)fpuRound(v);
            int32_t iv = (std::isnan(v) || rv > 2147483647.0 || rv < -2147483648.0) ? (int32_t)0x80000000 : (int32_t)rv;
            mem.wd(a, (uint32_t)iv);
            break;
        }
        case 2: { uint64_t u; memcpy(&u, &v, 8); mem.wd(a, (uint32_t)u); mem.wd(a + 4, (uint32_t)(u >> 32)); break; }
        case 3: {
            double rv = (double)fpuRound(v);
            int16_t iv = (std::isnan(v) || rv > 32767.0 || rv < -32768.0) ? (int16_t)0x8000 : (int16_t)rv;
            mem.ww(a, (uint16_t)iv);
            break;
        }
        case 4: {
            int64_t iv = (std::isnan(v) || fabs(v) > 9.2e18) ? INT64_MIN : fpuRound(v);
            mem.wd(a, (uint32_t)iv); mem.wd(a + 4, (uint32_t)((uint64_t)iv >> 32));
            break;
        }
        case 5: { uint8_t b[10]; doubleToExt80(v, b); for (int i = 0; i < 10; i++) mem.wb(a + i, b[i]); break; }
    }
}

void CPU::fpuCompare(double a, double b, bool setEflags) {
    if (setEflags) {
        flags &= ~(F_ZF | F_PF | F_CF);
        if (std::isnan(a) || std::isnan(b)) flags |= F_ZF | F_PF | F_CF;
        else if (a < b) flags |= F_CF;
        else if (a == b) flags |= F_ZF;
        return;
    }
    fpu.sw &= ~0x4700;
    if (std::isnan(a) || std::isnan(b)) fpu.sw |= 0x4500;
    else if (a < b) fpu.sw |= 0x0100;
    else if (a == b) fpu.sw |= 0x4000;
}

static double arith(int op, double dst, double src) {
    switch (op) {
        case 0: return dst + src;
        case 1: return dst * src;
        case 4: return dst - src;
        case 5: return src - dst;
        case 6: return dst / src;
        case 7: return src / dst;
    }
    return dst;
}

void CPU::fpuOp(uint8_t op, int segOverride) {
    if (segOverride >= 0) segov = segOverride;
    ModRM m = decodeModRM();
    FPU& f = fpu;
    int grp = op & 7;
    if (!m.isReg) {
        switch (grp) {
            case 0: case 2: case 4: case 6: {
                int kind = grp == 0 ? 0 : grp == 2 ? 1 : grp == 4 ? 2 : 3;
                double v = fpuReadMem(m, kind);
                if (m.reg == 2 || m.reg == 3) { fpuCompare(f.ST(0), v, false); if (m.reg == 3) f.pop(); }
                else f.ST(0) = arith(m.reg, f.ST(0), v);
                return;
            }
            case 1:
                switch (m.reg) {
                    case 0: f.push(fpuReadMem(m, 0)); return;
                    case 2: fpuWriteMem(m, 0, f.ST(0)); return;
                    case 3: fpuWriteMem(m, 0, f.pop()); return;
                    case 4: {  // FLDENV
                        uint32_t a = ea(m);
                        f.cw = mem.rw(a);
                        uint16_t sw = mem.rw(a + (op32 ? 4 : 2));
                        uint16_t tw = mem.rw(a + (op32 ? 8 : 4));
                        f.sw = sw; f.top = (sw >> 11) & 7;
                        for (int i = 0; i < 8; i++) f.tag[i] = (tw >> (2 * i)) & 3;
                        return;
                    }
                    case 5: f.cw = mem.rw(ea(m)); return;
                    case 6: {  // FNSTENV
                        uint32_t a = ea(m);
                        int st = op32 ? 4 : 2;
                        mem.ww(a, f.cw); mem.ww(a + st, f.status()); mem.ww(a + 2 * st, f.tagword());
                        for (int i = 3; i < 7; i++) mem.ww(a + i * st, 0);
                        return;
                    }
                    case 7: mem.ww(ea(m), f.cw); return;
                }
                break;
            case 3:
                switch (m.reg) {
                    case 0: f.push(fpuReadMem(m, 1)); return;
                    case 2: fpuWriteMem(m, 1, f.ST(0)); return;
                    case 3: fpuWriteMem(m, 1, f.pop()); return;
                    case 5: f.push(fpuReadMem(m, 5)); return;
                    case 7: fpuWriteMem(m, 5, f.pop()); return;
                }
                break;
            case 5:
                switch (m.reg) {
                    case 0: f.push(fpuReadMem(m, 2)); return;
                    case 2: fpuWriteMem(m, 2, f.ST(0)); return;
                    case 3: fpuWriteMem(m, 2, f.pop()); return;
                    case 4: case 6: {  // FRSTOR / FNSAVE
                        uint32_t a = ea(m);
                        int st = op32 ? 4 : 2;
                        int envsz = op32 ? 28 : 14;
                        if (m.reg == 6) {
                            mem.ww(a, f.cw); mem.ww(a + st, f.status()); mem.ww(a + 2 * st, f.tagword());
                            for (int i = 3; i < 7; i++) mem.ww(a + i * st, 0);
                            for (int i = 0; i < 8; i++) {
                                uint8_t b[10];
                                doubleToExt80(f.ST(i), b);
                                for (int k = 0; k < 10; k++) mem.wb(a + envsz + 10 * i + k, b[k]);
                            }
                            f.reset();
                        } else {
                            f.cw = mem.rw(a);
                            uint16_t sw = mem.rw(a + st), tw = mem.rw(a + 2 * st);
                            f.sw = sw; f.top = (sw >> 11) & 7;
                            for (int i = 0; i < 8; i++) f.tag[i] = (tw >> (2 * i)) & 3;
                            for (int i = 0; i < 8; i++) {
                                uint8_t b[10];
                                for (int k = 0; k < 10; k++) b[k] = mem.rb(a + envsz + 10 * i + k);
                                f.ST(i) = ext80ToDouble(b);
                            }
                        }
                        return;
                    }
                    case 7: mem.ww(ea(m), f.status()); return;
                }
                break;
            case 7:
                switch (m.reg) {
                    case 0: f.push(fpuReadMem(m, 3)); return;
                    case 2: fpuWriteMem(m, 3, f.ST(0)); return;
                    case 3: fpuWriteMem(m, 3, f.pop()); return;
                    case 4: {  // FBLD
                        uint32_t a = ea(m);
                        double v = 0;
                        for (int i = 8; i >= 0; i--) { uint8_t b = mem.rb(a + i); v = v * 100 + (b >> 4) * 10 + (b & 15); }
                        if (mem.rb(a + 9) & 0x80) v = -v;
                        f.push(v);
                        return;
                    }
                    case 5: f.push(fpuReadMem(m, 4)); return;
                    case 6: {  // FBSTP
                        uint32_t a = ea(m);
                        double v = f.pop();
                        bool neg = v < 0;
                        uint64_t iv = (uint64_t)llabs((long long)fpuRound(v));
                        for (int i = 0; i < 9; i++) { uint8_t lo = iv % 10; iv /= 10; uint8_t hi = iv % 10; iv /= 10; mem.wb(a + i, (uint8_t)((hi << 4) | lo)); }
                        mem.wb(a + 9, neg ? 0x80 : 0);
                        return;
                    }
                    case 7: fpuWriteMem(m, 4, f.pop()); return;
                }
                break;
        }
        char b[64];
        snprintf(b, sizeof b, "unimplemented FPU mem op %02X /%d", op, m.reg);
        fault_(b);
        return;
    }
    int i = m.rm;
    switch (grp) {
        case 0:
            if (m.reg == 2 || m.reg == 3) { fpuCompare(f.ST(0), f.ST(i), false); if (m.reg == 3) f.pop(); }
            else f.ST(0) = arith(m.reg, f.ST(0), f.ST(i));
            return;
        case 1:
            switch (m.reg) {
                case 0: { double v = f.ST(i); f.push(v); return; }
                case 1: { double t = f.ST(0); f.ST(0) = f.ST(i); f.ST(i) = t; return; }
                case 2: return;  // FNOP
                case 3: f.ST(i) = f.ST(0); f.pop(); return;
                case 4:
                    switch (i) {
                        case 0: f.ST(0) = -f.ST(0); return;
                        case 1: f.ST(0) = fabs(f.ST(0)); return;
                        case 4: fpuCompare(f.ST(0), 0.0, false); return;
                        case 5: {
                            double v = f.ST(0);
                            f.sw &= ~0x4700;
                            if (std::signbit(v)) f.sw |= 0x0200;
                            if (f.tag[f.top] == 3) f.sw |= 0x4100;
                            else if (std::isnan(v)) f.sw |= 0x0100;
                            else if (std::isinf(v)) f.sw |= 0x0500;
                            else if (v == 0) f.sw |= 0x4000;
                            else f.sw |= 0x0400;
                            return;
                        }
                    }
                    break;
                case 5: {
                    static const double k[7] = {1.0, 3.321928094887362, 1.4426950408889634, 3.141592653589793,
                                                0.3010299956639812, 0.6931471805599453, 0.0};
                    if (i < 7) { f.push(k[i]); return; }
                    break;
                }
                case 6:
                    switch (i) {
                        case 0: f.ST(0) = exp2(f.ST(0)) - 1.0; return;
                        case 1: { double x = f.ST(0); f.pop(); f.ST(0) = f.ST(0) * log2(x); return; }
                        case 2: f.ST(0) = tan(f.ST(0)); f.push(1.0); f.sw &= ~0x0400; return;
                        case 3: { double x = f.ST(0); f.pop(); f.ST(0) = atan2(f.ST(0), x); return; }
                        case 4: {
                            double v = f.ST(0);
                            int e = 0;
                            double mnt = frexp(v, &e);
                            f.ST(0) = (double)(e - 1);
                            f.push(mnt * 2);
                            return;
                        }
                        case 6: f.top = (f.top - 1) & 7; return;
                        case 7: f.top = (f.top + 1) & 7; return;
                    }
                    if (i == 5) {  // FPREM1
                        double a = f.ST(0), b = f.ST(1);
                        double q = nearbyint(a / b);
                        f.ST(0) = a - q * b;
                        int64_t qi = (int64_t)fabs(q);
                        f.sw &= ~0x4700;
                        if (qi & 1) f.sw |= 0x0200;
                        if (qi & 2) f.sw |= 0x4000;
                        if (qi & 4) f.sw |= 0x0100;
                        return;
                    }
                    break;
                case 7:
                    switch (i) {
                        case 0: {  // FPREM
                            double a = f.ST(0), b = f.ST(1);
                            double q = trunc(a / b);
                            f.ST(0) = fmod(a, b);
                            int64_t qi = (int64_t)fabs(q);
                            f.sw &= ~0x4700;
                            if (qi & 1) f.sw |= 0x0200;
                            if (qi & 2) f.sw |= 0x4000;
                            if (qi & 4) f.sw |= 0x0100;
                            return;
                        }
                        case 1: { double x = f.ST(0); f.pop(); f.ST(0) = f.ST(0) * log2(x + 1.0); return; }
                        case 2: f.ST(0) = sqrt(f.ST(0)); return;
                        case 3: { double x = f.ST(0); f.ST(0) = sin(x); f.push(cos(x)); f.sw &= ~0x0400; return; }
                        case 4: f.ST(0) = (double)fpuRound(f.ST(0)); return;
                        case 5: f.ST(0) = ldexp(f.ST(0), (int)trunc(f.ST(1))); return;
                        case 6: f.ST(0) = sin(f.ST(0)); f.sw &= ~0x0400; return;
                        case 7: f.ST(0) = cos(f.ST(0)); f.sw &= ~0x0400; return;
                    }
                    break;
            }
            break;
        case 2:
            if (m.reg == 5 && i == 1) { fpuCompare(f.ST(0), f.ST(1), false); f.pop(); f.pop(); return; }
            break;
        case 3:
            if (m.reg == 4) {
                if (i == 2) { f.sw &= 0x7f00; return; }   // FNCLEX
                if (i == 3) { f.reset(); return; }       // FNINIT
                return;                                   // FENI/FDISI/FSETPM
            }
            if (m.reg == 5 || m.reg == 6) { fpuCompare(f.ST(0), f.ST(i), true); return; }  // FUCOMI/FCOMI
            break;
        case 4: {
            int o = m.reg;
            if (o == 2 || o == 3) { fpuCompare(f.ST(0), f.ST(i), false); if (o == 3) f.pop(); return; }
            // DC: dest ST(i), src ST(0); reg 4/5 and 6/7 are swapped
            int map[8] = {0, 1, 0, 0, 5, 4, 7, 6};
            f.ST(i) = arith(map[o], f.ST(i), f.ST(0));
            return;
        }
        case 5:
            switch (m.reg) {
                case 0: f.tag[(f.top + i) & 7] = 3; return;
                case 2: f.ST(i) = f.ST(0); return;
                case 3: f.ST(i) = f.ST(0); f.pop(); return;
                case 4: fpuCompare(f.ST(0), f.ST(i), false); return;
                case 5: fpuCompare(f.ST(0), f.ST(i), false); f.pop(); return;
            }
            break;
        case 6: {
            int o = m.reg;
            if (o == 3 && i == 1) { fpuCompare(f.ST(0), f.ST(1), false); f.pop(); f.pop(); return; }
            if (o == 2 || o == 3) { fpuCompare(f.ST(0), f.ST(i), false); f.pop(); return; }
            int map[8] = {0, 1, 0, 0, 5, 4, 7, 6};
            f.ST(i) = arith(map[o], f.ST(i), f.ST(0));
            f.pop();
            return;
        }
        case 7:
            if (m.reg == 4 && i == 0) { setw(EAX, f.status()); return; }
            if (m.reg == 5 || m.reg == 6) { fpuCompare(f.ST(0), f.ST(i), true); f.pop(); return; }
            if (m.reg == 0) { f.tag[(f.top + i) & 7] = 3; f.pop(); return; }  // FFREEP
            break;
    }
    char b[64];
    snprintf(b, sizeof b, "unimplemented FPU reg op %02X %02X", op, 0xc0 | (m.reg << 3) | i);
    fault_(b);
}

}  // namespace cpu
