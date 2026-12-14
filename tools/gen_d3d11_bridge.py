# Copyright (c) 2026 Skitzelles - part of Game Vault's arcade loader, GPL-3.0.
# gen_d3d11_bridge.py: writes src/d3d11_sig32.inc from the Windows SDK's d3d11.h and dxgi.h - every method of the
# Direct3D 11 and DXGI interfaces a 32-bit game uses, in vtable order (the C vtables in the headers list inherited
# methods too), with a code per argument for the 32-bit -> 64-bit bridge (d3d11_bridge32.cpp):
#   u  32-bit number (UINT, BOOL, INT, enums, SIZE_T)     f  float     h  handle by value (HWND, HANDLE: sign-extended)
#   p  pointer to data with the same layout in 32 and 64 bit (REFIID too)
#   I  interface in (stand-in swapped for the real object)       O<n>  one interface out (wrapped as interface n)
#   A<k>  array of interfaces in, its count in argument k (k*: argument k points to the count)
#   G<k>  array of interfaces out, its count in argument k (k*: argument k points to the count)
#   Q  void** after an IID (QueryInterface, GetParent, GetBuffer, ...): wrapped as the interface of that IID
#   S  D3D11_SUBRESOURCE_DATA* (initial data of a Create call)   M  D3D11_MAPPED_SUBRESOURCE* (Map)
#   E<k>  D3D11_INPUT_ELEMENT_DESC* with k elements            D<k>  D3D11_SO_DECLARATION_ENTRY* with k entries
#   W  DXGI_SWAP_CHAIN_DESC*   J  DXGI_ADAPTER_DESC*   j  DXGI_ADAPTER_DESC1*   K  DXGI_OUTPUT_DESC*
#   H  HWND* / HANDLE* out (4 bytes for the game)   R  DXGI_MAPPED_RECT* (not bridged: the call is refused)
# and a return code: h HRESULT / number, f float, v void.
import re, sys
from pathlib import Path

INC = Path(r"C:/Program Files (x86)/Windows Kits/10/Include/10.0.26100.0")
SRC = (INC / "um" / "d3d11.h").read_text(encoding="latin-1") + (INC / "shared" / "dxgi.h").read_text(encoding="latin-1")
IFACES = [
    "IUnknown",
    # DXGI
    "IDXGIObject", "IDXGIDeviceSubObject", "IDXGIResource", "IDXGIKeyedMutex", "IDXGISurface", "IDXGISurface1",
    "IDXGIAdapter", "IDXGIOutput", "IDXGISwapChain", "IDXGIFactory", "IDXGIDevice", "IDXGIFactory1", "IDXGIAdapter1",
    "IDXGIDevice1",
    # Direct3D 11
    "ID3D11DeviceChild", "ID3D11DepthStencilState", "ID3D11BlendState", "ID3D11RasterizerState", "ID3D11Resource",
    "ID3D11Buffer", "ID3D11Texture1D", "ID3D11Texture2D", "ID3D11Texture3D", "ID3D11View", "ID3D11ShaderResourceView",
    "ID3D11RenderTargetView", "ID3D11DepthStencilView", "ID3D11UnorderedAccessView", "ID3D11VertexShader",
    "ID3D11HullShader", "ID3D11DomainShader", "ID3D11GeometryShader", "ID3D11PixelShader", "ID3D11ComputeShader",
    "ID3D11InputLayout", "ID3D11SamplerState", "ID3D11Asynchronous", "ID3D11Query", "ID3D11Predicate", "ID3D11Counter",
    "ID3D11ClassInstance", "ID3D11ClassLinkage", "ID3D11CommandList", "ID3D11DeviceContext", "ID3D11Device",
]
index = {n: i for i, n in enumerate(IFACES)}


def clean(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"DECLSPEC_XFGVIRT\([^)]*\)", " ", text)
    # SAL annotations, with their (possibly nested) arguments
    out, i = [], 0
    while i < len(text):
        m = re.match(r"_(?:_)?[A-Za-z][A-Za-z0-9]*_(?:[A-Za-z0-9_]*)", text[i:])
        if m and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")):
            j = i + m.end()
            while j < len(text) and text[j] == " ":
                j += 1
            if j < len(text) and text[j] == "(":
                depth = 0
                while j < len(text):
                    if text[j] == "(":
                        depth += 1
                    elif text[j] == ")":
                        depth -= 1
                        if depth == 0:
                            j += 1
                            break
                    j += 1
                i = j
            else:
                i = i + m.end()
            out.append(" ")
            continue
        out.append(text[i])
        i += 1
    return "".join(out)


def split_param(p):
    p = " ".join(p.split())
    m = re.match(r"^(.*?)(\w+)\s*(\[\s*\w*\s*\])?$", p)
    typ, name, arr = m.group(1).strip(), m.group(2), m.group(3)
    if arr:
        typ += "*"
    return typ, name


def param_codes(iface, method, params):
    names = [split_param(p)[1] for p in params]
    types = [split_param(p)[0] for p in params]
    codes = []

    def count_index(i):
        # the count of an array argument: the nearest "Num..." argument (before it first, then after)
        cands = [j for j, n in enumerate(names) if re.match(r"p?Num", n)]
        before = [j for j in cands if j < i]
        after = [j for j in cands if j > i]
        j = before[-1] if before else after[0] if after else None
        if j is None:
            sys.exit("no count for %s.%s %s" % (iface, method, names[i]))
        return "%d%s" % (j, "*" if types[j].rstrip().endswith("*") else "")

    for i, (t, n) in enumerate(zip(types, names)):
        tt = re.sub(r"\bconst\b|\bCONST\b", "", t).replace(" ", "")
        const_arr = re.search(r"\*const\*$", t.replace(" ", "")) is not None
        base = re.match(r"(I\w+)\*+$", tt)
        if tt in ("REFIID", "REFGUID"):
            codes.append("p")
        elif tt == "void**" or (tt == "void**" and i > 0):
            codes.append("Q")
        elif base and tt.endswith("**"):
            target = base.group(1)
            if target not in index:
                sys.exit("unknown interface %s in %s.%s" % (target, iface, method))
            if const_arr:
                codes.append("A" + count_index(i))
            elif any(re.match(r"p?Num", x) for x in names) and n.startswith("pp") and (n.endswith("s") or n == "ppClassInstances") \
                    and n not in ("ppDepthStencilView",):
                codes.append("G" + count_index(i))
            else:
                codes.append("O%d" % index[target])
        elif base and tt.endswith("*"):
            codes.append("I")
        elif tt == "D3D11_SUBRESOURCE_DATA*":
            codes.append("S")
        elif tt == "D3D11_MAPPED_SUBRESOURCE*":
            codes.append("M")
        elif tt == "D3D11_INPUT_ELEMENT_DESC*":
            codes.append("E" + count_index(i))
        elif tt == "D3D11_SO_DECLARATION_ENTRY*":
            codes.append("D" + count_index(i))
        elif tt == "DXGI_SWAP_CHAIN_DESC*":
            codes.append("W")
        elif tt == "DXGI_ADAPTER_DESC*":
            codes.append("J")
        elif tt == "DXGI_ADAPTER_DESC1*":
            codes.append("j")
        elif tt == "DXGI_OUTPUT_DESC*":
            codes.append("K")
        elif tt == "DXGI_MAPPED_RECT*":
            codes.append("R")
        elif tt in ("HWND*", "HANDLE*"):
            codes.append("H")
        elif tt in ("HWND", "HANDLE", "HMONITOR", "HDC"):
            codes.append("h")
        elif tt in ("FLOAT", "float"):
            codes.append("f")
        elif tt.endswith("*") or tt.startswith("LP"):
            codes.append("p")
        else:
            codes.append("u")
    return codes


out = ["// generated by tools/gen_d3d11_bridge.py from the Windows SDK d3d11.h and dxgi.h - do not edit",
       "static const MethodSig32 kSigD[][128] = {"]
counts = []
for name in IFACES:
    if name == "IUnknown":
        rows = ['{"QueryInterface", \'h\', "p Q"}', '{"AddRef", \'h\', ""}', '{"Release", \'h\', ""}']
    else:
        m = re.search(r"typedef struct %sVtbl\s*\{(.*?)END_INTERFACE" % name, SRC, re.S)
        if not m:
            sys.exit("no vtable for " + name)
        body = clean(m.group(1))
        rows = []
        for ret, mname, params in re.findall(r"([\w ]+?)\s*\(\s*STDMETHODCALLTYPE\s*\*(\w+)\s*\)\s*\((.*?)\)\s*;", body, re.S):
            ret = " ".join(ret.split())
            plist = [p.strip() for p in params.split(",")][1:]   # without "This"
            plist = [p for p in plist if p]
            rcode = "f" if ret in ("FLOAT", "float") else "v" if ret == "void" else "h"
            codes = param_codes(name, mname, plist)
            rows.append('{"%s", \'%s\', "%s"}' % (mname, rcode, " ".join(codes)))
    counts.append(len(rows))
    out.append("    { // %d %s: %d methods" % (index[name], name, len(rows)))
    for r in rows:
        out.append("        " + r + ",")
    out.append("    },")
out.append("};")
iids = []
GUIDSRC = SRC
for name in IFACES:
    if name == "IUnknown":
        iids.append("{0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}}")
        continue
    m = re.search(r'MIDL_INTERFACE\("([0-9a-fA-F-]+)"\)\s*\n\s*%s\b' % name, GUIDSRC)
    if not m:
        sys.exit("no IID for " + name)
    g = m.group(1).split("-")
    b = g[3] + g[4]
    iids.append("{0x%s, 0x%s, 0x%s, {%s}}" % (g[0], g[1], g[2], ", ".join("0x" + b[k:k + 2] for k in range(0, 16, 2))))
out.append("static const GUID kIidD[] = {\n    %s};" % ",\n    ".join(iids))
out.append("static const int kMethodsD[] = {%s};" % ", ".join(map(str, counts)))
out.append("enum IfaceD { %s };" % ", ".join("k%s = %d" % (n[1:], i) for i, n in enumerate(IFACES)))
out.append("static const int kIfacesD = %d;" % len(IFACES))
Path(__file__).resolve().parent.parent.joinpath("src", "d3d11_sig32.inc").write_text("\n".join(out) + "\n", encoding="utf-8")
print(dict(zip(IFACES, counts)))
