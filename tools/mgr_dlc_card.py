"""Lays out the player's own DLC packages as the runtime's content store, ready for the SD card.

    python3 tools/mgr_dlc_card.py <folder of packages> <out folder>      (out becomes mgr-dlc/ next to the NRO)
Same result as ContentManager::InstallContent, without extracting 2 GB on the console.
"""
import os,struct,subprocess,sys
src,out=sys.argv[1:3];T='4B4E080A';root=os.path.join(out,'0'*16,T);hd=os.path.join(root,'Headers','00000002');os.makedirs(hd,exist_ok=True)
for n in sorted(os.listdir(src)):
    p=os.path.join(src,n);h=open(p,'rb').read(0x1800)
    if h[:4] not in(b'LIVE',b'PIRS',b'CON ') or struct.unpack_from('>I',h,0x344)[0]!=2: continue
    name=h[0x411:0x511].decode('utf-16-be').split('\0')[0]
    if len(sys.argv)>3 and n in sys.argv[3:]: print('left out',name);continue
    mask=0
    for i in range(16):
        bits,flags=struct.unpack_from('>II',h,0x234+16*i)
        if flags: mask|=bits
        elif bits: mask|=bits  # unlocked for any machine: the runtime only sees the bits
    subprocess.run([sys.executable,os.path.join(os.path.dirname(os.path.abspath(__file__)),'stfs_extract.py'),p,os.path.join(root,'00000002',n)],check=True,stdout=subprocess.DEVNULL)
    f=n.encode()[:42].ljust(42,b'\0')
    d=struct.pack('>II',1,2)+name.encode('utf-16-be').ljust(256,b'\0')+f+b'\0\0'
    d=d.ljust(0x138,b'\0')+struct.pack('>QI',0,int(T,16)); d=d.ljust(0x148,b'\0')+struct.pack('<I',mask)
    open(os.path.join(hd,n+'.header'),'wb').write(d); print(name,hex(mask))
