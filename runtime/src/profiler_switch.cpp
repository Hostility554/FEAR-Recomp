// CPU accounting and optional diagnostic sampling for guest threads. Native
// instruction sampling briefly pauses one selected guest worker. Optional
// frame-chain sampling stays inside its registered readable stack mapping.
// The native compiler/driver threads are not
// registered here; DXVK counters report that side separately.
#include "recomp/host.h"
#include "recomp/pc_sampling.h"
#include "recomp/native_stack_walk.h"
#include <cstring>
#include <cstdio>
#include <string>
#if defined(__SWITCH__)
#include <switch.h>
#include <array>
#include <atomic>
#include <mutex>
#include <map>
#include <vector>
#include <algorithm>
#include <cstdlib>

int main(int, char**);

namespace rt {
std::atomic<bool> profile_indirect_enabled{false};
std::atomic<bool> profile_frame_pulse{false};
std::atomic<uint64_t> g_first_draw_ns{0};
thread_local std::atomic<uint64_t> profile_indirect_context{0};
namespace {
struct Tracked { Handle handle = 0; uint32_t guest_id = 0, entry = 0; u64 ticks = 0, affinity = 0, stack_lo = 0, stack_hi = 0; s32 preferred = 0; Result affinity_rc = 0; bool have = false; std::atomic<uint64_t>* context = nullptr; };
std::array<Tracked, 128> tracked;
std::mutex mutex;
std::atomic<bool> enabled{false};
bool pc_enabled = false, stack_enabled = false;
uint32_t pc_tid = 264;
struct PcResult {
    sampling::CaptureResult calls{};
    u64 pc = 0, lr = 0, ticks = 0;
    std::array<uint64_t, 12> frames{};
    std::size_t depth = 0;
    bool found = false;
};
PcResult sample_pc() {
    PcResult out;
    ThreadContext context{};
    // Hold the registry lock to pin the original pthread handle until resumed.
    // Target register/unregister cannot own this mutex while we hold it.
    std::lock_guard guard(mutex);
    for (const auto& t : tracked) if (t.handle && t.guest_id == pc_tid) {
        out.found = true;
        const u64 start = armGetSystemTick();
        out.calls = sampling::capture(
            [&] { return svcSetThreadActivity(t.handle, ThreadActivity_Paused); },
            [&] {
                const Result rc = svcGetThreadContext3(&context, t.handle);
                if (R_SUCCEEDED(rc) && stack_enabled && threadContextIsAArch64(&context))
                    out.depth = sampling::walk_native_frames(context.fp, context.sp, t.stack_lo, t.stack_hi, out.frames,
                        [](u64 fp, uint64_t& previous, uint64_t& link) {
                            uint64_t record[2];
                            std::memcpy(record, reinterpret_cast<const void*>(uintptr_t(fp)), sizeof(record));
                            previous = record[0]; link = record[1]; return true;
                        });
                return rc;
            },
            [&] { return svcSetThreadActivity(t.handle, ThreadActivity_Runnable); });
        out.ticks = armGetSystemTick() - start;
        if (out.calls.suspended && R_FAILED(out.calls.resume)) {
            // Never continue with a worker left paused. Avoid userspace logging:
            // the stopped worker could own its locks. Request a kernel dump.
            svcBreak(BreakReason_Panic, uintptr_t(&out.calls.resume), sizeof(out.calls.resume));
            svcExitProcess();
        }
        out.pc = context.pc.x; out.lr = context.lr;
        break;
    }
    return out;
}
::Thread profiler;
bool startup_only = false;
// FEAR1_CRASH_HUNT=1: during the 20 s boot window, sample the main guest thread's host PC/LR every 10 ms and log
// each sample (main-relative, for addr2line on the matching ELF). The last line before a silent death is the crash.
bool crash_hunt = false;
// FEAR1_CRASH_HUNT=2: never pause the thread (no svcSetThreadActivity); log only the guest registers and the
// return addresses on the guest stack, read racily from memory.
bool hunt_guest_only = false;
long long hunt_interval_ns = 50000000ll;  // FEAR1_HUNT_MS
unsigned hunt_seconds = 90;               // FEAR1_HUNT_SECONDS
alignas(0x1000) unsigned char stack[0x10000];
u32 tick_info() { return hosversionAtLeast(13, 0, 0) ? InfoType_ThreadTickCount : InfoType_ThreadTickCountDeprecated; }
#if defined(__SWITCH2__)
// Reuse the startup sampler and its registered TLS pointer. Briefly publish
// indirect targets for about 16 ms per second, without pausing any worker.
// These are inclusive wall samples, not instruction or CPU cycle counts.
void sample_gameplay(uint32_t main_tid) {
    // Explicit opt-in now that the update and draw passes have direct timers.
    if (!main_tid || !std::getenv("FEAR1_FRAME_SAMPLES") || std::getenv("FEAR1_NO_FRAME_SAMPLES") ||
        std::getenv("FEAR1_TRACE_LOAD") || std::getenv("FEAR1_TRACE_FIRE")) return;
    constexpr unsigned bursts = 15, samples = 16;
    uint32_t jitter = uint32_t(armGetSystemTick());
    // Allow the opening movies and first load to finish.
    svcSleepThread(70000000000ll);
    profile_frame_pulse.store(true, std::memory_order_release);
    for (unsigned window = 0; window < 240; ++window) {
        std::map<uint64_t, unsigned> counts, before;
        unsigned used = 0, pre = 0;
        for (unsigned i = 0; i < bursts; ++i) {
            jitter = jitter * 1664525u + 1013904223u;
            svcSleepThread(860000000ll + jitter % 240000001u);
            std::array<uint64_t, samples> batch{};
            std::array<bool, samples> early{};
            profile_indirect_enabled.store(true, std::memory_order_release);
            for (unsigned j=0; j<samples; ++j) {
                svcSleepThread(1000000ll);
                std::lock_guard guard(mutex);
                for (const auto& t : tracked) {
                    if (t.handle && t.guest_id == main_tid && t.context) {
                        batch[j] = t.context->load(std::memory_order_relaxed);
                        early[j] = !g_first_draw_ns.load(std::memory_order_relaxed);
                        break;
                    }
                }
            }
            profile_indirect_enabled.store(false, std::memory_order_release);
            for (unsigned j=0; j<samples; ++j) if (batch[j]) {
                ++counts[batch[j]]; ++used;
                if (early[j]) { ++before[batch[j]]; ++pre; }
            }
        }
        if (!used) break;
        const auto summarize = [](const auto& histogram, size_t limit) {
            std::vector<std::pair<unsigned,uint64_t>> top;
            for (auto [key,n] : histogram) top.emplace_back(n,key);
            std::sort(top.rbegin(),top.rend());
            std::string line;
            for (size_t i=0; i < top.size() && i < limit; ++i) {
                const auto [n,key] = top[i];
                char item[40];
                std::snprintf(item, sizeof(item), " %08X@%08X=%u", uint32_t(key >> 32), uint32_t(key), n);
                line += item;
            }
            return line;
        };
        const auto line=summarize(counts,8);
        const auto early_line=summarize(before,5);
        log("frame-sample: t%u observed=%u/%u target@caller%s pre-draw=%u%s", main_tid, used, samples*bursts, line.c_str(), pre, early_line.c_str());
    }
    profile_frame_pulse.store(false, std::memory_order_release);
}
#endif
void run(void*) {
    u64 last = armGetSystemTick();
    const bool indirect = profile_indirect_enabled.load();
    const u64 begin = last;
    u64 last_report = last;
    // Wall samples of the innermost active indirect call, not instruction PC
    // or self CPU samples. No target thread is paused or inspected unsafely.
    std::map<std::pair<uint32_t, uint64_t>, uint32_t> contexts;
    std::map<std::pair<u64,u64>, uint32_t> pcs;
    std::map<std::array<u64, 14>, uint32_t> stacks;
    uint32_t stack_samples = 0;
    u64 pc_ticks = 0; uint32_t pc_samples = 0, pc_failed = 0;
    Result first_pc_error = 0;
    uint32_t jitter = uint32_t(last);
    for (;;) {
        // Jitter around 20Hz to avoid locking onto a fixed phase of a frame.
        jitter = jitter * 1664525u + 1013904223u;
        const s64 delay = pc_enabled ? 40000000ll + jitter % 20000001u
                                    : startup_only ? (crash_hunt ? (g_hunt_fast.load(std::memory_order_relaxed) ? 2000000ll : hunt_interval_ns)
                                                                 : 250000000ll)
                                                   : (indirect ? 10000000ll : 10000000000ll);
        svcSleepThread(delay);
        const u64 now = armGetSystemTick();
        if (pc_enabled) {
            const PcResult sample = sample_pc();
            if (sample.found) {
                pc_ticks += sample.ticks;
                if (!sample.calls.pause && !sample.calls.read && sample.pc) {
                    ++pcs[{sample.pc,sample.lr}]; ++pc_samples;
                    if (stack_enabled && sample.depth) {
                        std::array<u64, 14> key{}; key[0] = sample.pc; key[1] = sample.lr;
                        std::copy(sample.frames.begin(), sample.frames.end(), key.begin() + 2);
                        ++stacks[key]; ++stack_samples;
                    }
                } else {
                    ++pc_failed;
                    if (!first_pc_error) first_pc_error = sample.calls.pause ? sample.calls.pause : sample.calls.read;
                }
            }
        }
        if (indirect) {
            std::array<std::pair<uint32_t, uint64_t>, 128> captured{};
            size_t n = 0;
            {
                std::lock_guard guard(mutex);
                for (const auto& t : tracked)
                    if (t.handle && t.context) captured[n++] = {t.guest_id, t.context->load(std::memory_order_relaxed)};
            }
            if (startup_only) {
                const u64 freq = armGetSystemTickFreq();
                if (crash_hunt && n) {
                    PcResult s{};
                    if (!hunt_guest_only) s = sample_pc();
                    else { s.found = true; s.pc = uintptr_t(&main); s.lr = uintptr_t(&main); }
                    const long long base = (long long)(uintptr_t)&main;
                    const auto [tid, ctx] = captured[0];
                    if (s.found && s.pc) {
                        // Host call chain (main-relative return addresses): lifted functions are named f_<guest addr>.
                        char chain[256] = {};
                        size_t used = 0;
                        for (size_t k = 0; k < s.depth && used + 16 < sizeof chain; ++k)
                            used += std::snprintf(chain + used, sizeof chain - used, " %+lld", (long long)s.frames[k] - base);
                        // Guest view (sampled while the thread is paused): registers and the return addresses on the
                        // guest stack = the x86 call chain.
                        char guest[512] = {};
                        if (X86* g = g_main_cpu.load(std::memory_order_acquire)) {
                            size_t gu = std::snprintf(guest, sizeof guest, " esp=%08X ebp=%08X eax=%08X ecx=%08X edx=%08X ebx=%08X esi=%08X edi=%08X ret:",
                                                      g->esp, g->ebp, g->eax, g->ecx, g->edx, g->ebx, g->esi, g->edi);
                            unsigned found = 0;
                            for (uint32_t k = 0; k < 128 && found < 14 && gu + 12 < sizeof guest; ++k) {
                                const uint32_t a = g->esp + 4 * k;
                                if (!guest_span_backed(a, 4)) break;
                                const uint32_t v = rd32(a);
                                if ((v >= 0x00401000u && v < 0x0059D000u) || (v >= 0x10000000u && v < 0x10C00000u)) {
                                    gu += std::snprintf(guest + gu, sizeof guest - gu, " %08X", v);
                                    ++found;
                                }
                            }
                        }
                        log("hunt: pc main%+lld lr main%+lld target=%08X caller=%08X last-import=%s from %08X frames:%s%s",
                            (long long)s.pc - base, (long long)s.lr - base, uint32_t(ctx >> 32), uint32_t(ctx),
                            g_last_import.load(std::memory_order_relaxed), g_last_import_ret.load(std::memory_order_relaxed),
                            chain, guest);
                    }
                }
                if (now - last_report >= freq / 10 && n) {
                    last_report = now;
                    const auto [tid, ctx] = captured[0];
                    log("boot-sample t%u target=%08X caller=%08X guestMiB=%llu last-import=%s from %08X", tid,
                        uint32_t(ctx >> 32), uint32_t(ctx), (unsigned long long)(committed_bytes() >> 20),
                        g_last_import.load(std::memory_order_relaxed), g_last_import_ret.load(std::memory_order_relaxed));
                }
                if (now - begin >= freq * (crash_hunt ? hunt_seconds : 20)) {
                    profile_indirect_enabled.store(false);
                    log("boot-sample complete");
#if defined(__SWITCH2__)
                    if (n) sample_gameplay(captured[0].first);
#endif
                    return;
                }
                continue;
            }
            for (size_t i = 0; i < n; ++i) {
                auto it = contexts.find(captured[i]);
                if (it != contexts.end()) ++it->second;
                else if (contexts.size() < 8192) contexts.emplace(captured[i], 1);
            }
        }
        if ((indirect || pc_enabled) && now - last < armGetSystemTickFreq() * 10) continue;
        const double wall_ms = double(now - last) * 1000.0 / double(armGetSystemTickFreq());
        last = now;
        std::array<Tracked, 128> samples{};
        size_t count = 0; Result first_error = 0;
        {
            std::lock_guard guard(mutex);
            for (auto& t : tracked) {
                if (!t.handle) continue;
                u64 ticks = 0;
                const Result rc = svcGetInfo(&ticks, tick_info(), t.handle, TickCountInfo_Total);
                if (R_FAILED(rc)) { if (!first_error) first_error = rc; continue; }
                if (t.have && ticks >= t.ticks) {
                    auto s = t; s.ticks = ticks - t.ticks;
                    samples[count++] = s;
                }
                t.ticks = ticks; t.have = true;
            }
        }
        log("prof-switch: guest CPU window %.1f ms, %zu threads (native driver/audio/compiler excluded)", wall_ms, count);
        for (size_t i = 0; i < count; ++i) {
            const auto& t = samples[i];
            const double cpu_ms = double(t.ticks) * 1000.0 / double(armGetSystemTickFreq());
            log("prof-switch: tid %u entry %08X cpu %.3f ms, %.1f%% of one core, preferred %d mask %llX rc %08X", t.guest_id, t.entry, cpu_ms, 100.0 * cpu_ms / wall_ms, int(t.preferred), (unsigned long long)t.affinity, unsigned(t.affinity_rc));
            if (indirect && cpu_ms > wall_ms * 0.20) {
                std::vector<std::pair<uint32_t, uint64_t>> ranked;
                uint64_t total = 0;
                for (const auto& [key, n] : contexts) if (key.first == t.guest_id) { ranked.emplace_back(n, key.second); total += n; }
                std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                for (size_t k = 0; k < ranked.size() && k < 12; ++k) {
                    const uint32_t target = uint32_t(ranked[k].second >> 32), caller = uint32_t(ranked[k].second);
                    const auto fn = target ? lookup(target) : nullptr;
                    const long long native = fn ? (long long)(uintptr_t)fn - (long long)(uintptr_t)&::main : 0;
                    log("prof-indirect: tid %u target %08X caller %08X native main%+lld wall-samples %u/%llu", t.guest_id, target, caller, native, ranked[k].first, (unsigned long long)total);
                }
            }
        }
        contexts.clear();
        if (pc_enabled) {
            log("prof-pc: tid %u samples %u failures %u capture %.3f ms/window error %08X; wall PC snapshots, not CPU-weighted", pc_tid, pc_samples, pc_failed, double(pc_ticks)*1000.0/double(armGetSystemTickFreq()), unsigned(first_pc_error));
            std::vector<std::pair<uint32_t,std::pair<u64,u64>>> ranked;
            for (const auto& [key,n] : pcs) ranked.push_back({n,key});
            std::sort(ranked.begin(),ranked.end(),[](const auto& a,const auto& b){return a.first>b.first;});
            for (size_t i=0;i<ranked.size();++i) {
                const auto [pc,lr]=ranked[i].second;
                log("prof-pc: tid %u pc main%+lld lr main%+lld samples %u/%u",pc_tid,(long long)pc-(long long)(uintptr_t)&::main,(long long)lr-(long long)(uintptr_t)&::main,ranked[i].first,pc_samples);
            }
            if (stack_enabled) {
                log("prof-stack: tid %u frame chains %u/%u; bounded12 saved links, inclusive wall snapshots", pc_tid, stack_samples, pc_samples);
                std::vector<std::pair<uint32_t, std::array<u64, 14>>> ranked_stacks;
                for (const auto& [key,n] : stacks) ranked_stacks.push_back({n,key});
                std::sort(ranked_stacks.begin(), ranked_stacks.end(), [](const auto& a,const auto& b) { return a.first > b.first; });
                // Preserve recurrent blocking chains while bounding log volume.
                for (size_t i = 0; i < ranked_stacks.size() && i < 48; ++i) {
                    const auto& [n, key] = ranked_stacks[i];
                    std::string chain;
                    for (size_t k = 1; k < key.size() && key[k]; ++k) {
                        const long long offset = (long long)key[k] - (long long)(uintptr_t)&::main;
                        chain += " main"; if (offset >= 0) chain += "+";
                        chain += std::to_string(offset);
                    }
                    log("prof-stack: tid %u pc main%+lld samples %u/%u links%s", pc_tid,
                        (long long)key[0] - (long long)(uintptr_t)&::main, n, pc_samples, chain.c_str());
                }
            }
            stacks.clear(); stack_samples = 0;
            if (!pc_samples && pc_failed) {
                pc_enabled = false;
                log("prof-pc: disabled after failed kernel sampling; CPU accounting continues");
            }
            pcs.clear(); pc_ticks=0; pc_samples=pc_failed=0; first_pc_error=0;
        }
        if (first_error) log("prof-switch: thread CPU accounting unavailable for some threads: %08X", unsigned(first_error));
    }
}
}
// Two boundary reads per performance window, with no sampler or worker pause.
uint64_t current_thread_cpu_ns() {
    u64 ticks = 0;
    auto* self = threadGetSelf();
    if (!self || R_FAILED(svcGetInfo(&ticks, tick_info(), self->handle, TickCountInfo_Total))) return 0;
    return armTicksToNs(ticks);
}

void profile_register_thread(uint32_t entry, uint32_t guest_id) {
    if (!enabled.load()) return;
    u64 stack_lo = 0, stack_hi = 0;
    if (stack_enabled && pc_enabled && guest_id == pc_tid) {
        MemoryInfo info{}; u32 page_info = 0;
        const Result rc = svcQueryMemory(&info, &page_info, uintptr_t(&stack_lo));
        if (R_SUCCEEDED(rc) && (info.perm & Perm_R) && info.size >= 16 && info.addr <= UINT64_MAX - info.size) {
            stack_lo = info.addr; stack_hi = info.addr + info.size;
        }
        log("prof-stack: tid %u readable native stack [%llX,%llX), query %08X", guest_id,
            (unsigned long long)stack_lo, (unsigned long long)stack_hi, unsigned(rc));
    }
    std::lock_guard guard(mutex);
    for (auto& t : tracked) if (!t.handle) {
        t = {}; t.handle = threadGetSelf()->handle; t.entry = entry; t.guest_id = guest_id; t.context = &profile_indirect_context;
        t.stack_lo = stack_lo; t.stack_hi = stack_hi;
        if (startup_only) return;
        t.affinity_rc = svcGetThreadCoreMask(&t.preferred, &t.affinity, t.handle);
        t.have = R_SUCCEEDED(svcGetInfo(&t.ticks, tick_info(), t.handle, TickCountInfo_Total));
        return;
    }
}
void profile_unregister_thread() {
    if (!enabled.load()) return;
    const Handle handle = threadGetSelf()->handle;
    std::lock_guard guard(mutex);
    for (auto& t : tracked) if (t.handle == handle) t = {};
}
void start_profiler() {
    if (enabled.exchange(true)) return;
    const char* setting = std::getenv("FEAR1_PROFILE_INDIRECT");
    profile_indirect_enabled = setting && setting[0] == '1';
    const char* pc_setting = std::getenv("FEAR1_PROFILE_PC");
    pc_enabled = pc_setting && pc_setting[0] == '1';
    const char* stack_setting = std::getenv("FEAR1_PROFILE_STACK");
    stack_enabled = stack_setting && stack_setting[0] == '1';
    if (pc_enabled && (!envIsSyscallHinted(0x32) || !envIsSyscallHinted(0x33))) {
        pc_enabled = false;
        log("prof-pc: disabled; loader does not advertise thread pause/context syscalls");
    }
    if (pc_enabled) profile_indirect_enabled = false; // Keep instruction sampling near 20Hz.
    if (const char* tid = std::getenv("FEAR1_PROFILE_PC_TID")) pc_tid = uint32_t(std::strtoul(tid,nullptr,0));
    startup_only = !setting && !pc_enabled && !std::getenv("FEAR1_PROFILE");
    if (const char* hunt = std::getenv("FEAR1_CRASH_HUNT"); startup_only && hunt && (hunt[0] == '1' || hunt[0] == '2')) {
        if (const char* ms = std::getenv("FEAR1_HUNT_MS")) hunt_interval_ns = std::clamp(std::atoll(ms), 2ll, 5000ll) * 1000000ll;
        if (const char* s = std::getenv("FEAR1_HUNT_SECONDS")) hunt_seconds = unsigned(std::clamp(std::atoi(s), 5, 3600));
        if (hunt[0] == '2') {
            crash_hunt = true;
            hunt_guest_only = true;
            log("hunt: guest-only sampling (no thread pause) every %lld ms for %u s", hunt_interval_ns / 1000000, hunt_seconds);
        } else if (envIsSyscallHinted(0x32) && envIsSyscallHinted(0x33)) {
            crash_hunt = true;
            stack_enabled = true;
            if (const char* tid = std::getenv("FEAR1_PROFILE_PC_TID")) pc_tid = uint32_t(std::strtoul(tid, nullptr, 0));
            else pc_tid = 260;
            log("hunt: 50 ms PC sampling (priority 0x20) of guest tid %u for the first 90 s (main at %p)", pc_tid, (void*)&main);
        } else {
            log("hunt: unavailable, loader does not advertise thread pause/context syscalls");
        }
    }
    if (startup_only) profile_indirect_enabled.store(true);
    Result rc = threadCreate(&profiler, run, nullptr, stack, sizeof(stack), crash_hunt ? 0x20 : 0x2c, -2);
    if (R_SUCCEEDED(rc)) {
        rc = threadStart(&profiler);
        if (R_FAILED(rc)) threadClose(&profiler);
    }
    if (R_FAILED(rc)) { enabled = false; profile_indirect_enabled.store(false); log("prof-switch: disabled; thread creation failed %08X", unsigned(rc)); return; }
    if (startup_only) { log("boot-sample: 20s indirect call trace"); return; }
    log("prof-switch: guest CPU accounting enabled; 10s reporting interval, no per-draw logging");
    if (pc_enabled) log("prof-pc: 20Hz instruction sampling enabled for guest tid %u; briefly suspends only that worker, captures PC/LR and optional bounded frame chain, then resumes before allocation/logging",pc_tid);
    if (profile_indirect_enabled.load()) log("prof-switch: 100Hz indirect-call wall sampling enabled; inclusive context, not instruction PC/self CPU time");
}
}
#endif
