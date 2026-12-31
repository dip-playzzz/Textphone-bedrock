// TextPhone probe 0.0.1: log-only test for Minecraft 1.26.71.01 (arm64).
// Watches the TextPacket virtual functions. It changes no game data.
#include <pl/Mod.hpp>
#include <android/log.h>
#include <link.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace {
constexpr uintptr_t kTable = 0x13cf4f08;  // slot 0 = getName
constexpr uintptr_t kExpected[9] = {0xcd96cc4, 0xcd97808, 0xc37aea4, 0xcd96ce4, 0xcd96ec8,
                                    0xcd9745c, 0xcd96ed8, 0xc37b2f4, 0xcd977f8};
uintptr_t gOriginal[9];
uintptr_t* gSlots = nullptr;
std::atomic<int> gCount[9];
std::mutex gLogLock;

void logLine(const char* format, ...) {
    char text[768];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    __android_log_write(ANDROID_LOG_INFO, "TextPhone", text);
    std::lock_guard lock(gLogLock);
    static std::string path = [] {
        char package[128] = {};
        if (FILE* f = fopen("/proc/self/cmdline", "r")) {
            fread(package, 1, sizeof package - 1, f);
            fclose(f);
        }
        return "/sdcard/Android/data/" + std::string(package) + "/files/textphone-probe.log";
    }();
    if (FILE* f = fopen(path.c_str(), "a")) {
        fprintf(f, "%s\n", text);
        fclose(f);
    }
}

// Reads memory without crashing on a bad pointer.
bool safeRead(uintptr_t from, void* to, size_t size) {
    iovec local{to, size}, remote{reinterpret_cast<void*>(from), size};
    return syscall(SYS_process_vm_readv, getpid(), &local, 1, &remote, 1, 0) == static_cast<long>(size);
}

void dump(const char* label, uintptr_t address, size_t size) {
    for (size_t at = 0; at < size; at += 16) {
        unsigned char b[16];
        if (!safeRead(address + at, b, 16)) return;
        char hex[49], ascii[17] = {};
        for (int i = 0; i < 16; ++i) {
            snprintf(hex + i * 3, 4, "%02x ", b[i]);
            ascii[i] = (b[i] >= 32 && b[i] < 127) ? b[i] : '.';
        }
        logLine("%s+%03zx %s|%s|", label, at, hex, ascii);
    }
}
}  // namespace

extern "C" uintptr_t tpBefore(uint64_t slot) { return gOriginal[slot]; }

extern "C" void tpAfter(uint64_t slot, uintptr_t packet) {
    int n = gCount[slot].fetch_add(1);
    if (n >= 6) return;
    logLine("=== slot %llu call %d packet %lx", (unsigned long long)slot, n, packet);
    dump("obj", packet, 0xC0);
    for (size_t at = 0; at < 0xC0; at += 8) {
        uintptr_t p = 0;
        unsigned char peek[4];
        if (safeRead(packet + at, &p, 8) && p > 0x10000 && safeRead(p, peek, 4) && peek[0] >= 32 && peek[0] < 127) {
            char label[16];
            snprintf(label, sizeof label, "ptr%03zx", at);
            dump(label, p, 0x40);
        }
    }
}

// Keeps every argument register (including x8) intact around the original call.
asm(R"(
.text
.macro TPSTUB n
.global tpStub\n
.hidden tpStub\n
tpStub\n:
    mov x16, #\n
    b tpCommon
.endm
TPSTUB 1
TPSTUB 2
TPSTUB 3
TPSTUB 4
TPSTUB 5
TPSTUB 6
TPSTUB 7
TPSTUB 8

.macro TPARGS op
    \op x0, x1, [sp, #16]
    \op x2, x3, [sp, #32]
    \op x4, x5, [sp, #48]
    \op x6, x7, [sp, #64]
    \op q0, q1, [sp, #96]
    \op q2, q3, [sp, #128]
    \op q4, q5, [sp, #160]
    \op q6, q7, [sp, #192]
.endm

tpCommon:
    .cfi_startproc
    stp x29, x30, [sp, #-240]!
    .cfi_def_cfa_offset 240
    .cfi_offset x29, -240
    .cfi_offset x30, -232
    mov x29, sp
    TPARGS stp
    str x8, [sp, #80]
    str x16, [sp, #224]
    mov x0, x16
    bl tpBefore
    mov x17, x0
    TPARGS ldp
    ldr x8, [sp, #80]
    blr x17
    stp x0, x1, [sp, #32]
    stp q0, q1, [sp, #96]
    stp q2, q3, [sp, #128]
    ldr x0, [sp, #224]
    ldr x1, [sp, #16]
    bl tpAfter
    ldp x0, x1, [sp, #32]
    ldp q0, q1, [sp, #96]
    ldp q2, q3, [sp, #128]
    ldp x29, x30, [sp], #240
    .cfi_restore x29
    .cfi_restore x30
    .cfi_def_cfa_offset 0
    ret
    .cfi_endproc
)");

extern "C" void tpStub1(), tpStub2(), tpStub3(), tpStub4(), tpStub5(), tpStub6(), tpStub7(), tpStub8();

namespace {
bool write(int slot, uintptr_t value) {
    uintptr_t page = reinterpret_cast<uintptr_t>(gSlots + slot) & ~(uintptr_t)(sysconf(_SC_PAGESIZE) - 1);
    size_t size = sysconf(_SC_PAGESIZE);
    if (mprotect(reinterpret_cast<void*>(page), size, PROT_READ | PROT_WRITE)) return false;
    __atomic_store_n(gSlots + slot, value, __ATOMIC_SEQ_CST);
    mprotect(reinterpret_cast<void*>(page), size, PROT_READ);
    return true;
}

void install() {
    uintptr_t base = 0;
    for (int i = 0; i < 600 && !base; ++i) {
        dl_iterate_phdr([](dl_phdr_info* info, size_t, void* out) {
            if (!info->dlpi_name || !strstr(info->dlpi_name, "libminecraftpe.so")) return 0;
            *static_cast<uintptr_t*>(out) = info->dlpi_addr;
            return 1;
        }, &base);
        if (!base) usleep(100000);
    }
    if (!base) return logLine("libminecraftpe.so not found");
    sleep(3);  // let relocation finish
    gSlots = reinterpret_cast<uintptr_t*>(base + kTable);
    void (*stubs[9])() = {nullptr, tpStub1, tpStub2, tpStub3, tpStub4, tpStub5, tpStub6, tpStub7, tpStub8};
    for (int i = 0; i < 9; ++i) {
        uintptr_t value = 0;
        if (!safeRead(reinterpret_cast<uintptr_t>(gSlots + i), &value, 8) || value != base + kExpected[i])
            return logLine("wrong game version (slot %d), nothing changed", i);
        gOriginal[i] = value;
    }
    for (int i = 1; i < 9; ++i)
        if (!write(i, reinterpret_cast<uintptr_t>(stubs[i]))) logLine("could not watch slot %d", i);
    logLine("probe ready");
}

class TextPhone {
public:
    static TextPhone& instance() {
        static TextPhone mod;
        return mod;
    }
    bool load(pl::mod::ModContext&) { return true; }
    bool enable(pl::mod::ModContext&) {
        static std::once_flag once;
        std::call_once(once, [] { std::thread(install).detach(); });
        return true;
    }
    bool disable(pl::mod::ModContext&) { return true; }
    bool unload(pl::mod::ModContext&) { return false; }  // stubs must stay loaded
};
}  // namespace

PL_REGISTER_MOD(TextPhone, TextPhone::instance())
