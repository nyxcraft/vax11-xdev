# mkgap.py -- emit a minimal ELF32-VAX EXECUTABLE with a deliberate vaddr
# GAP between the text and data segments (text @0x1000, data @0x8000), so
# das's address model is exercised on a layout our own linker never produces
# (ld makes text and data page-contiguous).  The one instruction, `movl _dat,r0',
# references data across the gap; a correct das resolves it to `_dat'.  Written
# by hand because no tool in this repo lays out a non-contiguous VAX ELF.
#   usage: python3 mkgap.py <out.elf>
import struct, sys
LE=lambda n,v: v.to_bytes(n,'little')
# Layout: ehdr(52) + 2 phdrs(32 each) = file 0..116(0x74).  Code at file 0x74,
# vaddr 0x1074 (text LOAD vaddr 0x1000, off 0).  Data LOAD vaddr 0x8000 -- a GAP.
TVA=0x1000; DVA=0x8000
code_off=0x74; code_va=TVA+code_off            # 0x1074
# movl _dat,r0 ; halt   -- D0 EF <disp4> 50 00 ; disp rel to byte after disp
# movl at code_va: D0@+0 EF@+1 disp@+2..+5 50@+6 halt@+7 ; PC after disp = code_va+6
disp=(DVA-(code_va+6)) & 0xffffffff
text=bytes([0xD0,0xEF])+LE(4,disp)+bytes([0x50,0x00])
tsz=len(text)
data=LE(4,0x1234); dsz=len(data)
data_off=code_off+tsz
# section string table
shstr=b'\0.text\0.data\0.symtab\0.strtab\0.shstrtab\0'
def so(n): return shstr.index(b'\0'+n+b'\0')+1
# symbols: null, _start(text), _dat(data)
strtab=b'\0_start\0_dat\0'
def st(n): return strtab.index(b'\0'+n+b'\0')+1
def sym(nm,val,shndx,info): return LE(4,nm)+LE(4,val)+LE(4,0)+bytes([info,0])+LE(2,shndx)
syms=sym(0,0,0,0)+sym(st(b'_start'),code_va,1,0x10)+sym(st(b'_dat'),DVA,2,0x11) # 0x10 GLOBAL NOTYPE, 0x11 GLOBAL OBJECT
sym_off=data_off+dsz
str_off=sym_off+len(syms)
shstr_off=str_off+len(strtab)
sh_off=(shstr_off+len(shstr)+3)&~3
# section headers: null,.text,.data,.symtab,.strtab,.shstrtab
def shdr(nm,typ,fl,addr,off,size,link,info,al,ent): return LE(4,nm)+LE(4,typ)+LE(4,fl)+LE(4,addr)+LE(4,off)+LE(4,size)+LE(4,link)+LE(4,info)+LE(4,al)+LE(4,ent)
shs=shdr(0,0,0,0,0,0,0,0,0,0)
shs+=shdr(so(b'.text'),1,6,code_va,code_off,tsz,0,0,4,0)      # PROGBITS AX
shs+=shdr(so(b'.data'),1,3,DVA,data_off,dsz,0,0,4,0)         # PROGBITS WA
shs+=shdr(so(b'.symtab'),2,0,0,sym_off,len(syms),4,1,4,16)   # SYMTAB link=strtab(4)
shs+=shdr(so(b'.strtab'),3,0,0,str_off,len(strtab),0,0,1,0)
shs+=shdr(so(b'.shstrtab'),3,0,0,shstr_off,len(shstr),0,0,1,0)
ehdr=b'\x7fELF'+bytes([1,1,1,0])+b'\0'*8
ehdr+=LE(2,2)+LE(2,75)+LE(4,1)+LE(4,code_va)+LE(4,52)+LE(4,sh_off)+LE(4,0)
ehdr+=LE(2,52)+LE(2,32)+LE(2,2)+LE(2,40)+LE(2,6)+LE(2,5)
def phdr(typ,off,va,fsz,msz,fl,al): return LE(4,typ)+LE(4,off)+LE(4,va)+LE(4,va)+LE(4,fsz)+LE(4,msz)+LE(4,fl)+LE(4,al)
phs=phdr(1,0,TVA,code_off+tsz,code_off+tsz,5,0x1000)+phdr(1,data_off,DVA,dsz,dsz,6,0x1000)
buf=bytearray(sh_off+len(shs))
buf[0:52]=ehdr; buf[52:52+64]=phs
buf[code_off:code_off+tsz]=text; buf[data_off:data_off+dsz]=data
buf[sym_off:sym_off+len(syms)]=syms; buf[str_off:str_off+len(strtab)]=strtab
buf[shstr_off:shstr_off+len(shstr)]=shstr; buf[sh_off:sh_off+len(shs)]=shs
open(sys.argv[1],'wb').write(buf)
print("gapped ELF: text va=0x%x code@0x%x, data va=0x%x, movl disp=0x%x"%(TVA,code_va,DVA,disp))
