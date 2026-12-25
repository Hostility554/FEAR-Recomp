// DirectInput SetDataFormat: which device object lands at which offset of the application's state buffer.
// FEAR 1 (LithTech input_dx) does not use c_dfDIKeyboard / c_dfDIMouse: it builds its own format from EnumObjects,
// one DWORD per object in enumeration order (object i at offset i*4), and reads GetDeviceState and the dwOfs of
// buffered GetDeviceData records through it (0x4833D0: record dwOfs >> 2 = object index). Writing keys at their DIK
// code and mouse buttons at 12+i instead lit random objects: only one control ever worked.
#pragma once

#include <cstdint>
#include <vector>

namespace shim::di {

constexpr uint32_t kAnyInstance = 0x00FFFF00u;  // DIDFT_ANYINSTANCE
constexpr uint32_t kTypeMask = 0x000000FFu;     // DIDFT_AXIS (3) / DIDFT_BUTTON (0x0C) / POV ... bits

struct DeviceObject {
    uint32_t type;        // dwType as EnumObjects reports it (type bits | instance << 8)
    uint32_t guid_first;  // first dword of guidType (GUID_Key, GUID_XAxis, ... differ only there)
};
struct FormatObject {
    bool has_guid;        // pguid != NULL
    uint32_t guid_first;
    uint32_t ofs;         // dwOfs in the application's buffer
    uint32_t type;        // dwType (may be DIDFT_ANYINSTANCE, may carry DIDFT_OPTIONAL)
};

inline uint32_t instance_of(uint32_t type) { return (type >> 8) & 0xFFFFu; }

// Offset of each device object in the application's buffer, -1 when the format does not include it. Format objects
// are matched in order to the first unused device object of a compatible type, instance and GUID, as DirectInput does.
inline std::vector<int64_t> map_format(const std::vector<DeviceObject>& objs, const std::vector<FormatObject>& fmt) {
    std::vector<int64_t> at(objs.size(), -1);
    for (const FormatObject& f : fmt) {
        const bool any = (f.type & kAnyInstance) == kAnyInstance;
        for (size_t i = 0; i < objs.size(); ++i) {
            if (at[i] >= 0) continue;
            const DeviceObject& o = objs[i];
            if (!(f.type & o.type & kTypeMask)) continue;
            if (!any && instance_of(f.type) != instance_of(o.type)) continue;
            if (f.has_guid && f.guid_first != o.guid_first) continue;
            at[i] = f.ofs;
            break;
        }
    }
    return at;
}

}  // namespace shim::di
