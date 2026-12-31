// TextPhone 0.3.0: phone UI, receive, experimental send for Minecraft 1.26.71.01 (arm64).
// Watches the TextPacket virtual functions. It changes no game data.
#include <pl/Mod.hpp>
#include <jni.h>
#include <dlfcn.h>
#include "Dex.hpp"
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
constexpr uintptr_t kCommandTable = 0x13ca25d0;
constexpr uintptr_t kCommand[9] = {0xbe8ed70, 0xbe8f8b4, 0xc37aea4, 0xbe8ed90, 0xbe8ef74,
                                   0xbe8f508, 0xbe8ef84, 0xc37b2f4, 0xbe8f8a4};
uintptr_t gOriginal[18];
uintptr_t gBase = 0;
JavaVM* gVm = nullptr;
jclass gPhone = nullptr;
jmethodID gReceive = nullptr;
uintptr_t* gSlots = nullptr;
std::atomic<int> gCount[18];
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

// Reads an Android libc++ std::string, short or long form.
bool readString(uintptr_t at, std::string& out) {
    unsigned char raw[24];
    if (!safeRead(at, raw, sizeof raw)) return false;
    size_t size = raw[0] >> 1;
    uintptr_t data = at + 1;
    if (raw[0] & 1) {
        memcpy(&size, raw + 8, 8);
        memcpy(&data, raw + 16, 8);
    }
    if (size > 1024) return false;
    out.resize(size);
    return size == 0 || safeRead(data, out.data(), size);
}

JNIEnv* environment() {
    JNIEnv* env = nullptr;
    if (!gVm) return nullptr;
    if (gVm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK &&
        gVm->AttachCurrentThreadAsDaemon(&env, nullptr) != JNI_OK) return nullptr;
    return env;
}

jbyteArray bytes(JNIEnv* env, const void* data, size_t size) {
    jbyteArray array = env->NewByteArray(size);
    env->SetByteArrayRegion(array, 0, size, static_cast<const jbyte*>(data));
    return array;
}

void deliver(uintptr_t packet) {
    unsigned char type = 0;
    std::string from, text;
    if (!gReceive || !safeRead(packet + 0x88, &type, 1) || type != 7) return;
    if (!readString(packet + 0x90, from) || !readString(packet + 0xa8, text)) return;
    if (text.rfind("#phone ", 0) != 0) return;
    JNIEnv* env = environment();
    if (!env || env->PushLocalFrame(8)) return;
    env->CallStaticVoidMethod(gPhone, gReceive, bytes(env, from.data(), from.size()),
                              bytes(env, text.data() + 7, text.size() - 7));
    env->ExceptionClear();
    env->PopLocalFrame(nullptr);
}

// ---- Sending: reuse the last /msg packet you typed, with new text ----
constexpr uintptr_t kSendSlot = 0x13cc0aa0, kSend = 0xc3c3290, kCommandVtable = 0x13ca25b8;
using SendFn = void (*)(void*, void*);
SendFn gSend = nullptr;
std::mutex gSendLock;
void* gSender = nullptr;
alignas(16) unsigned char gTemplate[0x200];
std::string gPending;

void sendDetour(void* sender, void* packet) {
    std::string queued;
    alignas(16) unsigned char copy[0x200];
    {
        std::lock_guard lock(gSendLock);
        uintptr_t table = 0;
        std::string command;
        auto address = reinterpret_cast<uintptr_t>(packet);
        if (safeRead(address, &table, 8) && table == gBase + kCommandVtable &&
            readString(address + 0x30, command) && command.rfind("/msg ", 0) == 0) {
            memset(gTemplate, 0, sizeof gTemplate);
            if (safeRead(address, gTemplate, 0xC0)) {
                if (!gSender) logLine("send ready");
                gSender = sender;
            }
        }
        if (!gPending.empty() && sender == gSender) {
            queued.swap(gPending);
            memcpy(copy, gTemplate, sizeof copy);
        }
    }
    gSend(sender, packet);
    if (queued.empty()) return;
    // Long-form libc++ string at +0x30: even capacity with the long bit, size, data.
    uintptr_t fields[3] = {((queued.size() + 2) & ~size_t(1)) | 1, queued.size(),
                           reinterpret_cast<uintptr_t>(queued.c_str())};
    memcpy(copy + 0x30, fields, sizeof fields);
    logLine("sending from phone");
    gSend(sender, copy);
}

jboolean nativeSend(JNIEnv* env, jclass, jbyteArray command) {
    std::lock_guard lock(gSendLock);
    if (!gSender || !gPending.empty()) return JNI_FALSE;
    gPending.resize(env->GetArrayLength(command));
    env->GetByteArrayRegion(command, 0, gPending.size(), reinterpret_cast<jbyte*>(gPending.data()));
    return JNI_TRUE;
}

bool startUi() {
    if (!gVm) {
        void* lib = dlopen("libnativehelper.so", RTLD_NOW);
        auto get = lib ? reinterpret_cast<jint (*)(JavaVM**, jsize, jsize*)>(dlsym(lib, "JNI_GetCreatedJavaVMs")) : nullptr;
        jsize count = 0;
        if (!get || get(&gVm, 1, &count) != JNI_OK || !count) return false;
    }
    JNIEnv* env = environment();
    if (!env || env->PushLocalFrame(32)) return false;
    bool ok = false;
    do {
        jclass loaders = env->FindClass("java/lang/ClassLoader");
        jobject parent = env->CallStaticObjectMethod(loaders,
            env->GetStaticMethodID(loaders, "getSystemClassLoader", "()Ljava/lang/ClassLoader;"));
        jclass dex = env->FindClass("dalvik/system/InMemoryDexClassLoader");
        jobject buffer = env->NewDirectByteBuffer(const_cast<unsigned char*>(kDex), sizeof kDex);
        jobject loader = env->NewObject(dex,
            env->GetMethodID(dex, "<init>", "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V"), buffer, parent);
        if (env->ExceptionCheck()) break;
        jobject found = env->CallObjectMethod(loader,
            env->GetMethodID(loaders, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;"),
            env->NewStringUTF("textphone.Phone"));
        if (env->ExceptionCheck() || !found) break;
        gPhone = static_cast<jclass>(env->NewGlobalRef(found));
        JNINativeMethod method{const_cast<char*>("send"), const_cast<char*>("([B)Z"), reinterpret_cast<void*>(nativeSend)};
        if (env->RegisterNatives(gPhone, &method, 1) != JNI_OK) break;
        env->CallStaticVoidMethod(gPhone, env->GetStaticMethodID(gPhone, "start", "()V"));
        if (env->ExceptionCheck()) break;
        gReceive = env->GetStaticMethodID(gPhone, "receive", "([B[B)V");
        ok = gReceive != nullptr;
    } while (false);
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
    env->PopLocalFrame(nullptr);
    return ok;
}
}  // namespace

extern "C" uintptr_t tpBefore(uint64_t slot) { return gOriginal[slot]; }

extern "C" void tpAfter(uint64_t slot, uintptr_t packet) {
    if (slot == 3) return deliver(packet);  // incoming chat
    if (slot < 9) return;
    int n = gCount[slot].fetch_add(1);
    if (n >= 3) return;
    logLine("=== slot %llu call %d packet %lx", (unsigned long long)slot, n, packet);
    // Return addresses (as library offsets) show which functions led here.
    auto fp = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
    for (int depth = 0; depth < 24 && fp; ++depth) {
        uintptr_t frame[2];
        if (!safeRead(fp, frame, sizeof frame)) break;
        uintptr_t offset = frame[1] - gBase;
        if (offset < 0x14000000) logLine("trace slot %llu #%d +0x%lx", (unsigned long long)slot, depth, offset);
        if (frame[0] <= fp) break;
        fp = frame[0];
    }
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
TPSTUB 9
TPSTUB 10
TPSTUB 11
TPSTUB 12
TPSTUB 13
TPSTUB 14
TPSTUB 15
TPSTUB 16
TPSTUB 17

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

extern "C" void tpStub1(), tpStub2(), tpStub3(), tpStub4(), tpStub5(), tpStub6(), tpStub7(), tpStub8(), tpStub9(), tpStub10(), tpStub11(), tpStub12(), tpStub13(), tpStub14(), tpStub15(), tpStub16(), tpStub17();

namespace {
bool write(uintptr_t* slot, uintptr_t value) {
    size_t size = sysconf(_SC_PAGESIZE);
    void* page = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(slot) & ~(size - 1));
    if (mprotect(page, size, PROT_READ | PROT_WRITE)) return false;
    __atomic_store_n(slot, value, __ATOMIC_SEQ_CST);
    mprotect(page, size, PROT_READ);
    return true;
}

bool watch(uintptr_t base, uintptr_t table, const uintptr_t* expected, int first) {
    auto* slots = reinterpret_cast<uintptr_t*>(base + table);
    void (*stubs[18])() = {nullptr, tpStub1, tpStub2, tpStub3, tpStub4, tpStub5, tpStub6, tpStub7, tpStub8,
        tpStub9, tpStub10, tpStub11, tpStub12, tpStub13, tpStub14, tpStub15, tpStub16, tpStub17};
    for (int i = 0; i < 9; ++i) {
        uintptr_t value = 0;
        if (!safeRead(reinterpret_cast<uintptr_t>(slots + i), &value, 8) || value != base + expected[i]) return false;
        gOriginal[first + i] = value;
    }
    // Text: only the incoming slot. Commands: every slot after getName, for logging.
    for (int i = 1; i < 9; ++i)
        if (first ? true : i == 3)
            if (!write(slots + i, reinterpret_cast<uintptr_t>(stubs[first + i]))) return false;
    return true;
}

void hookSend(uintptr_t base) {
    auto* slot = reinterpret_cast<uintptr_t*>(base + kSendSlot);
    uintptr_t value = 0;
    if (!safeRead(reinterpret_cast<uintptr_t>(slot), &value, 8) || value != base + kSend) return logLine("send hook: wrong version");
    gSend = reinterpret_cast<SendFn>(value);
    logLine(write(slot, reinterpret_cast<uintptr_t>(sendDetour)) ? "send hook installed" : "send hook failed");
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
    gBase = base;
    sleep(3);
    bool ui = false;
    for (int i = 0; i < 30 && !(ui = startUi()); ++i) sleep(1);
    logLine(ui ? "phone ready" : "phone UI failed");
    logLine(watch(base, kTable, kExpected, 0) ? "receiving" : "receive hook failed");
    hookSend(base);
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
