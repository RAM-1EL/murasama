"""Rewrites the base game's addresses into the update's in mgr-tu/src (run once on a fresh copy)."""
import re,pickle,os,sys
src=open(os.environ['MGR_WORK']+'/mgr/tools/tu_match.py').read()
g={'__file__':'/x'}
body=src.split("for name,L in(('code',code)")[0].replace("import builtins;P=builtins.print","P=None")
body='\n'.join(l if not l.lstrip().startswith('print(') else l[:len(l)-len(l.lstrip())]+'pass' for l in body.split('\n'))
import io,contextlib
with contextlib.redirect_stdout(io.StringIO()): exec(body,g)
find=g['find'];dm,_=pickle.load(open(os.environ['MGR_WORK']+'/mgr-tu/data_map.pkl','rb'))
MR=os.environ['MGR_WORK']+'/mgr/';T=os.environ['MGR_WORK']+'/mgr-tu/src/'
files=[p for p in pickle.load(open(os.environ['MGR_WORK']+'/mgr-tu/files.pkl','rb')) if '/app/mgr_src/' in p or '/d3d/mgr_hook_map.h' in p or p.endswith(('banjo_shared_hooks.h','hooks/device.cpp','hooks/shader.cpp','mgr_hot_functions.ld'))]
files+=[MR+'app/overrides.toml',MR+'app/CMakeLists.txt']
files+=[MR+'app/mgr_src/'+f for f in os.listdir(MR+'app/mgr_src') if MR+'app/mgr_src/'+f not in files]
def new(u):
    if u==0x82000000: return u,'base'
    if 0x82270000<=u<0x83200000: return find(u)
    return (dm[u],'data') if u in dm else (None,'data?')
un={}
for p in files:
    t=open(p,errors='surrogateescape').read()
    if p.endswith(('.ld','overrides.toml')):
        out=[]
        for l in t.split('\n'):
            code=l.split('#')[0] if p.endswith('toml') else l
            m=re.search(r'(8[23][0-9A-Fa-f]{6})',code)
            if m:
                v,h=new(int(m[1],16))
                if v is None: un.setdefault(os.path.basename(p),[]).append(m[1]);continue
                l=code.replace(m[1],'%08X'%v)+('# was %s (%s)'%(m[1],h) if p.endswith('toml') else '')
            out.append(l)
        t='\n'.join(out)
    else:
        def r(m):
            v,h=new(int(m[2],16))
            if v is None: un.setdefault(os.path.basename(p),[]).append(m[2]);return m[0]
            s='%08X'%v
            return m[1]+(s if m[2].upper()==m[2] else s.lower())
        t=re.sub(r'(0x|sub_|_|\b)(8[23][0-9A-Fa-f]{6})(?![0-9A-Fa-f])',r,t)
    open(T+os.path.relpath(p,MR),'w',errors='surrogateescape').write(t)
for k,v in un.items(): print(k,len(v),sorted(set(v))[:40])
