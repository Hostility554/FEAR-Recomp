// d3dx9_27.dll (DirectX SDK Summer 2005), the D3DX F.E.A.R. 1 links against: the same entry points and arguments
// as the d3dx9_40 shims in d3dx9.cpp, so each one forwards there.
#include "../shim.h"

extern "C" {
void imp_d3dx9_40_D3DXCreateEffect(X86* c);
void imp_d3dx9_40_D3DXCreateEffectPool(X86* c);
void imp_d3dx9_40_D3DXLoadSurfaceFromMemory(X86* c);
void imp_d3dx9_40_D3DXPlaneTransform(X86* c);
void imp_d3dx9_40_D3DXSaveSurfaceToFileA(X86* c);

void imp_d3dx9_27_D3DXCreateEffect(X86* c) { imp_d3dx9_40_D3DXCreateEffect(c); }
void imp_d3dx9_27_D3DXCreateEffectPool(X86* c) { imp_d3dx9_40_D3DXCreateEffectPool(c); }
void imp_d3dx9_27_D3DXLoadSurfaceFromMemory(X86* c) { imp_d3dx9_40_D3DXLoadSurfaceFromMemory(c); }
void imp_d3dx9_27_D3DXPlaneTransform(X86* c) { imp_d3dx9_40_D3DXPlaneTransform(c); }
void imp_d3dx9_27_D3DXSaveSurfaceToFileA(X86* c) { imp_d3dx9_40_D3DXSaveSurfaceToFileA(c); }
}

namespace {
struct Register {
    Register() {
        shim::register_shim("d3dx9_27.dll", "D3DXCreateEffect", 0, imp_d3dx9_27_D3DXCreateEffect);
        shim::register_shim("d3dx9_27.dll", "D3DXCreateEffectPool", 0, imp_d3dx9_27_D3DXCreateEffectPool);
        shim::register_shim("d3dx9_27.dll", "D3DXLoadSurfaceFromMemory", 0, imp_d3dx9_27_D3DXLoadSurfaceFromMemory);
        shim::register_shim("d3dx9_27.dll", "D3DXPlaneTransform", 0, imp_d3dx9_27_D3DXPlaneTransform);
        shim::register_shim("d3dx9_27.dll", "D3DXSaveSurfaceToFileA", 0, imp_d3dx9_27_D3DXSaveSurfaceToFileA);
    }
} g_register;
}  // namespace

// HRESULT D3DXSaveTextureToFileA(file, format, texture, palette): screenshots/debug only.
STDCALL(d3dx9_27, D3DXSaveTextureToFileA, 4) {
    rt::log("D3DXSaveTextureToFileA(%s) ignored", a.str(0) ? a.str(0) : "");
    return 0x80004005;  // E_FAIL
}
