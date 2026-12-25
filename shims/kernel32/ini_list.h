// GetPrivateProfileString's list results (shims/kernel32/file.cpp), free of guest memory so
// tests/runtime/test_ini_list.cpp can check them on the PC.
#pragma once

#include <cstdint>
#include <istream>
#include <string>
#include <strings.h>
#include <vector>

namespace shim {

// A null section asks for the section names, a null key for the key names of one section. File order;
// a line without '=' inside the section still counts as a key (Windows and Wine do the same). Empty
// names are left out: in the list an empty name would read as its end.
inline std::vector<std::string> ini_names(std::istream& in, const char* section) {
    std::vector<std::string> names;
    std::string line;
    bool inside = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t b = line.find_first_not_of(" \t");
        if (b == std::string::npos || line[b] == ';') continue;
        if (line[b] == '[') {
            const size_t e = line.find(']', b);
            const std::string name = line.substr(b + 1, e == std::string::npos ? std::string::npos : e - b - 1);
            if (!section && !name.empty()) names.push_back(name);
            inside = section && strcasecmp(name.c_str(), section) == 0;
            continue;
        }
        if (!inside) continue;
        const size_t eq = line.find('=', b);
        std::string key = line.substr(b, eq == std::string::npos ? std::string::npos : eq - b);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
        if (!key.empty()) names.push_back(key);
    }
    return names;
}

// What Win32 writes for such a list into a buffer of cap characters: each name null-terminated, then one
// more null. Too small a buffer keeps what fits, ends in two nulls and returns cap - 2. The characters are
// bytes (A) or UTF-16 units (W), already converted by the caller.
struct IniList {
    std::u16string chars;  // exactly what goes into the buffer, terminators included
    uint32_t result;       // the function's return value
};
inline IniList ini_list(const std::vector<std::u16string>& names, uint32_t cap) {
    IniList out{{}, 0};
    if (!cap) return out;
    std::u16string list;
    for (const std::u16string& n : names) {
        list += n;
        list += u'\0';
    }
    if (list.size() < cap) {
        out.chars = list;
        out.chars += u'\0';
        if (list.empty() && cap > 1) out.chars += u'\0';
        out.result = uint32_t(list.size());
    } else if (cap < 2) {
        out.chars = std::u16string(1, u'\0');
    } else {
        out.chars = list.substr(0, cap - 2);
        out.chars += std::u16string(2, u'\0');
        out.result = cap - 2;
    }
    return out;
}

}  // namespace shim
