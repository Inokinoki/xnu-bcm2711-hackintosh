#!/usr/bin/env python3
"""Extract an APFS volume image, decmpfs files expanded.

  tools/apfs/extract.py IMG OUTDIR META.json [regex of paths to keep]

META.json gets {path: [mode, uid, gid]} for tools/mkhfsroot.py --meta. Read-only, first volume, unencrypted. Reads both
the system volume and the sealed cryptex of a macOS restore image. LIBS (default build/apfs) holds liblzvn.so and
libzbm.so, see docs/arm64e-on-a72.md."""
import sys,os,re,struct,json,mmap,ctypes,zlib,stat
from multiprocessing import Pool
S=os.path.abspath(os.environ.get('LIBS',os.path.dirname(os.path.abspath(__file__))+'/../../build/apfs'))
lv=ctypes.CDLL(S+'/liblzvn.so');lv.lzvn_dec.restype=ctypes.c_long
zb=ctypes.CDLL(S+'/libzbm.so')
U=struct.unpack_from
f=open(sys.argv[1],'rb');M=mmap.mmap(f.fileno(),0,prot=mmap.PROT_READ)
BS=U('<I',M,36)[0]
def blk(n):return M[n*BS:(n+1)*BS]
def node(b):
    fl,lv,n=U('<HHI',b,32);to,tl=U('<HH',b,40);ks=56+to+tl;ve=BS-(40 if fl&1 else 0);r=[]
    for i in range(n):
        if fl&4:
            k,v=U('<HH',b,56+to+4*i);r.append((b[ks+k:ks+k+16],b[ve-v:ve-v+16] if v!=0xffff else b''))
        else:
            k,kl,v,vl=U('<HHHH',b,56+to+8*i);r.append((b[ks+k:ks+k+kl],b[ve-v:ve-v+vl]))
    return lv,r
def omap(o):
    d={}
    def w(p):
        lv,r=node(blk(p))
        for k,v in r:
            if lv:w(U('<Q',v)[0])
            else:
                oid,x=U('<QQ',k)
                if oid not in d or d[oid][0]<x:d[oid]=(x,U('<Q',v,8)[0])
    w(U('<Q',blk(o),48)[0]);return d
def meta():
    sb=blk(0);n,=U('<I',sb,104);base,=U('<Q',sb,112);best=sb
    for i in range(n&0x7fffffff):
        b=blk(base+i)
        if b[32:36]==b'NXSB' and U('<Q',b,16)[0]>U('<Q',best,16)[0]:best=b
    co=omap(U('<Q',best,160)[0]);ap=blk(co[U('<Q',best,184)[0]][1]);assert ap[32:36]==b'APSB'
    inc,=U('<Q',ap,56);print('incompat',hex(inc),'name',ap[704:960].split(b'\0')[0])
    vo=omap(U('<Q',ap,128)[0]);ino={};ext={};xa={};kids={}
    rt,=U('<Q',ap,136);st=[rt]
    while st:
        lv,r=node(blk(vo[st.pop()][1]))
        if lv:st+=[U('<Q',v)[0]+(rt if inc&0x20 else 0) for _,v in r];continue
        for k,v in r:
            h,=U('<Q',k);t=h>>60;o=h&(1<<60)-1
            if t==3:
                priv,=U('<Q',v,8);mt,=U('<Q',v,24);fl,uid,gid,mode=U('<IIIH',v,68);size=0
                if len(v)>92:
                    nx,=U('<H',v,92);p=96+4*nx
                    for i in range(nx):
                        xt,_,xs=U('<BBH',v,96+4*i)
                        if xt==8:size,=U('<Q',v,p)
                        p+=xs+7&~7
                ino[o]=(priv,mode,uid,gid,fl,size,mt//10**9)
            elif t==8:
                l,b=U('<QQ',v);ext.setdefault(o,[]).append((U('<Q',k,8)[0],l&(1<<56)-1,b))
            elif t==4:
                nl,=U('<H',k,8);nm=k[10:10+nl-1].decode();xf,xl=U('<HH',v)
                if nm in('com.apple.decmpfs','com.apple.ResourceFork','com.apple.fs.symlink'):
                    xa.setdefault(o,{})[nm]=v[4:4+xl] if xf&2 else U('<QQ',v,4)
            elif t==9:
                nl=U('<I',k,8)[0]&0x3ff;kids.setdefault(o,[]).append((k[12:12+nl-1].decode(),U('<Q',v)[0]))
    if inc&0x20:
        def fx(p):
            lv,r=node(blk(p))
            for k,v in r:
                if lv:fx(U('<Q',v)[0])
                else:
                    o,a=U('<QQ',k);l,b=U('<QQ',v);ext.setdefault(o,[]).append((a,l&(1<<56)-1,b))
        fx(U('<Q',ap,1032)[0])
    return ino,ext,xa,kids
def stream(o,size):
    out=bytearray(size)
    for a,l,b in EXT.get(o,()):
        if b and a<size:n=min(l,size-a);out[a:a+n]=M[b*BS:b*BS+n]
    return bytes(out)
def lzvn(c,n):
    d=ctypes.create_string_buffer(n);u=ctypes.c_long()
    r=lv.lzvn_dec(d,ctypes.c_long(n),c,ctypes.c_long(len(c)),ctypes.byref(u));assert r==n,(r,n,u.value,len(c));return d.raw
def zbm(c,n):
    d=ctypes.create_string_buffer(n);ol=ctypes.c_size_t()
    r=zb.zbm_decompress(d,ctypes.c_size_t(n),c,ctypes.c_size_t(len(c)),ctypes.byref(ol));assert r==0 and ol.value==n,(r,n);return d.raw
def chunk(ty,c,n):
    if ty in(3,4):return c[1:1+n] if c[0]&15==15 else zlib.decompress(c)
    if ty in(7,8):return c[1:1+n] if c[0]==6 else lzvn(c,n)
    if ty in(13,14):return c[1:1+n] if c[0]==0xff and len(c)==n+1 else zbm(c,n)
    if ty in(9,10):return c[1:1+n]
    if ty==1:return c[:n]
    raise ValueError('type %d'%ty)
def job(a):
    o,path=a
    try:
        priv,mode,uid,gid,fl,size,mt=INO[o];x=XA.get(o,{});dc=x.get('com.apple.decmpfs')
        with open(path,'wb') as w:
            if dc is not None and fl&0x20:
                if isinstance(dc,tuple):dc=stream(*dc)
                ty,size=U('<IQ',dc,4)
                if ty in(4,8,10,14):
                    rf=x['com.apple.ResourceFork'];rf=stream(*rf) if isinstance(rf,tuple) else rf
                    nc=(size+65535)//65536
                    if ty==4:
                        do,=U('>I',rf);n,=U('<I',rf,do+4);tb=[(do+4+a,l) for a,l in struct.iter_unpack('<II',rf[do+8:do+8+8*n])]
                    else:
                        ot=U('<%dI'%(nc+1),rf);tb=[(ot[i],ot[i+1]-ot[i]) for i in range(nc)]
                    for i in range(nc):w.write(chunk(ty,rf[tb[i][0]:sum(tb[i])],min(65536,size-65536*i)))
                elif size:w.write(chunk(ty,dc[16:],size))
            else:
                w.truncate(size)
                for a,l,b in EXT.get(priv,()):
                    if b and a<size:w.seek(a);w.write(M[b*BS:b*BS+min(l,size-a)])
        assert os.path.getsize(path)==size
        os.chmod(path,mode&0o777|0o600);os.utime(path,(mt,mt));return None
    except Exception as e:return '%s: %r'%(path,e)
if __name__=='__main__':
    INO,EXT,XA,KIDS=meta();out=sys.argv[2];keep=re.compile(sys.argv[4]) if len(sys.argv)>4 else None
    print(len(INO),'inodes');jobs=[];mj={};first={};bad=[];os.makedirs(out,exist_ok=True)
    def walk(d,rel):
        for nm,o in KIDS.get(d,()):
            r=rel+nm;i=INO[o];m=i[1]
            if stat.S_ISDIR(m):
                if keep and not keep.match(r+'/'):continue
                os.makedirs(f'{out}/{r}',exist_ok=True);mj[r]=[m&0o7777,i[2],i[3]];walk(o,r+'/');continue
            if keep and not keep.match(r):continue
            mj[r]=[m&0o7777,i[2],i[3]]
            if stat.S_ISLNK(m):
                t=XA[o]['com.apple.fs.symlink'];t=stream(*t) if isinstance(t,tuple) else t
                if os.path.lexists(f'{out}/{r}'):os.unlink(f'{out}/{r}')
                os.symlink(t.rstrip(b'\0').decode(),f'{out}/{r}')
            elif stat.S_ISREG(m):
                if o in first:bad.append((first[o],r))
                else:first[o]=r;jobs.append((o,f'{out}/{r}'))
            else:print('special',r,oct(m))
    sys.setrecursionlimit(10000);walk(2,'')
    with Pool(4) as p:err=[e for e in p.imap_unordered(job,jobs,32) if e]
    for a,b in bad:
        if os.path.lexists(f'{out}/{b}'):os.unlink(f'{out}/{b}')
        os.link(f'{out}/{a}',f'{out}/{b}')
    json.dump(mj,open(sys.argv[3],'w'))
    print(len(jobs),'files',len(bad),'hard links',len(err),'errors');print('\n'.join(err[:20]))
