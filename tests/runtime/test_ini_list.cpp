// GetPrivateProfileString list results (shims/kernel32/ini_list.h): section and key enumeration and the
// Win32 buffer rules (each name null-terminated, one more null, cap - 2 when truncated).
#include "../../shims/kernel32/ini_list.h"

#include <cassert>
#include <cstdio>
#include <sstream>

using shim::ini_list;
using shim::ini_names;

static std::u16string u(const char* s) { return std::u16string(s, s + std::char_traits<char>::length(s)); }

int main() {
    const char* text =
        "top=ignored\r\n"
        "[Alpha]\r\n"
        "k1=1\r\n"
        "; comment=no\r\n"
        "[]\r\n"
        "  [beta]  \r\n"
        " x = 2 \r\n"
        "flag\r\n"
        "=value without a key\r\n"
        "\r\n"
        "[Gamma]\r\n";
    {
        std::istringstream in(text);
        const auto sections = ini_names(in, nullptr);
        assert((sections == std::vector<std::string>{"Alpha", "beta", "Gamma"}));
    }
    {
        std::istringstream in(text);
        const auto keys = ini_names(in, "BETA");
        assert((keys == std::vector<std::string>{"x", "flag"}));
    }
    {
        std::istringstream in(text);
        assert(ini_names(in, "missing").empty());
        std::istringstream none("");
        assert(ini_names(none, nullptr).empty());
    }
    puts("PASS: section and key names (case-insensitive section, comments and empty names skipped)");

    const std::vector<std::u16string> names{u("ab"), u("c")};
    auto r = ini_list(names, 10);  // "ab\0c\0" + final null
    assert(r.result == 5 && r.chars == std::u16string(u"ab\0c\0\0", 6));
    r = ini_list(names, 6);  // exact fit
    assert(r.result == 5 && r.chars.size() == 6 && r.chars == std::u16string(u"ab\0c\0\0", 6));
    r = ini_list(names, 5);  // one short: truncated, two nulls, cap - 2
    assert(r.result == 3 && r.chars == std::u16string(u"ab\0\0\0", 5));
    r = ini_list(names, 3);
    assert(r.result == 1 && r.chars == std::u16string(u"a\0\0", 3));
    r = ini_list(names, 2);
    assert(r.result == 0 && r.chars == std::u16string(u"\0\0", 2));
    r = ini_list(names, 1);
    assert(r.result == 0 && r.chars == std::u16string(u"\0", 1));
    r = ini_list(names, 0);
    assert(r.result == 0 && r.chars.empty());
    r = ini_list({}, 8);  // empty list: two nulls, 0
    assert(r.result == 0 && r.chars == std::u16string(u"\0\0", 2));
    r = ini_list({}, 1);
    assert(r.result == 0 && r.chars == std::u16string(u"\0", 1));
    for (uint32_t cap = 1; cap < 12; ++cap) assert(ini_list(names, cap).chars.size() <= cap);
    puts("PASS: list buffer rules (fit, exact fit, truncation to cap - 2, tiny and empty buffers, never past cap)");
}
