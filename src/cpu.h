// x86 interpreter for 32-bit flat-model Windows 95 programs (i486 integer set + x87 FPU).
// Forked from the 16-bit interpreter in The Yukon Trail port.
#pragma once
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace cpu {

enum { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };
enum { ES, CS, SS, DS, FS, GS };

enum : uint32_t {
    F_CF = 1u << 0, F_PF = 1u << 2, F_AF = 1u << 4, F_ZF = 1u << 6, F_SF = 1u << 7,
    F_TF = 1u << 8, F_IF = 1u << 9, F_DF = 1u << 10, F_OF = 1u << 11,
};

// Flat guest address space. Guest address 0 maps to ram[0]; nothing is paged.
struct Memory {
    std::vector<uint8_t> ram;
    uint32_t size;
    explicit Memory(uint32_t bytes) : ram(bytes, 0), size(bytes) {}

    uint8_t* ptr(uint32_t a) { return &ram[a]; }
    bool valid(uint32_t a, uint32_t n = 1) const { return a < size && n <= size - a; }

    uint8_t rb(uint32_t a) const { return a < size ? ram[a] : 0xff; }
    uint16_t rw(uint32_t a) const {
        if (a < size - 1) { uint16_t v; memcpy(&v, &ram[a], 2); return v; }
        return rb(a) | (rb(a + 1) << 8);
    }
    uint32_t rd(uint32_t a) const {
        if (a < size - 3) { uint32_t v; memcpy(&v, &ram[a], 4); return v; }
        return rw(a) | ((uint32_t)rw(a + 2) << 16);
    }
    void wb(uint32_t a, uint8_t v) { if (a < size) ram[a] = v; }
    void ww(uint32_t a, uint16_t v) {
        if (a < size - 1) memcpy(&ram[a], &v, 2);
        else { wb(a, (uint8_t)v); wb(a + 1, (uint8_t)(v >> 8)); }
    }
    void wd(uint32_t a, uint32_t v) {
        if (a < size - 3) memcpy(&ram[a], &v, 4);
        else { ww(a, (uint16_t)v); ww(a + 2, (uint16_t)(v >> 16)); }
    }
    std::string str(uint32_t a, size_t max = 4096) const {
        std::string s;
        while (a < size && ram[a] && s.size() < max) s += (char)ram[a++];
        return s;
    }
    void wstr(uint32_t a, const std::string& s) {
        for (size_t i = 0; i < s.size(); i++) wb(a + (uint32_t)i, (uint8_t)s[i]);
        wb(a + (uint32_t)s.size(), 0);
    }
    void read(uint32_t a, void* dst, uint32_t n) const {
        if (valid(a, n)) memcpy(dst, &ram[a], n);
        else for (uint32_t i = 0; i < n; i++) ((uint8_t*)dst)[i] = rb(a + i);
    }
    void write(uint32_t a, const void* src, uint32_t n) {
        if (valid(a, n)) memcpy(&ram[a], src, n);
        else for (uint32_t i = 0; i < n; i++) wb(a + i, ((const uint8_t*)src)[i]);
    }
};

struct SegReg {
    uint16_t sel = 0;
    uint32_t base = 0;
};

class CPU;
// Called when EIP enters the API thunk range [trapBase, trapBase + trapSize).
using TrapFn = std::function<void(CPU&, uint32_t addr)>;
using IntFn = std::function<bool(CPU&, uint8_t vec)>;

struct FPU {
    double st[8] = {};
    uint8_t tag[8] = {3, 3, 3, 3, 3, 3, 3, 3};  // 0 valid, 3 empty
    int top = 0;
    uint16_t cw = 0x037f, sw = 0;
    double& ST(int i) { return st[(top + i) & 7]; }
    void push(double v) { top = (top - 1) & 7; st[top] = v; tag[top] = 0; }
    double pop() { double v = st[top]; tag[top] = 3; top = (top + 1) & 7; return v; }
    uint16_t status() const { return (uint16_t)((sw & ~0x3800) | ((top & 7) << 11)); }
    uint16_t tagword() const {
        uint16_t t = 0;
        for (int i = 0; i < 8; i++) t |= (tag[i] & 3) << (2 * i);
        return t;
    }
    void reset() { cw = 0x037f; sw = 0; top = 0; for (auto& t : tag) t = 3; }
};

class CPU {
public:
    explicit CPU(Memory& m) : mem(m) {}

    Memory& mem;
    uint32_t r[8] = {};
    uint32_t eip = 0;
    uint32_t flags = 0x0202;
    SegReg s[6];
    FPU fpu;

    std::vector<uint32_t> selBase = std::vector<uint32_t>(8192, 0);  // LDT/GDT bases by selector index
    uint32_t trapBase = 0, trapSize = 0;  // API thunk range
    uint32_t returnAddr = 0;              // sentinel return address for native -> guest calls
    TrapFn trap;
    IntFn interrupt;
    bool halted = false;
    std::string fault;         // set on fatal emulation error
    uint64_t icount = 0;
    int depth = 0;

    // register helpers
    uint16_t ax() const { return (uint16_t)r[EAX]; }
    uint16_t bx() const { return (uint16_t)r[EBX]; }
    uint16_t cx() const { return (uint16_t)r[ECX]; }
    uint16_t dx() const { return (uint16_t)r[EDX]; }
    uint16_t si() const { return (uint16_t)r[ESI]; }
    uint16_t di() const { return (uint16_t)r[EDI]; }
    uint16_t bp() const { return (uint16_t)r[EBP]; }
    void setw(int reg, uint16_t v) { r[reg] = (r[reg] & 0xffff0000u) | v; }

    void loadSeg(int sr, uint16_t sel) {
        s[sr].sel = sel;
        s[sr].base = selBase[sel >> 3];
    }

    // stack (always 32-bit, flat)
    void push16(uint16_t v) { r[ESP] -= 2; mem.ww(r[ESP], v); }
    uint16_t pop16() { uint16_t v = mem.rw(r[ESP]); r[ESP] += 2; return v; }
    void push32(uint32_t v) { r[ESP] -= 4; mem.wd(r[ESP], v); }
    uint32_t pop32() { uint32_t v = mem.rd(r[ESP]); r[ESP] += 4; return v; }
    uint32_t arg(int i) const { return mem.rd(r[ESP] + 4 + 4 * i); }  // stdcall/cdecl argument at a thunk

    // Run until halted or faulted.
    void run();
    // Call a guest function with stdcall/cdecl args; returns EAX. Re-entrant.
    uint32_t call(uint32_t fn, std::initializer_list<uint32_t> args);

    std::string where() const;
    std::function<void(const std::string&)> log;
    std::function<void()> periodic;  // called every ~1M instructions
    void step();

private:
    // decode state
    int segov = -1;
    bool op32 = true, ad32 = true;
    int rep = 0;  // 0 none, 1 REPE/REP, 2 REPNE
    uint32_t startEip = 0;

    uint8_t fetch8() { return mem.rb(eip++); }
    uint16_t fetch16() { uint16_t v = mem.rw(eip); eip += 2; return v; }
    uint32_t fetch32() { uint32_t v = mem.rd(eip); eip += 4; return v; }

    struct ModRM {
        int mod, reg, rm;
        bool isReg;
        int seg;
        uint32_t off;
    };
    ModRM decodeModRM();
    uint32_t ea(const ModRM& m) const { return s[m.seg].base + m.off; }

    uint8_t rm8(const ModRM& m);
    uint16_t rm16(const ModRM& m);
    uint32_t rm32(const ModRM& m);
    void wrm8(const ModRM& m, uint8_t v);
    void wrm16(const ModRM& m, uint16_t v);
    void wrm32(const ModRM& m, uint32_t v);
    uint32_t rmv(const ModRM& m) { return op32 ? rm32(m) : rm16(m); }
    void wrmv(const ModRM& m, uint32_t v) { if (op32) wrm32(m, v); else wrm16(m, (uint16_t)v); }

    uint8_t reg8(int i) const { return i < 4 ? (uint8_t)r[i] : (uint8_t)(r[i - 4] >> 8); }
    void setreg8(int i, uint8_t v) {
        if (i < 4) r[i] = (r[i] & 0xffffff00u) | v;
        else r[i - 4] = (r[i - 4] & 0xffff00ffu) | ((uint32_t)v << 8);
    }
    uint32_t regv(int i) const { return op32 ? r[i] : (r[i] & 0xffff); }
    void setregv(int i, uint32_t v) { if (op32) r[i] = v; else setw(i, (uint16_t)v); }

    void pushv(uint32_t v) { if (op32) push32(v); else push16((uint16_t)v); }
    uint32_t popv() { return op32 ? pop32() : pop16(); }

    // flags
    bool cond(int cc) const;
    void setSZP(uint32_t v, int bits);
    uint32_t alu(int op, uint32_t a, uint32_t b, int bits);
    uint32_t incdec(bool dec, uint32_t a, int bits);
    uint32_t shift(int op, uint32_t v, unsigned cnt, int bits);
    void grp3(const ModRM& m, int bits);
    void strop(uint8_t op);
    void doInt(uint8_t vec);
    void op0F();
    void fpuOp(uint8_t op, int segOverride);
    void fault_(const char* msg);

    // FPU helpers
    double fpuReadMem(const ModRM& m, int kind);
    void fpuWriteMem(const ModRM& m, int kind, double v);
    void fpuCompare(double a, double b, bool setEflags);
    int64_t fpuRound(double v) const;
};

double ext80ToDouble(const uint8_t* p);
void doubleToExt80(double v, uint8_t* p);

}  // namespace cpu
