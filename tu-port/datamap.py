import os  # MGR_WORK: the folder holding mgr/ (base) and mgr-tu/ (title update)
src=open(os.environ['MGR_WORK']+'/mgr/tools/tu_match.py').read().split('st=sorted(HA)')[0]
import builtins;_p=print
exec(src.replace('print(','(lambda *x:None)(').replace("__file__","'/x'"))
def refs(d,s,n):
    r={};o=[]
    for k,w in enumerate(struct.unpack_from('>%dI'%n,d,s-B)):
        op=w>>26;rd=w>>21&31;ra=w>>16&31;i=w&0xffff;si=i-65536 if i&0x8000 else i
        if op==15:
            if ra==0: r[rd]=i<<16
            elif ra in r: r[rd]=(r[ra]+(i<<16))&0xffffffff
            else: r.pop(rd,None)
            continue
        if op==14:
            if ra in r and ra: r[rd]=(r[ra]+si)&0xffffffff;o.append((k,r[rd]))
            else:r.pop(rd,None)
            continue
        if op==24:
            if rd in r: r[ra]=r[rd]|i;o.append((k,r[ra]))
            else:r.pop(ra,None)
            continue
        if 32<=op<=55 or op in(58,62):
            if ra in r: o.append((k,(r[ra]+(si if op<56 else si&~3))&0xffffffff))
            if op in(32,33,34,35,40,41,42,43): r.pop(rd,None)
            if op==58: r.pop(rd,None)
            continue
        if op in(31,):
            # dest rd for arithmetic, ra for logical
            xo=w>>1&0x3ff
            if xo in(444,28,124,24,536,792,824,26,922,954,60,284,316,412,476): r.pop(ra,None)
            elif xo in(266,40,235,104,23,87,279,343,20,8,10,136,138,202,234,232,200,339,371,491,459,55,119,311): r.pop(rd,None)
            continue
        if op in(21,20,23,28,29,25,26,27): r.pop(ra,None)
        if op in(7,8,12,13): r.pop(rd,None)
        if op==18 and w&1:
            for q in list(r):
                if q<14: r.pop(q)
    return o
V=collections.defaultdict(collections.Counter)
for x,y in M.items():
    if x in HA and y in HB and HA[x][0]==HB[y][0]:
        ra_,rb=refs(a,x,HA[x][2]),refs(b,y,HB[y][2])
        if len(ra_)!=len(rb): continue
        for (k,p),(k2,q) in zip(ra_,rb):
            if 0x82000000<=p<0x83b00000: V[p][q]+=1
dm={p:c.most_common(1)[0][0] for p,c in V.items()}
amb=sum(len(c)>1 for c in V.values())
_p('data refs',len(dm),'conflicts',amb)
pickle.dump((dm,{p:dict(c) for p,c in V.items()}),open(os.environ['MGR_WORK']+'/mgr-tu/data_map.pkl','wb'))
