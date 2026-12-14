import pefile, capstone, struct, sys
pe=pefile.PE(sys.argv[1])
IB=pe.OPTIONAL_HEADER.ImageBase
img=pe.get_memory_mapped_image()
imports={}
for d in pe.DIRECTORY_ENTRY_IMPORT:
    for im in d.imports: imports[im.address]=(d.dll.decode()+'!'+(im.name or b'').decode())
md=capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
def dis(rva, before=0x40, after=0xa0):
    st=rva-before
    for ins in md.disasm(img[st:rva+after], IB+st):
        note=''
        if '[0x' in ins.op_str:
            try:
                a=int(ins.op_str.split('[0x')[1].split(']')[0],16); note=imports.get(a,'')
            except: pass
        print(hex(ins.address-IB), ins.mnemonic, ins.op_str, note)
def find_refs(va):
    needle=struct.pack('<I',va); hits=[]
    for s in pe.sections:
        if s.Characteristics & 0x20000000:
            data=img[s.VirtualAddress:s.VirtualAddress+s.Misc_VirtualSize]
            i=data.find(needle)
            while i!=-1: hits.append(s.VirtualAddress+i); i=data.find(needle,i+1)
    return hits
if sys.argv[2]=='ref':
    off=int(sys.argv[3],16); rva=pe.get_rva_from_offset(off); print('va',hex(IB+rva), [s.Name for s in pe.sections])
    for h in find_refs(IB+rva)[:3]: dis(h); print('----')
else:
    dis(int(sys.argv[3],16), int(sys.argv[4],0) if len(sys.argv)>4 else 0x40, int(sys.argv[5],0) if len(sys.argv)>5 else 0xa0)
