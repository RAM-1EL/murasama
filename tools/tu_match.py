"""Maps the addresses our code uses in the base game (0.0.0.4) to the title update (0.0.4.4).

Compares functions with their addresses masked: .pdata functions first, then leaves by position. Reads the two image
dumps (out/default_image.bin, ../mgr-tu/tu_image.bin), writes ../mgr-tu/address_map.pkl {old: (new, how)}.
"changed" means the update altered the function: read it again before hooking it.
"""
import struct,re,collections,pickle,os,difflib,bisect
R=os.environ['MGR_WORK']+'/';B=0x82000000
a=open(R+'mgr/out/default_image.bin','rb').read();b=open(R+'mgr-tu/tu_image.bin','rb').read()
def funcs(d,po,ps):
    r=[]
    for i in range(ps//8):
        s,w=struct.unpack_from('>II',d,po+8*i)
        if not s: continue
        r.append((s,(w>>8)&0x3fffff))
    return sorted(r)
def hexs(d,s,n):
    out=[];calls=[];hi=set();e=s+4*n
    if s-B+4*n>len(d): return None,None
    for k,w in enumerate(struct.unpack_from('>%dI'%n,d,s-B)):
        op=w>>26;rd=w>>21&31;ra=w>>16&31;pc=s+4*k
        if op==18:
            t=w&0x3fffffc; t-=(t&0x2000000)<<1; t+=pc
            if s<=t<e: out.append(w)
            else: calls.append((k,t&0xffffffff)); out.append(w&0xfc000003)
        elif op==15 and ra==0 and 0x8200<=(w&0xffff)<=0x83ff: hi.add(rd); out.append(w&0xffff0000)
        elif op in(14,24,25) or 32<=op<=55 or op in (58,62):
            src=rd if op==24 else ra
            if src in hi: out.append(w&0xffff0000)
            else: out.append(w)
            if op in(14,32,34,40,42,15): 
                if rd in hi and ra!=rd: hi.discard(rd)
        else: out.append(w)
    return hash(tuple(out)),calls
FA=funcs(a,0x1f3a00,0x6f608);FB=funcs(b,0x204600,0x7b4e0)
print('pdata functions',len(FA),len(FB))
HA={s:(*hexs(a,s,n),n) for s,n in FA};HB={s:(*hexs(b,s,n),n) for s,n in FB}
ia=collections.defaultdict(list);ib=collections.defaultdict(list)
for s in HA: ia[HA[s][0]].append(s)
for s in HB: ib[HB[s][0]].append(s)
M={v[0]:ib[h][0] for h,v in ia.items() if len(v)==1 and len(ib.get(h,()))==1}
print('unique',len(M))
def calls():
    ad=0
    for x,y in list(M.items()):
        if x not in HA or y not in HB or HA[x][0]!=HB[y][0]: continue
        for (k,t),(k2,u) in zip(HA[x][1],HB[y][1]):
            if t not in M and t in HA and u in HB and HA[t][0]==HB[u][0]: M[t]=u;ad+=1
            elif t not in HA and t not in M: M[t]=u   # leaf w/o pdata
    return ad
def seq():
    ad=0;la=sorted(HA);lb=sorted(HB);pb={s:i for i,s in enumerate(lb)};last=None
    for i,s in enumerate(la):
        if s not in M or M[s] not in pb: continue
        if last is not None:
            i0,j0=last;j=pb[M[s]]
            if 1<i-i0 and 0<j-j0<400 and i-i0<400:
                xa=la[i0+1:i];xb=lb[j0+1:j]
                for m in difflib.SequenceMatcher(None,[HA[q][0] for q in xa],[HB[q][0] for q in xb],False).get_matching_blocks():
                    for k in range(m.size):
                        if xa[m.a+k] not in M: M[xa[m.a+k]]=xb[m.b+k];ad+=1
                if len(xa)==len(xb):
                    for p,q in zip(xa,xb):
                        if p not in M and abs(HA[p][2]-HB[q][2])<=max(4,HA[p][2]//5): CH[p]=q
        last=(i,pb[M[s]])
    return ad
CH={}
for _ in range(8):
    n=calls()+seq();print('+',n)
    if not n: break
ex=[s for s in HA if s in M];print('exact',len(ex),'of',len(HA),'changed-aligned',sum(c not in M for c in CH))
used=collections.defaultdict(set)
import glob
for p in glob.glob(R+'mgr/app/mgr_src/**/*',recursive=True)+glob.glob(R+'mgr/app/src/**/*',recursive=True)+[R+'mgr/app/overrides.toml']:
    if not os.path.isfile(p):continue
    t=re.sub(r'//[^\n]*','',open(p,errors='replace').read())
    for x in re.findall(r'(?:0x|sub_|_)(8[23][0-9A-Fa-f]{6})(?![0-9A-Fa-f])',t): used[int(x,16)].add(os.path.basename(p))
code=[u for u in used if 0x82270000<=u<0x83200000]
st=sorted(HA)
def stat(u):
    if u in M: return 'exact'
    if u in CH: return 'changed'
    i=bisect.bisect(st,u)-1;f=st[i]
    if i>=0 and u<f+4*HA[f][2]: return 'inside-'+('exact' if f in M else 'changed' if f in CH else 'lost')
    return 'leaf-unfound'
c=collections.Counter(stat(u) for u in code);print('our code addresses',len(code),c,'data addresses',len(used)-len(code))
hooks=set()
for p in glob.glob(R+'mgr/app/**/*.cpp',recursive=True)+glob.glob(R+'mgr/app/**/*.inc',recursive=True):
    if 'generated' in p: continue
    hooks|={int(x,16) for x in re.findall(r'^\s*REX_HOOK\w*\(\s*(?:sub_)?(8[23][0-9A-F]{6})',open(p,errors='replace').read(),re.M)}
print('hooks',len(hooks),collections.Counter(stat(u) for u in hooks))
def norm(d,u,n=64):
    o=[]
    for k in range(n):
        w=struct.unpack_from('>I',d,u-B+4*k)[0];op=w>>26
        if op==18:o.append(w&0xfc000003)
        elif op in(14,15,24,25) or 32<=op<=55:o.append(w&0xffff0000)
        else:o.append(w)
        if w==0x4e800020 or w==0x4e800420 or (op==18 and not w&1): break
    return tuple(o)
keys=[s for s in sorted(HA) if s in M]
D={};how=collections.Counter()
ends={};idx=None
def find(u):
    if u in M:return M[u],'exact'
    if u in CH:return CH[u],'changed'
    i=bisect.bisect(st,u)-1;f=st[i]
    if i>=0 and u<f+4*HA[f][2]:
        if f in M:return M[f]+u-f,'inside-exact'
        return (None,'inside-changed')
    n=norm(a,u);i=bisect.bisect(keys,u);c=[]
    for k in keys[max(0,i-3):i+3]:
        v=u+M[k]-k
        if norm(b,v)==n and v not in c:c.append(v)
    if len(c)==1:return c[0],'leaf-neighbour'
    if len(c)>1:return c[0],'leaf-ambiguous'
    # search between surrounding matches
    if 0<i<len(keys):
        lo,hi=M[keys[i-1]],M[keys[i]]
        if 0<hi-lo<0x8000:
            c=[v for v in range(lo,hi,4) if norm(b,v)==n]
            if len(c)==1:return c[0],'leaf-search'
            return None,'leaf-search-%s'%('many' if c else 'none')
    return None,'leaf-nobracket'
import builtins;P=builtins.print
for name,L in(('code',code),('hooks',hooks)):
    P(name,len(L),collections.Counter(find(u)[1] for u in L))
bad=collections.defaultdict(list)
for u in sorted(code):
    v,h=find(u)
    if v is None or h in('changed','leaf-ambiguous'): bad[sorted(used[u])[0]].append(hex(u)[2:]+':'+h)
for k,v in bad.items():P(k,len(v),' '.join(v[:14]))
pickle.dump({u:find(u) for u in code},open(os.environ['MGR_WORK']+'/mgr-tu/address_map.pkl','wb'))
