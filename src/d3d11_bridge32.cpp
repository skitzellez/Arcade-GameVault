// Copyright (c) 2026 Skitzelles - part of Game Vault's arcade loader (TeknoParrot-style), GPL-3.0 like OpenParrot.
//
// DIRECT3D 11 + DXGI FOR 32-BIT PROGRAMS (Batman). Like the Direct3D 9 bridge (d3d9_bridge32.cpp): a 32-bit game's
// d3d11.dll / dxgi.dll calls get the real 64-bit Direct3D 11 behind stand-ins. Every object the game receives is a
// small object below 4 GB whose vtable holds 32-bit thunks (peload32.cpp BridgeFunction32), one per method; a call
// comes to CallD with the 32-bit stack arguments, turned into 64-bit ones by the method's argument codes
// (d3d11_sig32.inc, generated from the SDK headers by tools/gen_d3d11_bridge.py), and the real method is called.
//   - objects in and out: stand-in <-> real object; arrays of objects (IASetVertexBuffers, PSSetShaderResources...)
//   - structures with another layout in 32-bit: initial data, input layouts, stream-out declarations, swap chain,
//     adapter and output descriptions
//   - Map: Direct3D's memory is above 4 GB, out of the game's reach, so the game gets a copy below 4 GB (kept per
//     sub-resource), copied in for reads and written back at Unmap
// On the Xbox the swap chain goes to the screen through the loader's DXGI hooks (window_xbox.cpp InstallDxgiHooks).

#include "peload.h"
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cstring>
#include <map>
#include <atomic>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace arcade {

namespace {
struct MethodSig32 {
    const char* name;
    char ret;           // 'h' number/HRESULT, 'f' float, 'v' void
    const char* codes;  // see tools/gen_d3d11_bridge.py
};
#include "d3d11_sig32.inc"
}

uint32_t BridgeFunction32(void* target, int args, const std::string& name);
void* Alloc32(size_t size);
void Free32(void* p);

namespace {

// --- calling a 64-bit method with any mix of integer and float arguments (as in the D3D9 bridge) ------------------
typedef uint64_t (*CallAny_t)(void* fn, const uint64_t* args, uint64_t n);
CallAny_t CallAny() {
    static CallAny_t stub = [] {
        static const uint8_t code[] = {
            0x53, 0x56, 0x57, 0x55, 0x48, 0x89, 0xE5, 0x48, 0x89, 0xCB, 0x48, 0x89, 0xD6, 0x4C, 0x89, 0xC7,
            0x48, 0x8D, 0x04, 0xFD, 0x2F, 0, 0, 0, 0x48, 0x83, 0xE0, 0xF0, 0x48, 0x29, 0xC4, 0x48, 0x83, 0xE4, 0xF0,
            0xB9, 4, 0, 0, 0,
            0x48, 0x39, 0xF9, 0x73, 0x0D, 0x48, 0x8B, 0x04, 0xCE, 0x48, 0x89, 0x04, 0xCC, 0x48, 0xFF, 0xC1, 0xEB, 0xEE,
            0x48, 0x8B, 0x0E, 0x48, 0x8B, 0x56, 0x08, 0x4C, 0x8B, 0x46, 0x10, 0x4C, 0x8B, 0x4E, 0x18,
            0x66, 0x48, 0x0F, 0x6E, 0xC1, 0x66, 0x48, 0x0F, 0x6E, 0xCA, 0x66, 0x49, 0x0F, 0x6E, 0xD0, 0x66, 0x49, 0x0F, 0x6E, 0xD9,
            0xFF, 0xD3, 0x48, 0x89, 0xEC, 0x5D, 0x5F, 0x5E, 0x5B, 0xC3,
        };
#if defined(WINAPI_FAMILY) && WINAPI_FAMILY == WINAPI_FAMILY_APP
        void* m = VirtualAllocFromApp(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        memcpy(m, code, sizeof code);
        ULONG old;
        VirtualProtectFromApp(m, 4096, PAGE_EXECUTE_READ, &old);
#else
        void* m = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        memcpy(m, code, sizeof code);
        DWORD old;
        VirtualProtect(m, 4096, PAGE_EXECUTE_READ, &old);
#endif
        return (CallAny_t)m;
    }();
    return stub;
}
void* Slot(void* obj, int m) { return (*(void***)obj)[m]; }

// --- the argument codes of every method, split once -----------------------------------------------------------------
struct Code {
    char kind;
    int n;        // O: interface; A/G/E/D: count argument
    bool ptr;     // A/G: the count argument points to the count
};
struct Parsed {
    int count = 0;
    Code c[16];
};
Parsed g_parsed[kIfacesD][128];
void ParseAll() {
    for (int k = 0; k < kIfacesD; k++)
        for (int m = 0; m < kMethodsD[k]; m++) {
            Parsed& p = g_parsed[k][m];
            for (const char* s = kSigD[k][m].codes; *s && p.count < 16;) {
                while (*s == ' ') s++;
                if (!*s) break;
                Code c = {*s++, 0, false};
                while (*s >= '0' && *s <= '9') c.n = c.n * 10 + (*s++ - '0');
                if (*s == '*') c.ptr = true, s++;
                p.c[p.count++] = c;
                while (*s && *s != ' ') s++;
            }
        }
}
int MethodIndex(int k, const char* name) {
    for (int m = 0; m < kMethodsD[k]; m++)
        if (!strcmp(kSigD[k][m].name, name)) return m;
    return -1;
}

// --- stand-ins ---------------------------------------------------------------------------------------------------
struct Proxy {
    void* real;
    int iface;
};
std::recursive_mutex g_lock;
std::map<uint32_t, Proxy> g_byProxy;
std::map<void*, uint32_t> g_byReal;
uint32_t g_vtbl[kIfacesD];

typedef uint64_t (*Handler_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t CallD(int k, int m, const uint64_t* a);
template <int K, int M>
uint64_t Handler(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6,
                 uint64_t a7, uint64_t a8, uint64_t a9, uint64_t a10, uint64_t a11) {
    const uint64_t a[12] = {a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11};
    return CallD(K, M, a);
}
template <int K, size_t... M> void FillHandlers(Handler_t* out, std::index_sequence<M...>) {
    ((out[M] = &Handler<K, (int)M>), ...);
}
template <size_t... K> void FillAll(Handler_t (*out)[128], std::index_sequence<K...>) {
    (FillHandlers<(int)K>(out[K], std::make_index_sequence<128>{}), ...);
}
Handler_t g_handlers[kIfacesD][128];

uint32_t Vtable(int k) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    if (g_vtbl[k]) return g_vtbl[k];
    static bool filled = false;
    if (!filled) {
        FillAll(g_handlers, std::make_index_sequence<kIfacesD>{});
        ParseAll();
        filled = true;
    }
    int n = kMethodsD[k];
    uint32_t* v = (uint32_t*)Alloc32(n * 4);
    for (int m = 0; m < n; m++)
        v[m] = BridgeFunction32((void*)g_handlers[k][m], 1 + g_parsed[k][m].count,
                                std::string("d3d11 ") + std::to_string(k) + "." + kSigD[k][m].name);
    g_vtbl[k] = (uint32_t)(uintptr_t)v;
    return g_vtbl[k];
}
int FindIid(const GUID& g) {
    for (int j = 0; j < kIfacesD; j++)
        if (IsEqualGUID(g, kIidD[j])) return j;
    return -1;
}
// the most-derived interface of an object handed out as a base one, so later calls find their methods
int Derived(void* real, int k) {
    if (k == kD3D11Resource || k == kD3D11DeviceChild || k == kD3D11View || k == kD3D11Asynchronous || k == kUnknown ||
        k == kDXGIObject || k == kDXGIDeviceSubObject) {
        static const int kTry[] = {kD3D11Texture2D, kD3D11Buffer, kD3D11Texture3D, kD3D11Texture1D,
                                   kD3D11ShaderResourceView, kD3D11RenderTargetView, kD3D11DepthStencilView,
                                   kD3D11UnorderedAccessView, kD3D11Query, kD3D11Predicate, kD3D11Counter,
                                   kD3D11DeviceContext, kD3D11Device};
        for (int t : kTry) {
            void* q = nullptr;
            if (SUCCEEDED(((IUnknown*)real)->QueryInterface(kIidD[t], &q)) && q) {
                ((IUnknown*)q)->Release();
                if (q == real) return t;
            }
        }
    }
    return k;
}
uint32_t Wrap(void* real, int k) {
    if (!real) return 0;
    std::lock_guard<std::recursive_mutex> l(g_lock);
    auto it = g_byReal.find(real);
    if (it != g_byReal.end()) return it->second;
    k = Derived(real, k);
    uint32_t* p = (uint32_t*)Alloc32(16);
    p[0] = Vtable(k);
    uint32_t p32 = (uint32_t)(uintptr_t)p;
    g_byProxy[p32] = {real, k};
    g_byReal[real] = p32;
    return p32;
}
void* Unwrap(uint64_t p32) {
    if (!(uint32_t)p32) return nullptr;
    std::lock_guard<std::recursive_mutex> l(g_lock);
    auto it = g_byProxy.find((uint32_t)p32);
    return it == g_byProxy.end() ? nullptr : it->second.real;
}
void Forget(uint32_t p32) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    auto it = g_byProxy.find(p32);
    if (it == g_byProxy.end()) return;
    // the handle stays the game's (never reused), as in the D3D9 bridge; a new object at that address gets a new one
    auto r = g_byReal.find(it->second.real);
    if (r != g_byReal.end() && r->second == p32) g_byReal.erase(r);
}

// --- structures with another layout in 32-bit ---------------------------------------------------------------------
#pragma pack(push, 4)
struct SwapDesc32 {
    DXGI_MODE_DESC mode;
    DXGI_SAMPLE_DESC sample;
    uint32_t usage, count, hwnd, windowed, effect, flags;
};
struct AdapterDesc32 {   // (DESC1: + Flags)
    WCHAR text[128];
    uint32_t vendor, device, subsys, revision, video, system, shared;
    LUID luid;
    uint32_t flags;
};
struct OutputDesc32 {
    WCHAR name[32];
    RECT coords;
    uint32_t attached, rotation, monitor;
};
struct InputElement32 {
    uint32_t name, index, format, slot, offset, cls, step;
};
struct SoEntry32 {
    uint32_t stream, name, index;
    uint8_t start, count, slot, pad;
};
struct SubData32 {
    uint32_t mem, pitch, slice;
};
#pragma pack(pop)

// bytes of 'rows' rows / 'depth' slices of a mapped sub-resource
bool BlockFormat(DXGI_FORMAT f) {
    return (f >= DXGI_FORMAT_BC1_TYPELESS && f <= DXGI_FORMAT_BC5_SNORM) || (f >= DXGI_FORMAT_BC6H_TYPELESS && f <= DXGI_FORMAT_BC7_UNORM_SRGB);
}
uint32_t MipCount(uint32_t mips, uint32_t w, uint32_t h, uint32_t d) {
    if (mips) return mips;
    uint32_t m = 1, big = w > h ? w : h;
    if (d > big) big = d;
    while (big > 1) big >>= 1, m++;
    return m;
}
// how many initial-data entries a Create call reads: one per sub-resource
uint32_t SubresourceCount(const char* method, const void* desc) {
    if (!desc) return 0;
    if (!strcmp(method, "CreateBuffer")) return 1;
    if (!strcmp(method, "CreateTexture1D")) {
        const D3D11_TEXTURE1D_DESC* d = (const D3D11_TEXTURE1D_DESC*)desc;
        return MipCount(d->MipLevels, d->Width, 1, 1) * (d->ArraySize ? d->ArraySize : 1);
    }
    if (!strcmp(method, "CreateTexture2D")) {
        const D3D11_TEXTURE2D_DESC* d = (const D3D11_TEXTURE2D_DESC*)desc;
        return MipCount(d->MipLevels, d->Width, d->Height, 1) * (d->ArraySize ? d->ArraySize : 1);
    }
    if (!strcmp(method, "CreateTexture3D")) {
        const D3D11_TEXTURE3D_DESC* d = (const D3D11_TEXTURE3D_DESC*)desc;
        return MipCount(d->MipLevels, d->Width, d->Height, d->Depth);
    }
    return 1;
}

// --- Map: a copy below 4 GB per sub-resource ---------------------------------------------------------------------
struct Shadow {
    uint8_t* low = nullptr;
    size_t size = 0;
    void* real = nullptr;     // the mapped real memory while mapped
    bool write = false;
};
std::map<std::pair<uint32_t, uint32_t>, Shadow> g_shadows;   // (resource stand-in, sub-resource)
std::atomic<uint32_t> g_maps{0}, g_draws{0};
size_t MappedBytes(void* res, int k, uint32_t sub, const D3D11_MAPPED_SUBRESOURCE& m) {
    if (k == kD3D11Buffer) {
        D3D11_BUFFER_DESC d = {};
        ((ID3D11Buffer*)res)->GetDesc(&d);
        return d.ByteWidth;
    }
    if (k == kD3D11Texture2D) {
        D3D11_TEXTURE2D_DESC d = {};
        ((ID3D11Texture2D*)res)->GetDesc(&d);
        uint32_t mips = MipCount(d.MipLevels, d.Width, d.Height, 1), mip = sub % mips;
        uint32_t h = d.Height >> mip;
        if (!h) h = 1;
        if (BlockFormat(d.Format)) h = (h + 3) / 4;
        return (size_t)m.RowPitch * h;
    }
    if (k == kD3D11Texture3D) {
        D3D11_TEXTURE3D_DESC d = {};
        ((ID3D11Texture3D*)res)->GetDesc(&d);
        uint32_t mips = MipCount(d.MipLevels, d.Width, d.Height, d.Depth), mip = sub % mips;
        uint32_t dd = d.Depth >> mip;
        return (size_t)m.DepthPitch * (dd ? dd : 1);
    }
    if (k == kD3D11Texture1D) {
        D3D11_TEXTURE1D_DESC d = {};
        ((ID3D11Texture1D*)res)->GetDesc(&d);
        return m.RowPitch ? m.RowPitch : (size_t)d.Width * 16;
    }
    return m.RowPitch;
}

// --- one call -------------------------------------------------------------------------------------------------------
int Told(const char* what, int most) {
    static std::map<std::string, int> n;
    static std::mutex l;
    std::lock_guard<std::mutex> g(l);
    return n[what]++ < most;
}
uint64_t CallD(int k, int m, const uint64_t* a) {
    uint32_t this32 = (uint32_t)a[0];
    void* real = Unwrap(this32);
    if (!real) return 0x80004003;   // E_POINTER
    const MethodSig32& sig = kSigD[k][m];
    const Parsed& ps = g_parsed[k][m];
    const char* name = sig.name;
    const int nc = ps.count;
    uint64_t args[16] = {(uint64_t)real};
    uint64_t outs[16] = {};
    // storage for converted arguments
    std::vector<uint64_t> arrays[16];
    std::vector<D3D11_SUBRESOURCE_DATA> subData;
    std::vector<D3D11_INPUT_ELEMENT_DESC> elems;
    std::vector<D3D11_SO_DECLARATION_ENTRY> soEntries;
    DXGI_SWAP_CHAIN_DESC swap = {};
    DXGI_ADAPTER_DESC1 adapter = {};
    DXGI_OUTPUT_DESC output = {};
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    auto count = [&](const Code& c) -> uint32_t {
        uint64_t v = a[1 + c.n];
        uint32_t n = c.ptr ? ((uint32_t)v ? *(uint32_t*)(uintptr_t)(uint32_t)v : 0) : (uint32_t)v;
        return n > 128 ? 0xFFFFFFFF : n;   // "keep" values (D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL ...)
    };
    for (int i = 0; i < nc; i++) {
        uint64_t v = a[1 + i];
        uint32_t p32 = (uint32_t)v;
        uint64_t& o = args[1 + i];
        const Code& c = ps.c[i];
        switch (c.kind) {
        case 'u': case 'f': case 'p': o = p32; break;
        case 'h': o = (uint64_t)(int64_t)(int32_t)p32; break;
        case 'I':
            o = (uint64_t)Unwrap(v);
            if (p32 && !o) {
                if (Told("unknown object", 10)) Log("32-bit D3D11: %s with an unknown object 0x%08x: refused", name, p32);
                return sig.ret == 'v' ? 0 : 0x80070057;   // E_INVALIDARG
            }
            break;
        case 'A': {
            uint32_t n = count(c);
            if (!p32 || n == 0xFFFFFFFF) { o = p32; break; }
            arrays[i].resize(n ? n : 1);
            const uint32_t* in = (const uint32_t*)(uintptr_t)p32;
            for (uint32_t j = 0; j < n; j++) arrays[i][j] = (uint64_t)Unwrap(in[j]);
            o = (uint64_t)arrays[i].data();
            break;
        }
        case 'G': {
            uint32_t n = count(c);
            if (!p32 || n == 0xFFFFFFFF) { o = 0; break; }
            arrays[i].assign(n ? n : 1, 0);
            o = (uint64_t)arrays[i].data();
            break;
        }
        case 'O': case 'Q': case 'H': o = p32 ? (uint64_t)&outs[i] : 0; break;
        case 'S': {
            if (!p32) { o = 0; break; }
            uint32_t n = SubresourceCount(name, (const void*)(uintptr_t)(uint32_t)a[1]);
            const SubData32* in = (const SubData32*)(uintptr_t)p32;
            subData.resize(n ? n : 1);
            for (uint32_t j = 0; j < n; j++)
                subData[j] = {(const void*)(uintptr_t)in[j].mem, in[j].pitch, in[j].slice};
            o = (uint64_t)subData.data();
            break;
        }
        case 'E': {
            uint32_t n = (uint32_t)a[1 + c.n];
            const InputElement32* in = (const InputElement32*)(uintptr_t)p32;
            elems.resize(n ? n : 1);
            for (uint32_t j = 0; j < n && p32; j++)
                elems[j] = {(LPCSTR)(uintptr_t)in[j].name, in[j].index, (DXGI_FORMAT)in[j].format, in[j].slot, in[j].offset,
                            (D3D11_INPUT_CLASSIFICATION)in[j].cls, in[j].step};
            o = p32 ? (uint64_t)elems.data() : 0;
            break;
        }
        case 'D': {
            uint32_t n = (uint32_t)a[1 + c.n];
            const SoEntry32* in = (const SoEntry32*)(uintptr_t)p32;
            soEntries.resize(n ? n : 1);
            for (uint32_t j = 0; j < n && p32; j++)
                soEntries[j] = {in[j].stream, (LPCSTR)(uintptr_t)in[j].name, in[j].index, in[j].start, in[j].count, in[j].slot};
            o = p32 ? (uint64_t)soEntries.data() : 0;
            break;
        }
        case 'W':
            if (p32) {
                const SwapDesc32* s = (const SwapDesc32*)(uintptr_t)p32;
                swap.BufferDesc = s->mode;
                swap.SampleDesc = s->sample;
                swap.BufferUsage = s->usage;
                swap.BufferCount = s->count;
                swap.OutputWindow = (HWND)(intptr_t)(int32_t)s->hwnd;
                swap.Windowed = s->windowed;
                swap.SwapEffect = (DXGI_SWAP_EFFECT)s->effect;
                swap.Flags = s->flags;
            }
            o = p32 ? (uint64_t)&swap : 0;
            break;
        case 'J': case 'j': o = p32 ? (uint64_t)&adapter : 0; break;
        case 'K': o = p32 ? (uint64_t)&output : 0; break;
        case 'M': o = p32 ? (uint64_t)&mapped : 0; break;
        case 'R':
            if (Told("mapped rect", 3)) Log("32-bit D3D11: %s (DXGI surface map) not bridged", name);
            return 0x80004001;   // E_NOTIMPL
        default: o = p32;
        }
    }
    // before the call
    bool unmap = k == kD3D11DeviceContext && !strcmp(name, "Unmap");
    if (unmap) {
        uint32_t res32 = (uint32_t)a[1], sub = (uint32_t)a[2];
        std::lock_guard<std::recursive_mutex> l(g_lock);
        auto it = g_shadows.find({res32, sub});
        if (it != g_shadows.end() && it->second.real) {
            if (it->second.write) memcpy(it->second.real, it->second.low, it->second.size);
            it->second.real = nullptr;
        }
    }
    if (k == kD3D11DeviceContext && !strncmp(name, "Draw", 4)) g_draws++;
    if ((k == kDXGISwapChain) && !strcmp(name, "Present")) {
        static int frames = 0;
        static DWORD last = GetTickCount(), lastFrames = 0;
        ++frames;
        if (frames <= 3 || GetTickCount() - last >= 2000) {
            Log("32-bit D3D11: %d presents (%lu in %lu ms), %u draws, %u maps", frames, frames - lastFrames, GetTickCount() - last,
                g_draws.exchange(0), g_maps.exchange(0));
            last = GetTickCount();
            lastFrames = frames;
        }
    }
    uint64_t r;
    if (sig.ret == 'f') {   // GetResourceMinLOD
        float f = ((float(STDMETHODCALLTYPE*)(void*, void*))Slot(real, m))(real, (void*)args[1]);
        uint32_t bits;
        memcpy(&bits, &f, 4);
        r = bits;
    } else {
        r = CallAny()(Slot(real, m), args, 1 + nc < 4 ? 4 : 1 + nc);
    }
    bool ok = sig.ret == 'v' || (int32_t)r >= 0;
    if (!ok && sig.ret == 'h' && strcmp(name, "AddRef") && strcmp(name, "Release")) {
        char key[96];
        snprintf(key, sizeof key, "%d.%s", k, name);
        if (Told(key, 3))
            Log("32-bit D3D11: %s -> 0x%08x (args %08x %08x %08x %08x %08x)", name, (uint32_t)r, (uint32_t)a[1], (uint32_t)a[2],
                (uint32_t)a[3], (uint32_t)a[4], (uint32_t)a[5]);
    }
    // after the call: outputs back to the game
    for (int i = 0; i < nc; i++) {
        uint32_t p32 = (uint32_t)a[1 + i];
        const Code& c = ps.c[i];
        if (!p32) continue;
        switch (c.kind) {
        case 'O':
            *(uint32_t*)(uintptr_t)p32 = ok ? Wrap((void*)outs[i], c.n) : 0;
            break;
        case 'Q': {
            uint32_t w = 0;
            if (ok && outs[i]) {
                if ((void*)outs[i] == real) {
                    w = this32;
                } else {
                    const GUID* iid = (const GUID*)(uintptr_t)(uint32_t)a[i];   // the IID before it
                    int want = iid ? FindIid(*iid) : -1;
                    if (want < 0) {
                        if (iid && Told("iid", 20))
                            Log("32-bit D3D11: %s for an interface the bridge does not know {%08lx-%04x-%04x}: refused", name,
                                iid->Data1, iid->Data2, iid->Data3);
                        ((IUnknown*)outs[i])->Release();
                        *(uint32_t*)(uintptr_t)p32 = 0;
                        if (!strcmp(name, "QueryInterface")) r = 0x80004002;   // E_NOINTERFACE
                        break;
                    }
                    w = Wrap((void*)outs[i], want);
                }
            }
            *(uint32_t*)(uintptr_t)p32 = w;
            break;
        }
        case 'G': {
            uint32_t n = count(c);
            if (n == 0xFFFFFFFF) break;
            uint32_t* out = (uint32_t*)(uintptr_t)p32;
            int target = kUnknown;   // the array's interface: from the method name
            if (strstr(name, "ConstantBuffers") || strstr(name, "VertexBuffers") || strstr(name, "SOGetTargets")) target = kD3D11Buffer;
            else if (strstr(name, "ShaderResources")) target = kD3D11ShaderResourceView;
            else if (strstr(name, "Samplers")) target = kD3D11SamplerState;
            else if (strstr(name, "UnorderedAccessViews")) target = kD3D11UnorderedAccessView;
            else if (strstr(name, "RenderTargets")) target = kD3D11RenderTargetView;
            else if (strstr(name, "Shader")) target = kD3D11ClassInstance;
            if (!strcmp(name, "OMGetRenderTargetsAndUnorderedAccessViews"))
                target = i == 1 ? kD3D11RenderTargetView : kD3D11UnorderedAccessView;
            for (uint32_t j = 0; j < n; j++) out[j] = arrays[i][j] ? Wrap((void*)arrays[i][j], target) : 0;
            break;
        }
        case 'H': *(uint32_t*)(uintptr_t)p32 = (uint32_t)outs[i]; break;
        case 'W':
            if (ok && !strcmp(name, "GetDesc")) {
                SwapDesc32* s = (SwapDesc32*)(uintptr_t)p32;
                s->mode = swap.BufferDesc;
                s->sample = swap.SampleDesc;
                s->usage = swap.BufferUsage;
                s->count = swap.BufferCount;
                s->hwnd = (uint32_t)(uintptr_t)swap.OutputWindow;
                s->windowed = swap.Windowed;
                s->effect = swap.SwapEffect;
                s->flags = swap.Flags;
            }
            break;
        case 'J': case 'j':
            if (ok) {
                AdapterDesc32* d = (AdapterDesc32*)(uintptr_t)p32;
                memcpy(d->text, adapter.Description, sizeof d->text);
                d->vendor = adapter.VendorId, d->device = adapter.DeviceId, d->subsys = adapter.SubSysId;
                d->revision = adapter.Revision;
                auto cap = [](SIZE_T s) { return (uint32_t)(s > 0x7FFFFFFF ? 0x7FFFFFFF : s); };
                d->video = cap(adapter.DedicatedVideoMemory), d->system = cap(adapter.DedicatedSystemMemory);
                d->shared = cap(adapter.SharedSystemMemory);
                d->luid = adapter.AdapterLuid;
                if (c.kind == 'j') d->flags = adapter.Flags;
            }
            break;
        case 'K':
            if (ok) {
                OutputDesc32* d = (OutputDesc32*)(uintptr_t)p32;
                memcpy(d->name, output.DeviceName, sizeof d->name);
                d->coords = output.DesktopCoordinates;
                d->attached = output.AttachedToDesktop;
                d->rotation = output.Rotation;
                d->monitor = (uint32_t)(uintptr_t)output.Monitor;
            }
            break;
        case 'M':
            if (ok && k == kD3D11DeviceContext) {   // Map(resource, sub, type, flags, mapped)
                uint32_t res32 = (uint32_t)a[1], sub = (uint32_t)a[2], type = (uint32_t)a[3];
                void* res = Unwrap(res32);
                int rk = kD3D11Resource;
                {
                    std::lock_guard<std::recursive_mutex> l(g_lock);
                    auto it = g_byProxy.find(res32);
                    if (it != g_byProxy.end()) rk = it->second.iface;
                }
                size_t size = MappedBytes(res, rk, sub, mapped);
                std::lock_guard<std::recursive_mutex> l(g_lock);
                Shadow& s = g_shadows[{res32, sub}];
                if (s.size < size) {
                    if (s.low) Free32(s.low);
                    s.low = (uint8_t*)Alloc32(size ? size : 16);
                    s.size = size;
                }
                s.real = mapped.pData;
                s.write = type != D3D11_MAP_READ;
                bool readBack = type == D3D11_MAP_READ || type == D3D11_MAP_READ_WRITE;
                if (readBack && mapped.pData) memcpy(s.low, mapped.pData, size);
                uint32_t* out = (uint32_t*)(uintptr_t)p32;
                out[0] = (uint32_t)(uintptr_t)s.low;
                out[1] = mapped.RowPitch;
                out[2] = mapped.DepthPitch;
                g_maps++;
                if (Told("map", 6))
                    Log("32-bit D3D11: map of 0x%08x (%d) sub %u type %u: %zu bytes, copy %p", res32, rk, sub, type, size, s.low);
            }
            break;
        }
    }
    if (!strcmp(name, "Release") && (uint32_t)r == 0) {
        Forget(this32);
        std::lock_guard<std::recursive_mutex> l(g_lock);
        for (auto it = g_shadows.lower_bound({this32, 0}); it != g_shadows.end() && it->first.first == this32;) {
            Free32(it->second.low);
            it = g_shadows.erase(it);
        }
    }
    return r;
}

// --- d3d11.dll / dxgi.dll for 32-bit programs ---------------------------------------------------------------------
uint64_t B_CreateDXGIFactoryAny(uint64_t riid, uint64_t out, int version) {
    if ((uint32_t)out) *(uint32_t*)(uintptr_t)(uint32_t)out = 0;
    const GUID* iid = (const GUID*)(uintptr_t)(uint32_t)riid;
    void* f = nullptr;
    HRESULT hr = CreateDXGIFactory1(*iid, &f);   // (an app has only the 1 version; it makes the old interfaces too)
    int want = FindIid(*iid);
    if (FAILED(hr) || !f || want < 0) {
        Log("32-bit D3D11: CreateDXGIFactory%s -> 0x%08lx", version ? "1" : "", (unsigned long)hr);
        if (f) ((IUnknown*)f)->Release();
        return FAILED(hr) ? (uint64_t)(uint32_t)hr : 0x80004002;
    }
    *(uint32_t*)(uintptr_t)(uint32_t)out = Wrap(f, want);
    Log("32-bit D3D11: DXGI factory through the bridge");
    return 0;
}
uint64_t B_CreateDXGIFactory(uint64_t riid, uint64_t out) { return B_CreateDXGIFactoryAny(riid, out, 0); }
uint64_t B_CreateDXGIFactory1(uint64_t riid, uint64_t out) { return B_CreateDXGIFactoryAny(riid, out, 1); }
uint64_t B_CreateDXGIFactory2(uint64_t, uint64_t riid, uint64_t out) { return B_CreateDXGIFactoryAny(riid, out, 1); }

uint64_t MakeDevice(uint64_t adapter32, uint64_t type, uint64_t flags, uint64_t levels, uint64_t nlevels, uint64_t sdk,
                    uint64_t dev32, uint64_t got32, uint64_t ctx32, ID3D11Device** devOut) {
    IDXGIAdapter* adapter = (IDXGIAdapter*)Unwrap(adapter32);
    if (adapter) {   // which one the game picked (logged); the device goes on the console's own GPU whatever it was,
                     // as the screen output's does (a device on another adapter draws, but nothing reaches the screen)
        DXGI_ADAPTER_DESC ad = {};
        adapter->GetDesc(&ad);
        Log("32-bit D3D11: the game picked adapter \"%ls\" (vendor 0x%04x): the main GPU is used", ad.Description, ad.VendorId);
        adapter = nullptr;
        type = D3D_DRIVER_TYPE_HARDWARE;
    }
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL got = {};
    HRESULT hr = D3D11CreateDevice(adapter, (D3D_DRIVER_TYPE)(uint32_t)type, nullptr,
                                   ((UINT)flags & ~D3D11_CREATE_DEVICE_DEBUG) | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   (const D3D_FEATURE_LEVEL*)(uintptr_t)(uint32_t)levels,
                                   (UINT)nlevels, (UINT)sdk, &dev, &got, &ctx);
    Log("32-bit D3D11: device 0x%08lx, feature level 0x%x, flags 0x%x", (unsigned long)hr, (unsigned)got, (unsigned)flags);
    if (FAILED(hr)) return (uint32_t)hr;
    if ((uint32_t)got32) *(uint32_t*)(uintptr_t)(uint32_t)got32 = got;
    if ((uint32_t)dev32) *(uint32_t*)(uintptr_t)(uint32_t)dev32 = Wrap(dev, kD3D11Device);
    if ((uint32_t)ctx32) *(uint32_t*)(uintptr_t)(uint32_t)ctx32 = Wrap(ctx, kD3D11DeviceContext);
    // (the stand-ins hold the references the game gets; ones it did not ask for are let go)
    if (!(uint32_t)ctx32) ctx->Release();
    if (devOut) *devOut = dev;
    else if (!(uint32_t)dev32) dev->Release();
    return 0;
}
uint64_t B_D3D11CreateDevice(uint64_t adapter, uint64_t type, uint64_t, uint64_t flags, uint64_t levels, uint64_t nlevels,
                             uint64_t sdk, uint64_t dev, uint64_t got, uint64_t ctx) {
    return MakeDevice(adapter, type, flags, levels, nlevels, sdk, dev, got, ctx, nullptr);
}
// the device, then the swap chain from its factory (on the Xbox the loader's DXGI hooks send it to the screen)
uint64_t B_D3D11CreateDeviceAndSwapChain(uint64_t adapter, uint64_t type, uint64_t, uint64_t flags, uint64_t levels,
                                         uint64_t nlevels, uint64_t sdk, uint64_t desc, uint64_t swap32, uint64_t dev32,
                                         uint64_t got, uint64_t ctx) {
    if ((uint32_t)swap32) *(uint32_t*)(uintptr_t)(uint32_t)swap32 = 0;
    ID3D11Device* dev = nullptr;
    uint64_t hr = MakeDevice(adapter, type, flags, levels, nlevels, sdk, dev32, got, ctx, &dev);
    if ((uint32_t)hr || !(uint32_t)swap32 || !(uint32_t)desc) {
        if (dev && !(uint32_t)dev32) dev->Release();
        return hr;
    }
    const SwapDesc32* s = (const SwapDesc32*)(uintptr_t)(uint32_t)desc;
    DXGI_SWAP_CHAIN_DESC d = {};
    d.BufferDesc = s->mode;
    d.SampleDesc = s->sample;
    d.BufferUsage = s->usage;
    d.BufferCount = s->count;
    d.OutputWindow = (HWND)(intptr_t)(int32_t)s->hwnd;
    d.Windowed = s->windowed;
    d.SwapEffect = (DXGI_SWAP_EFFECT)s->effect;
    d.Flags = s->flags;
    IDXGIDevice* xdev = nullptr;
    IDXGIAdapter* xad = nullptr;
    IDXGIFactory* fac = nullptr;
    IDXGISwapChain* sc = nullptr;
    dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&xdev);
    if (xdev) xdev->GetAdapter(&xad);
    if (xad) xad->GetParent(__uuidof(IDXGIFactory), (void**)&fac);
    HRESULT h = fac ? fac->CreateSwapChain(dev, &d, &sc) : E_FAIL;
    Log("32-bit D3D11: swap chain %ux%u format %u, %u buffers -> 0x%08lx", d.BufferDesc.Width, d.BufferDesc.Height,
        (unsigned)d.BufferDesc.Format, d.BufferCount, (unsigned long)h);
    if (fac) fac->Release();
    if (xad) xad->Release();
    if (xdev) xdev->Release();
    if (!(uint32_t)dev32) dev->Release();
    if (FAILED(h)) return (uint32_t)h;
    *(uint32_t*)(uintptr_t)(uint32_t)swap32 = Wrap(sc, kDXGISwapChain);
    return 0;
}
}  // namespace

void* FindD3D11Bridge32(const char* dll, const char* func, int& args) {
    if (!_stricmp(dll, "dxgi.dll")) {
        if (!strcmp(func, "CreateDXGIFactory")) return args = 2, (void*)B_CreateDXGIFactory;
        if (!strcmp(func, "CreateDXGIFactory1")) return args = 2, (void*)B_CreateDXGIFactory1;
        if (!strcmp(func, "CreateDXGIFactory2")) return args = 3, (void*)B_CreateDXGIFactory2;
        return nullptr;
    }
    if (!_stricmp(dll, "d3d11.dll")) {
        if (!strcmp(func, "D3D11CreateDevice")) return args = 10, (void*)B_D3D11CreateDevice;
        if (!strcmp(func, "D3D11CreateDeviceAndSwapChain")) return args = 12, (void*)B_D3D11CreateDeviceAndSwapChain;
    }
    return nullptr;
}

}  // namespace arcade
