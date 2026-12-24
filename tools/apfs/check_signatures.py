"""verify page hashes of every arm64e/arm64 slice's CodeDirectory: tools/apfs/check_signatures.py FILES..."""
import sys,struct,hashlib
ok=bad=pages=0
for p in sys.argv[1:]:
    d=open(p,'rb').read();sl=[]
    if d[:4]==b'\xca\xfe\xba\xbe':
        for i in range(struct.unpack('>I',d[4:8])[0]):
            c,s,o,l,a=struct.unpack('>5I',d[8+20*i:28+20*i]);sl.append(d[o:o+l])
    elif d[:4]==b'\xcf\xfa\xed\xfe':sl=[d]
    elif d[:7]==b'dyld_v1':
        o,l=struct.unpack('<QQ',d[40:56]);sl=[(d,o)]
    for m in sl:
        if isinstance(m,tuple):m,so=m
        else:
            so=None;n=struct.unpack('<I',m[16:20])[0];q=32
            for _ in range(n):
                c,l=struct.unpack('<II',m[q:q+8])
                if c==0x1d:so=struct.unpack('<I',m[q+8:q+12])[0]
                q+=l
        if not so:continue
        for i in range(struct.unpack('>I',m[so+8:so+12])[0]):
            t,o=struct.unpack('>II',m[so+12+8*i:so+20+8*i])
            if t:continue
            c=so+o;h=struct.unpack('>4I',m[c+8:c+24]);ho,=struct.unpack('>I',m[c+16:c+20]);nc,cl=struct.unpack('>II',m[c+28:c+36]);hs,ht,_,ps=m[c+36:c+40]
            if not cl:cl,=struct.unpack('>Q',m[c+56:c+64])
            H=hashlib.sha1 if ht==1 else hashlib.sha256;P=1<<ps;good=True
            for j in range(nc):
                pages+=1
                if H(m[j*P:min((j+1)*P,cl)]).digest()[:hs]!=m[c+ho+j*hs:c+ho+(j+1)*hs]:good=False
            ok+=good;bad+=not good
            if not good:print('BAD',p)
print('code directories ok',ok,'bad',bad,'pages',pages)
