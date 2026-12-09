// Win32 environment for running the original 32-bit DUCKHUNT.EXE.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "cpu.h"

namespace emu {

// ---------------------------------------------------------------- guest address map
constexpr uint32_t MEM_SIZE = 192u << 20;
constexpr uint32_t TEB_ADDR = 0x00007000;
constexpr uint32_t PEB_ADDR = 0x00008000;
constexpr uint32_t SCRATCH = 0x00009000;     // command line, environment, misc strings (28 KB)
constexpr uint32_t RET_SENTINEL = 0x0000fff0;
constexpr uint32_t THUNK_BASE = 0x00010000;  // one 4-byte slot per native API function
constexpr uint32_t THUNK_SIZE = 0x00010000;
constexpr uint32_t STACK_LIMIT = 0x00100000;
constexpr uint32_t STACK_TOP = 0x00300000;   // 2 MB stack
constexpr uint32_t IMAGE_BASE = 0x00400000;
constexpr uint32_t HEAP_BASE = 0x00800000;   // everything above here is the shared heap

extern cpu::Memory* mem;
extern cpu::CPU* cpu;

void log(const char* fmt, ...);
void setLogFile(const std::string& path);
extern bool g_trace;  // log every API call

// ---------------------------------------------------------------- heap
uint32_t alloc(uint32_t size, bool zero = true);
void free(uint32_t addr);
uint32_t allocSize(uint32_t addr);  // 0 if not a live block
uint32_t realloc(uint32_t addr, uint32_t size);
bool resizeInPlace(uint32_t addr, uint32_t size);
uint32_t allocString(const std::string& s);

// ---------------------------------------------------------------- API thunks
struct Call {
    cpu::CPU& c;
    uint32_t a(int i) const { return c.arg(i); }
    int32_t i(int n) const { return (int32_t)c.arg(n); }
    std::string s(int n) const { return a(n) ? mem->str(a(n)) : std::string(); }
};
using ApiFn = std::function<uint32_t(Call&)>;
// argc < 0 means cdecl (caller pops)
uint32_t defineApi(const std::string& dll, const std::string& name, int argc, ApiFn fn);
uint32_t apiAddress(const std::string& dll, const std::string& name);  // 0 if unknown
// creates a thunk that is not exported by name (COM methods)
uint32_t defineThunk(const std::string& label, int argc, ApiFn fn);
void registerKernel32();
void registerUser32();
void registerGdi32();
void registerAdvapi32();
void registerWinmm();
void registerMss();
void registerDdraw();
void registerWinDirect();

void setLastError(uint32_t e);

// ---------------------------------------------------------------- PE image
struct Image {
    uint32_t base = IMAGE_BASE, size = 0, entry = 0;
    uint32_t rsrc = 0, rsrcSize = 0;
    std::string path;  // DOS path
};
extern Image g_image;
bool loadPE(const std::string& hostPath, const std::string& dosPath, std::string& err);
// resource lookup: returns guest address and size of the data, 0 if missing
uint32_t findResource(uint32_t type, uint32_t name, uint32_t* size);

// ---------------------------------------------------------------- handles
enum class HType { None, File, Find, Window, DC, Bitmap, Palette, Brush, Pen, Font, Region, RegKey, Module, Heap, Event, Icon, Cursor, Other };
struct Object {
    HType type = HType::None;
    virtual ~Object() = default;
};
uint32_t addHandle(std::shared_ptr<Object> o, HType t);
std::shared_ptr<Object> getHandle(uint32_t h);
template <class T> std::shared_ptr<T> handleAs(uint32_t h) { return std::dynamic_pointer_cast<T>(getHandle(h)); }
void closeHandle(uint32_t h);

// ---------------------------------------------------------------- run loop hooks
uint64_t nowMs();           // emulated Windows tick count
void pump();                // host events + guest sound callbacks (only from inside an API call)
void pumpHost();            // host events + display only (safe at any time)
bool quitRequested();
void requestQuit(int code);
int exitCode();

// GDI / display hooks used by DirectDraw and USER
void presentFrame(const uint8_t* pixels, int pitch, int w, int h, const uint32_t* palette);  // 8-bit frame
void presentFrameRGB(const uint32_t* argb, int w, int h);

}  // namespace emu
