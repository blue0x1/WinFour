# Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
# minimal Windows x64 bitmap kernel dump reader: modules + VA reads
import struct, sys, bisect
class Dump:
    def __init__(s, path):
        s.f=open(path,'rb'); h=s.f.read(0x2040)
        s.cr3=struct.unpack_from('<Q',h,0x10)[0]
        s.psl=struct.unpack_from('<Q',h,0x20)[0]
        s.bug=struct.unpack_from('<I',h,0x38)[0]
        s.par=struct.unpack_from('<4Q',h,0x40)
        hs,pages,bits=struct.unpack_from('<QQQ',h,0x2020)
        s.f.seek(0x2038); bm=s.f.read((bits+7)//8)
        s.map={}; i=0
        for byte_i,b in enumerate(bm):
            if not b: continue
            for k in range(8):
                if b>>k&1: s.map[byte_i*8+k]=i; i+=1
        # recount in order
        s.map={}; i=0
        for byte_i,b in enumerate(bm):
            for k in range(8):
                if b>>k&1: s.map[byte_i*8+k]=i; i+=1
        s.base=hs
    def phys(s,pa,n):
        out=b''
        while n>0:
            pfn=pa>>12; off=pa&0xfff; c=min(n,0x1000-off)
            if pfn not in s.map: return None
            s.f.seek(s.base+s.map[pfn]*0x1000+off); out+=s.f.read(c); pa+=c; n-=c
        return out
    def v2p(s,va):
        t=s.cr3&~0xfff
        for lvl,sh in enumerate((39,30,21,12)):
            e=s.phys(t+((va>>sh)&0x1ff)*8,8)
            if e is None: return None
            e=struct.unpack('<Q',e)[0]
            if not e&1: return None
            if lvl in(1,2) and e&0x80:
                m=(1<<sh)-1; return (e&0xffffffffff000&~m)|(va&m)
            t=e&0xffffffffff000
        return t|(va&0xfff)
    def read(s,va,n):
        out=b''
        while n>0:
            c=min(n,0x1000-(va&0xfff)); pa=s.v2p(va)
            if pa is None: return None
            d=s.phys(pa,c)
            if d is None: return None
            out+=d; va+=c; n-=c
        return out
    def q(s,va): d=s.read(va,8); return struct.unpack('<Q',d)[0] if d else None
    def modules(s):
        res=[]; e=s.q(s.psl)
        while e and e!=s.psl and len(res)<500:
            base=s.q(e+0x30); size=struct.unpack('<I',s.read(e+0x40,4))[0]
            ln,_,buf=struct.unpack('<HHxxxxQ',s.read(e+0x58,16))
            name=(s.read(buf,ln) or b'').decode('utf-16le','replace')
            res.append((base,size,name)); e=s.q(e)
        return res
if __name__=='__main__':
    d=Dump(sys.argv[1])
    print('bugcheck %x'%d.bug,[hex(p) for p in d.par])
    mods=d.modules(); print(len(mods),'modules')
    for a in [d.par[1]]+[int(x,16) for x in sys.argv[2:]]:
        for b,sz,n in mods:
            if b<=a<b+sz: print(hex(a),'=',n,'+',hex(a-b))
    for b,sz,n in mods:
        if 'amd' in n.lower() or 'ntoskrnl' in n.lower() or 'dxgkrnl' in n.lower(): print(hex(b),hex(sz),n)
