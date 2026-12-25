// F.E.A.R. 1 menu navigation helpers for the controller.
//
// "Advanced Computer Options" / "Advanced Graphics" (CScreenPerformanceCPU / GPU on CScreenPerformanceAdvanced, vtable 0x10481C04 in the port's GameClient, +0x300000
// from the DLL) has tabs on the left (Physics / Sound / Effects, commands 0x41 + n) and one list per tab on the
// right; only the current tab's list is visible. A tab is opened by FEAR's ShowGroup (screen vtable +0xA0,
// 0x103E2430), which shows that list and moves the focus into it. On PC this is a mouse screen; with a controller
// the user could not reach the other tabs (2026-12-25). In menus L / R send Page Up / Page Down; on this screen the
// hook below turns them into ShowGroup(previous / next), wherever the focus is. Other screens get the keys as usual
// (lists page up / down).
//
// Hook: CBaseScreen::HandleKeyDown(key, repeat) 0x10308BB0 (screen vtable slot 10, called through the vtable, so a
// dispatch override catches it; thiscall, ret 8, returns bool in al). It also logs menu keys with the selection
// before / after and the capture control, so a stuck menu shows up in the log.
#include <atomic>
#include <cstdint>

#include "recomp/host.h"
#include "recomp/x86.h"

namespace {

constexpr uint32_t kHandleKeyDown = 0x10308BB0u;
// CScreenPerformanceAdvanced and the two real screens built on it (run 38 key log: the menus are the subclasses):
// Advanced Computer Options = CScreenPerformanceCPU, Advanced Graphics = CScreenPerformanceGPU. All three share
// OnCommand 0x103E2330 and ShowGroup 0x103E2430 (slot 40).
constexpr uint32_t kAdvancedVts[3] = {0x10481C04u, 0x10481CB4u, 0x10481EB4u};
bool advanced_screen(uint32_t vt) { return vt == kAdvancedVts[0] || vt == kAdvancedVts[1] || vt == kAdvancedVts[2]; }
constexpr uint32_t kOptionTable = 0x10353990u;  // returns the performance option table (group counts at +8)
constexpr uint32_t kShowGroupSlot = 0xA0u;
constexpr uint32_t kPageUp = 0x21u, kPageDown = 0x22u;

recomp_fn g_orig = nullptr;
std::atomic<unsigned> g_logged{0};

uint32_t invoke_on(const X86* c, uint32_t fn, uint32_t self, std::initializer_list<uint32_t> args) {
    X86 local = *c;
    if (local.esp < 1024 || !rt::guest_span_backed(local.esp - 512, 512)) return 0;
    local.esp -= 256;
    local.ecx = self;
    return rt::invoke(&local, fn, args, true);
}

// Tab count, as ShowGroup computes it: table[+8 + 4 * screen[+0x1E4]] when that index is 0 or 1.
uint32_t group_count(const X86* c, uint32_t self) {
    const uint32_t which = rd32(self + 0x1E4);
    if (which >= 2) return 0;
    const uint32_t table = invoke_on(c, kOptionTable, self, {});
    if (!table || !rt::guest_span_backed(table + 8 + which * 4, 4)) return 0;
    const uint32_t n = rd32(table + 8 + which * 4);
    return n <= 16 ? n : 0;
}

void handle_key_down(X86* c) {
    const uint32_t self = c->ecx, key = rd32(c->esp + 4);
    const bool readable = rt::guest_span_backed(self, 0x210);
    const uint32_t vt = readable ? rd32(self) : 0;
    if (advanced_screen(vt) && (key == kPageUp || key == kPageDown)) {
        const uint32_t n = group_count(c, self), cur = rd32(self + 0x208);
        if (n > 0) {
            const uint32_t next = key == kPageDown ? (cur + 1) % n : (cur + n - 1) % n;
            const uint32_t show = rd32(vt + kShowGroupSlot);
            if (rt::lookup(show)) invoke_on(c, show, self, {next});
            rt::log("menu: advanced options (screen vt %08X) tab %u -> %u of %u (%s)", vt, cur, next, n,
                    key == kPageDown ? "R" : "L");
        } else {
            rt::log("menu: advanced options (screen vt %08X) has no tab count (index %u)", vt, rd32(self + 0x1E4));
        }
        c->eax = (c->eax & ~0xFFu) | 1u;
        c->esp += 12;  // return address + 2 arguments
        return;
    }
    const uint32_t sel_before = readable ? rd16(self + 0x124) : 0xFFFF;
    g_orig(c);
    if (readable && g_logged.load(std::memory_order_relaxed) < 300) {
        g_logged.fetch_add(1, std::memory_order_relaxed);
        rt::log("menu: key %02X screen vt %08X selection %u -> %u capture %08X handled %u", key, vt, sel_before,
                rd16(self + 0x124), rd32(self + 0xE8), c->eax & 0xFF);
    }
}

}  // namespace

namespace shim {

// Called from the guest thread's message pump; installs once GameClient is mapped.
void menu_nav_install() {
    static bool done = false;
    if (done) return;
    const rt::RecompModule* m = rt::find_module("gameclient");
    if (!m || !m->info || !rt::lookup(kHandleKeyDown)) return;
    done = true;
    g_orig = rt::override_function(kHandleKeyDown, handle_key_down);
    rt::log("menu: controller tab switching (L/R) and key log on CBaseScreen::HandleKeyDown %08X", kHandleKeyDown);
}

}  // namespace shim
