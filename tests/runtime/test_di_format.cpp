// Unit test for shims/input/di_format.h (SetDataFormat object -> offset mapping).
#include "../../shims/input/di_format.h"

#include <cstdio>

using namespace shim::di;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

int main() {
    constexpr uint32_t KEY = 0x55728220, XA = 0xA36D02E0, YA = 0xA36D02E1, ZA = 0xA36D02E2, BTN = 0xA36D02F0;
    // Keyboard objects as our EnumObjects reports them: DIDFT_PSHBUTTON | dik << 8.
    std::vector<DeviceObject> kb;
    const uint32_t diks[] = {0x01, 0x11, 0x1E, 0x1F, 0x20, 0x39};
    for (uint32_t d : diks) kb.push_back({0x04u | (d << 8), KEY});
    // 1) FEAR style: one DWORD per enumerated object, exact dwType, GUID given.
    {
        std::vector<FormatObject> f;
        for (size_t i = 0; i < kb.size(); ++i) f.push_back({true, KEY, uint32_t(i * 4), kb[i].type});
        const auto at = map_format(kb, f);
        for (size_t i = 0; i < kb.size(); ++i) CHECK(at[i] == int64_t(i * 4));
    }
    // 2) c_dfDIKeyboard style: 256 entries, offset = instance, DIDFT_BUTTON | instance | DIDFT_OPTIONAL.
    {
        std::vector<FormatObject> f;
        for (uint32_t i = 0; i < 256; ++i) f.push_back({true, KEY, i, 0x80000000u | 0x0Cu | (i << 8)});
        const auto at = map_format(kb, f);
        for (size_t i = 0; i < kb.size(); ++i) CHECK(at[i] == int64_t(diks[i]));
    }
    // 3) Reversed order and only some objects: the rest stay -1.
    {
        std::vector<FormatObject> f = {{true, KEY, 0, kb[3].type}, {true, KEY, 4, kb[1].type}};
        const auto at = map_format(kb, f);
        CHECK(at[3] == 0 && at[1] == 4 && at[0] == -1 && at[2] == -1 && at[5] == -1);
    }
    // Mouse: X, Y, Wheel (DIDFT_RELAXIS | i), buttons 0..4 (DIDFT_PSHBUTTON | 3+i).
    std::vector<DeviceObject> mouse = {{0x01u | (0u << 8), XA}, {0x01u | (1u << 8), YA}, {0x01u | (2u << 8), ZA}};
    for (uint32_t i = 0; i < 5; ++i) mouse.push_back({0x04u | ((3 + i) << 8), BTN});
    // 4) c_dfDIMouse: GUIDs on axes, ANYINSTANCE, buttons without GUID at 12..15 -> buttons 0..3, button 4 unused.
    {
        std::vector<FormatObject> f = {{true, XA, 0, 0x03u | kAnyInstance}, {true, YA, 4, 0x03u | kAnyInstance},
                                       {true, ZA, 8, 0x80000000u | 0x03u | kAnyInstance}};
        for (uint32_t i = 0; i < 4; ++i) f.push_back({false, 0, 12 + i, 0x80000000u | 0x0Cu | kAnyInstance});
        const auto at = map_format(mouse, f);
        CHECK(at[0] == 0 && at[1] == 4 && at[2] == 8);
        for (uint32_t i = 0; i < 4; ++i) CHECK(at[3 + i] == int64_t(12 + i));
        CHECK(at[7] == -1);
    }
    // 5) FEAR style mouse: DWORD per object -> right button (object 4) at 16, not sharing button 0's DWORD.
    {
        std::vector<FormatObject> f;
        for (size_t i = 0; i < mouse.size(); ++i) f.push_back({true, mouse[i].guid_first, uint32_t(i * 4), mouse[i].type});
        const auto at = map_format(mouse, f);
        for (size_t i = 0; i < mouse.size(); ++i) CHECK(at[i] == int64_t(i * 4));
    }
    // 6) A button-typed entry never takes an axis and vice versa.
    {
        std::vector<FormatObject> f = {{false, 0, 0, 0x0Cu | kAnyInstance}, {false, 0, 4, 0x03u | kAnyInstance}};
        const auto at = map_format(mouse, f);
        CHECK(at[3] == 0 && at[0] == 4);
    }
    std::printf(fails ? "test_di_format: %d failure(s)\n" : "test_di_format: PASS\n", fails);
    return fails ? 1 : 0;
}
