// msvcr71.dll (Visual C++ 2003) exports F.E.A.R. 1 uses that have no VC8 (msvcr80) equivalent shim.
// Everything that is the same function in both runtimes is forwarded by the generated crt71_alias.cpp.
//
// Differences from VC8 that matter here: time_t is 32-bit (time/localtime/ctime/_ftime/_stat/_findfirst use
// 32-bit fields), the global exception class lives outside namespace std, and float->int casts call _ftol.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cwctype>
#include <string>

#include "../guest_printf.h"
#include "../guest_scan.h"
#include "../shim.h"
#include "../win_compat.h"

uint32_t guest_crt_errno();

namespace {

std::string wide(uint32_t p, int n = -1) { return p ? shim::from_utf16(p, n) : std::string(); }

uint32_t write_tm32(const std::tm& v) {
    static const uint32_t buf = rt::heap_alloc(36, true);
    const int32_t f[9] = {v.tm_sec, v.tm_min, v.tm_hour, v.tm_mday, v.tm_mon, v.tm_year, v.tm_wday, v.tm_yday, v.tm_isdst};
    for (int i = 0; i < 9; ++i) wr32(buf + 4 * i, uint32_t(f[i]));
    return buf;
}

// ---- class exception (global namespace in VC7.1): vptr, _m_what, _m_doFree ----
uint32_t g_exception_vtbl = 0;
void exception_free(uint32_t self) {
    if (rd32(self + 8) && rd32(self + 4)) rt::heap_free(rd32(self + 4));
    wr32(self + 4, 0);
    wr32(self + 8, 0);
}
extern "C" void exception_deleting_dtor(X86* c) {  // thiscall (flags)
    const uint32_t self = c->ecx, flags = rd32(c->esp + 4);
    exception_free(self);
    if (flags & 1) rt::heap_free(self);
    c->eax = self;
    c->esp += 8;
}
extern "C" void exception_what(X86* c) {  // thiscall () -> const char*
    static const uint32_t unknown = rt::guest_strdup("Unknown exception");
    c->eax = rd32(c->ecx + 4) ? rd32(c->ecx + 4) : unknown;
    c->esp += 4;
}
uint32_t exception_vtbl() {
    if (!g_exception_vtbl) {
        g_exception_vtbl = rt::heap_alloc(8, true);
        wr32(g_exception_vtbl, rt::alloc_thunk(exception_deleting_dtor));
        wr32(g_exception_vtbl + 4, rt::alloc_thunk(exception_what));
    }
    return g_exception_vtbl;
}

uint32_t g_new_handler = 0;
uint32_t g_strtok_next = 0;

// MSVC RTTI (32-bit): vftable[-1] -> CompleteObjectLocator {sig, offset, cdOffset, TypeDescriptor*, ClassHierarchy*}
// ClassHierarchyDescriptor {sig, attributes, numBaseClasses, BaseClassArray*}
// BaseClassDescriptor {TypeDescriptor*, numContainedBases, mdisp, pdisp, vdisp, attributes}
// TypeDescriptor {vftable*, spare, char name[]}
bool same_type(uint32_t a, uint32_t b) {
    if (a == b) return true;
    if (!a || !b) return false;
    return std::strcmp(rt::host_str(a + 8), rt::host_str(b + 8)) == 0;
}

}  // namespace

// ---- exception / type_info / new / delete ----
MANGLED(imp_msvcr71___0exception__QAE_ABV0__Z, msvcr71, "??0exception@@QAE@ABV0@@Z", 0, 1) {
    const uint32_t self = c->ecx, other = a[0];
    wr32(self, exception_vtbl());
    const uint32_t what = rd32(other + 4);
    if (rd32(other + 8) && what) {
        wr32(self + 4, rt::guest_strdup(rt::host_str(what)));
        wr32(self + 8, 1);
    } else {
        wr32(self + 4, what);
        wr32(self + 8, 0);
    }
    return self;
}
MANGLED(imp_msvcr71___0exception__QAE_XZ, msvcr71, "??0exception@@QAE@XZ", 0, 0) {
    wr32(c->ecx, exception_vtbl());
    wr32(c->ecx + 4, 0);
    wr32(c->ecx + 8, 0);
    return c->ecx;
}
MANGLED(imp_msvcr71___1exception__UAE_XZ, msvcr71, "??1exception@@UAE@XZ", 0, 0) {
    exception_free(c->ecx);
    return 0;
}
MANGLED(imp_msvcr71___1type_info__UAE_XZ, msvcr71, "??1type_info@@UAE@XZ", 0, 0) { return 0; }
MANGLED_CDECL(imp_msvcr71___3_YAXPAX_Z, msvcr71, "??3@YAXPAX@Z", 0) {
    if (a[0]) rt::heap_free(a[0]);
    return 0;
}
MANGLED_CDECL(imp_msvcr71____V_YAXPAX_Z, msvcr71, "??_V@YAXPAX@Z", 0) {
    if (a[0]) rt::heap_free(a[0]);
    return 0;
}
MANGLED_CDECL(imp_msvcr71___set_new_handler__YAP6AHI_ZP6AHI_Z_Z, msvcr71, "?_set_new_handler@@YAP6AHI@ZP6AHI@Z@Z", 0) {
    const uint32_t old = g_new_handler;
    g_new_handler = a[0];
    return old;
}
MANGLED_CDECL(imp_msvcr71__terminate__YAXXZ, msvcr71, "?terminate@@YAXXZ", 0) {
    rt::fatal("terminate() called from 0x%08X", rd32(c->esp));
    return 0;
}

// ---- exception handling: the game's own handlers only run if something raises ----
CDECL(msvcr71, _CxxThrowException) {
    // (object, ThrowInfo*): ThrowInfo {attributes, pmfnUnwind, pForwardCompat, pCatchableTypeArray}
    std::string type = "?";
    const uint32_t info = a[1];
    if (info && rt::guest_span_backed(info, 16)) {
        const uint32_t arr = rd32(info + 12);
        if (arr && rt::guest_span_backed(arr, 8)) {
            const uint32_t ct = rd32(arr + 4);  // first CatchableType {properties, TypeDescriptor*, ...}
            if (ct && rt::guest_span_backed(ct, 8) && rd32(ct + 4)) type = rt::host_str(rd32(ct + 4) + 8);
        }
    }
    rt::fatal("C++ exception thrown (type %s, object 0x%08X) from 0x%08X", type.c_str(), a[0], rd32(c->esp));
    return 0;
}
CDECL(msvcr71, _XcptFilter) { return 0; }        // EXCEPTION_CONTINUE_SEARCH
CDECL(msvcr71, __CppXcptFilter) { return 0; }
CDECL(msvcr71, __CxxFrameHandler) { return 1; }  // ExceptionContinueSearch
CDECL(msvcr71, _except_handler3) { return 1; }
CDECL(msvcr71, __security_error_handler) {
    rt::fatal("buffer security check failed (code %u) from 0x%08X", a[0], rd32(c->esp));
    return 0;
}

// void* __RTDynamicCast(void* inptr, long VfDelta, void* SrcType, void* TargetType, BOOL isReference)
CDECL(msvcr71, __RTDynamicCast) {
    const uint32_t ptr = a[0], target = a[3];
    if (!ptr) return 0;
    const uint32_t vtbl = rd32(ptr);
    const uint32_t col = rd32(vtbl - 4);
    if (!col || !rt::guest_span_backed(col, 20)) return 0;
    uint32_t complete = ptr - rd32(col + 4);
    if (const uint32_t cd = rd32(col + 8)) complete -= rd32(ptr - cd);
    const uint32_t chd = rd32(col + 16);
    const uint32_t n = rd32(chd + 8), bases = rd32(chd + 12);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t bcd = rd32(bases + 4 * i);
        if (!same_type(rd32(bcd), target)) continue;
        const int32_t mdisp = int32_t(rd32(bcd + 8)), pdisp = int32_t(rd32(bcd + 12)), vdisp = int32_t(rd32(bcd + 16));
        uint32_t result = complete;
        if (pdisp >= 0) {
            const uint32_t vbtable = rd32(complete + uint32_t(pdisp));
            result += uint32_t(pdisp) + rd32(vbtable + uint32_t(vdisp));
        }
        return result + uint32_t(mdisp);
    }
    if (a[4]) rt::fatal("dynamic_cast to reference failed (target %s) from 0x%08X", rt::host_str(target + 8), rd32(c->esp));
    return 0;
}

// ---- startup / process ----
CDECL(msvcr71, __p___argc) {
    static const uint32_t cell = [] { const uint32_t p = rt::heap_alloc(4, true); wr32(p, rt::kGuestArgc); return p; }();
    return cell;
}
CDECL(msvcr71, __p___argv) {
    static const uint32_t cell = [] { const uint32_t p = rt::heap_alloc(4, true); wr32(p, rt::guest_argv()); return p; }();
    return cell;
}
CDECL(msvcr71, _c_exit) { return 0; }
CDECL(msvcr71, _callnewh) {
    if (!g_new_handler) return 0;
    return shim::callback(c, g_new_handler, {a[0]});
}

// ---- floating point ----
// _ftol: converts ST(0) to a 64-bit integer with truncation (C cast semantics) and pops it.
CDECL(msvcr71, _ftol) {
    const double v = fpop(c);
    int64_t r;
    if (std::isnan(v) || v >= 9.2233720368547758e18 || v < -9.2233720368547758e18) r = INT64_MIN;
    else r = int64_t(std::trunc(v));
    c->edx = uint32_t(uint64_t(r) >> 32);
    return uint32_t(uint64_t(r));
}

// ---- setjmp/longjmp (only used on error paths: image decoders) ----
CDECL(msvcr71, _setjmp3) { return 0; }
CDECL(msvcr71, longjmp) {
    rt::fatal("longjmp(0x%08X, %d) from 0x%08X: guest setjmp error path not supported", a[0], int32_t(a[1]), rd32(c->esp));
    return 0;
}

// ---- time (32-bit time_t) ----
CDECL(msvcr71, time) {
    const uint32_t t = uint32_t(std::time(nullptr));
    if (a[0]) wr32(a[0], t);
    return t;
}
CDECL(msvcr71, localtime) {
    if (!a[0]) return 0;
    const std::time_t tt = std::time_t(int32_t(rd32(a[0])));
    std::tm v{};
    localtime_r(&tt, &v);
    return write_tm32(v);
}
CDECL(msvcr71, ctime) {
    if (!a[0]) return 0;
    const std::time_t tt = std::time_t(int32_t(rd32(a[0])));
    static const uint32_t buf = rt::heap_alloc(26, true);
    char tmp[32] = {};
    ctime_r(&tt, tmp);
    for (uint32_t i = 0; i < 26; ++i) wr8(buf + i, uint8_t(tmp[i]));
    return buf;
}
CDECL(msvcr71, _ftime) {  // struct _timeb {time_t time; unsigned short millitm; short timezone; short dstflag;}
    if (!a[0]) return 0;
    using namespace std::chrono;
    const auto ms = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    wr32(a[0], uint32_t(ms / 1000));
    wr16(a[0] + 4, uint16_t(ms % 1000));
    wr16(a[0] + 6, 0);
    wr16(a[0] + 8, 0);
    return 0;
}

// ---- strings ----
CDECL(msvcr71, _itoa) {
    const int32_t v = int32_t(a[0]);
    const uint32_t radix = a[2];
    char buf[40];
    if (radix == 10) std::snprintf(buf, sizeof buf, "%d", v);
    else {
        uint32_t u = a[0];
        char tmp[40];
        int n = 0;
        do { const uint32_t d = u % radix; tmp[n++] = char(d < 10 ? '0' + d : 'a' + d - 10); u /= radix; } while (u && n < 39);
        for (int i = 0; i < n; ++i) buf[i] = tmp[n - 1 - i];
        buf[n] = 0;
    }
    shim::copy_out(a[1], 0xFFFFFFFFu, buf);
    return a[1];
}
CDECL(msvcr71, strtok) {
    uint32_t s = a[0] ? a[0] : g_strtok_next;
    if (!s) return 0;
    const char* delim = a.str(1);
    auto is_delim = [&](uint8_t ch) { return ch && std::strchr(delim, ch); };
    while (rd8(s) && is_delim(rd8(s))) ++s;
    if (!rd8(s)) { g_strtok_next = 0; return 0; }
    const uint32_t start = s;
    while (rd8(s) && !is_delim(rd8(s))) ++s;
    if (rd8(s)) { wr8(s, 0); g_strtok_next = s + 1; }
    else g_strtok_next = 0;
    return start;
}
CDECL(msvcr71, _splitpath) {
    const std::string p = a.str(0);
    size_t pos = 0;
    std::string drive, dir, fname, ext;
    if (p.size() >= 2 && p[1] == ':') { drive = p.substr(0, 2); pos = 2; }
    const size_t slash = p.find_last_of("\\/");
    if (slash != std::string::npos && slash >= pos) { dir = p.substr(pos, slash + 1 - pos); pos = slash + 1; }
    const std::string rest = p.substr(pos);
    const size_t dot = rest.find_last_of('.');
    if (dot != std::string::npos) { fname = rest.substr(0, dot); ext = rest.substr(dot); }
    else fname = rest;
    if (a[1]) shim::copy_out(a[1], 3, drive);
    if (a[2]) shim::copy_out(a[2], 256, dir);
    if (a[3]) shim::copy_out(a[3], 256, fname);
    if (a[4]) shim::copy_out(a[4], 256, ext);
    return 0;
}
CDECL(msvcr71, _wsplitpath) {
    const std::string p = wide(a[0]);
    size_t pos = 0;
    std::string drive, dir, fname, ext;
    if (p.size() >= 2 && p[1] == ':') { drive = p.substr(0, 2); pos = 2; }
    const size_t slash = p.find_last_of("\\/");
    if (slash != std::string::npos && slash >= pos) { dir = p.substr(pos, slash + 1 - pos); pos = slash + 1; }
    const std::string rest = p.substr(pos);
    const size_t dot = rest.find_last_of('.');
    if (dot != std::string::npos) { fname = rest.substr(0, dot); ext = rest.substr(dot); }
    else fname = rest;
    if (a[1]) shim::copy_out_w(a[1], 3, drive);
    if (a[2]) shim::copy_out_w(a[2], 256, dir);
    if (a[3]) shim::copy_out_w(a[3], 256, fname);
    if (a[4]) shim::copy_out_w(a[4], 256, ext);
    return 0;
}
CDECL(msvcr71, wcslen) { return a[0] ? shim::wlen(a[0]) : 0; }
CDECL(msvcr71, wcscmp) {
    for (uint32_t i = 0;; ++i) {
        const uint16_t x = rd16(a[0] + 2 * i), y = rd16(a[1] + 2 * i);
        if (x != y) return x < y ? uint32_t(-1) : 1;
        if (!x) return 0;
    }
}
CDECL(msvcr71, wcscpy) {
    uint32_t i = 0;
    for (;; ++i) { const uint16_t ch = rd16(a[1] + 2 * i); wr16(a[0] + 2 * i, ch); if (!ch) break; }
    return a[0];
}
CDECL(msvcr71, wcsncpy) {
    uint32_t i = 0;
    for (; i < a[2]; ++i) { const uint16_t ch = rd16(a[1] + 2 * i); wr16(a[0] + 2 * i, ch); if (!ch) break; }
    for (; i < a[2]; ++i) wr16(a[0] + 2 * i, 0);
    return a[0];
}
CDECL(msvcr71, wcsncat) {
    const uint32_t start = a[0] + 2 * shim::wlen(a[0]);
    uint32_t i = 0;
    for (; i < a[2]; ++i) { const uint16_t ch = rd16(a[1] + 2 * i); if (!ch) break; wr16(start + 2 * i, ch); }
    wr16(start + 2 * i, 0);
    return a[0];
}
CDECL(msvcr71, _wtoi) { return uint32_t(int32_t(std::atol(wide(a[0]).c_str()))); }
CDECL(msvcr71, _wtol) { return uint32_t(int32_t(std::atol(wide(a[0]).c_str()))); }
CDECL(msvcr71, iswctype) {
    const wint_t ch = wint_t(a[0] & 0xFFFF);
    const uint32_t m = a[1] & 0xFFFF;
    uint32_t r = 0;
    if ((m & 0x1) && std::iswupper(ch)) r |= 0x1;
    if ((m & 0x2) && std::iswlower(ch)) r |= 0x2;
    if ((m & 0x4) && std::iswdigit(ch)) r |= 0x4;
    if ((m & 0x8) && std::iswspace(ch)) r |= 0x8;
    if ((m & 0x10) && std::iswpunct(ch)) r |= 0x10;
    if ((m & 0x20) && std::iswcntrl(ch)) r |= 0x20;
    if ((m & 0x40) && ch == L' ') r |= 0x40;
    if ((m & 0x80) && std::iswxdigit(ch)) r |= 0x80;
    if ((m & 0x100) && std::iswalpha(ch)) r |= 0x100;
    return r;
}
// int _vsnwprintf(wchar_t* buf, size_t count, const wchar_t* fmt, va_list)
CDECL(msvcr71, _vsnwprintf) {
    const std::string s = shim::guest_wformat(wide(a[2]).c_str(), a[3]);
    const std::u16string w = shim::to_utf16(s);
    const uint32_t n = std::min<uint32_t>(uint32_t(w.size()), a[1]);
    for (uint32_t i = 0; i < n; ++i) wr16(a[0] + 2 * i, w[i]);
    if (n < a[1]) wr16(a[0] + 2 * n, 0);
    return w.size() > a[1] ? uint32_t(-1) : uint32_t(w.size());
}
// int swprintf(wchar_t* buf, const wchar_t* fmt, ...) (VC7.1: no count argument)
CDECL(msvcr71, swprintf) {
    const std::string s = shim::guest_wformat(wide(a[1]).c_str(), c->esp + 4 + 4 * 2);
    const std::u16string w = shim::to_utf16(s);
    for (uint32_t i = 0; i < w.size(); ++i) wr16(a[0] + 2 * i, w[i]);
    wr16(a[0] + 2 * uint32_t(w.size()), 0);
    return uint32_t(w.size());
}
CDECL(msvcr71, swscanf) {
    if (!a[0] || !a[1]) return UINT32_MAX;
    const std::string input = wide(a[0]), fmt = wide(a[1]);
    return shim::scan_text(a, input.c_str(), fmt.c_str(), false);
}
CDECL(msvcr71, printf) {
    std::string s = shim::guest_format(a.str(0), c->esp + 4 + 4);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    rt::log("printf: %s", s.c_str());
    return uint32_t(s.size());
}
