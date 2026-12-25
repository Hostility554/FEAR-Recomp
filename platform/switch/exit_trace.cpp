// Who ended the process. Every orderly exit on Switch goes through abort(), exit() or _exit(),
// and several libraries call them without printing anything: DXVK and OpenAL Soft are built with
// libstdc++ assertions (a failed bounds check is a bare abort()), libsupc++'s terminate() aborts
// silently, Rust's panic=abort (NAK, the NVK shader compiler) and libnx's pthread_exit() from a
// thread pthread did not create (exit(1)). The executable links with --wrap for all three (see
// switch.cmake), so the first call logs the calling thread, its native frame chain and, on a guest
// thread, the x86 context before the process goes down. FEAR 1 run 15: the game left 0.1 s after
// the first checkpoint save without a word, only the GPU's at-exit messages.
#include <switch.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cxxabi.h>
#include <typeinfo>

#include "recomp/host.h"

int main(int, char**);

extern "C" {
[[noreturn]] void __real_abort(void);
[[noreturn]] void __real_exit(int);
[[noreturn]] void __real__exit(int);
}

namespace {

std::atomic<int> g_reports{0};

// Native frame records (x29 chain) from `frame`, as main-relative return addresses: ELF address =
// main's address (`nm fear1.elf | grep " main$"`) + offset; addr2line -f -C names it.
void native_frames(uintptr_t fp, long long base, char* out, size_t size) {
    size_t used = 0;
    out[0] = 0;
    MemoryInfo region{};
    u32 page = 0;
    if (R_FAILED(svcQueryMemory(&region, &page, fp)) || !(region.perm & Perm_R)) return;
    const uintptr_t lo = region.addr, hi = region.addr + region.size;
    for (int k = 0; k < 48 && fp >= lo && fp + 16 <= hi && !(fp & 15) && used + 24 < size; ++k) {
        uintptr_t record[2];
        std::memcpy(record, reinterpret_cast<const void*>(fp), sizeof record);
        if (!record[1]) break;
        used += std::snprintf(out + used, size - used, " %+lld", (long long)record[1] - base);
        if (record[0] <= fp) break;
        fp = record[0];
    }
}

void report(const char* what, int code, void* frame) {
    const int n = g_reports.fetch_add(1);
    if (n >= 4) return;  // a report that itself ends in abort() must not recurse forever
    const long long base = (long long)(uintptr_t)&main;
    X86* cpu = rt::current_cpu();
    const Thread* self = threadGetSelf();
    char chain[1024];
    native_frames(uintptr_t(frame), base, chain, sizeof chain);
    if (n > 0) {
        rt::log("EXIT %s(%d) (exit already reported) frames:%s", what, code, chain);
        rt::log_drain();
        return;
    }
    rt::log("EXIT %s(%d) on %s thread (guest tid %u, handle %08X) - native frames, main-relative:%s", what, code,
            cpu ? "guest" : "host", rt::current_thread_id(), self ? unsigned(self->handle) : 0u, chain);
    if (std::type_info* t = abi::__cxa_current_exception_type())
        rt::log("EXIT   C++ exception in flight: %s", t->name());
    if (cpu) {
        const uint64_t ctx = rt::profile_indirect_context.load(std::memory_order_relaxed);
        char guest[256] = {};
        size_t used = 0;
        for (uint32_t k = 0, found = 0; k < 256 && found < 16 && used + 12 < sizeof guest; ++k) {
            const uint32_t a = cpu->esp + 4 * k;
            if (!rt::guest_span_backed(a, 4)) break;
            uint32_t v;
            std::memcpy(&v, rt::host_ptr(a), 4);
            if ((v >= 0x00401000u && v < 0x0059D000u) || (v >= 0x10000000u && v < 0x10C00000u)) {
                used += std::snprintf(guest + used, sizeof guest - used, " %08X", v);
                ++found;
            }
        }
        rt::log("EXIT   guest: last indirect call %08X from %08X; eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X ebp=%08X "
                "esi=%08X edi=%08X; return addresses on the stack:%s",
                uint32_t(ctx >> 32), uint32_t(ctx), cpu->eax, cpu->ecx, cpu->edx, cpu->ebx, cpu->esp, cpu->ebp, cpu->esi,
                cpu->edi, guest);
    }
    rt::log("EXIT   last import entered by any guest thread: %s from %08X", rt::g_last_import.load(),
            rt::g_last_import_ret.load());
    rt::log_drain();
    std::fflush(stderr);
}

}  // namespace

extern "C" {
[[noreturn]] void __wrap_abort(void) {
    report("abort", -1, __builtin_frame_address(0));
    __real_abort();
}
[[noreturn]] void __wrap_exit(int code) {
    report("exit", code, __builtin_frame_address(0));
    __real_exit(code);
}
[[noreturn]] void __wrap__exit(int code) {
    report("_exit", code, __builtin_frame_address(0));
    __real__exit(code);
}
}
