"""pack.py census.txt -> census.npz : compact arrays (one file at a time, low memory)."""
import sys,numpy as np
from array import array
src=sys.argv[1];eye=array('f');off=array('q',[0]);K=array('I');B=array('H');P=array('I')
cur=None;n=0
def close():
    global cur
    if cur is None:return
    if len(K)-off[-1]==cur[1] and cur[2]==0 and cur[1]>20:eye.extend(cur[0]);off.append(len(K))
    else:
        for a in (K,B,P):del a[off[-1]:]
    cur=None
for l in open(src):
    if l[0]=='F':
        close();p=l.split()
        if len(p)==11:cur=([float(v) for v in p[3:6]],int(p[9]),int(p[10]))
    elif l[0]=='D' and cur:
        p=l.split(None,9)
        if len(p)<9:continue
        K.append((int(p[1])<<16)|int(p[2]));B.append(min(int(p[5]),65535));P.append(min(int(p[8]),2**32-1))
close()
np.savez(src[:-4]+'.npz',eye=np.frombuffer(eye,'f4').reshape(-1,3),off=np.frombuffer(off,'i8'),key=np.frombuffer(K,'u4'),draws=np.frombuffer(B,'u2'),seen=np.frombuffer(P,'u4'))
print(src,'frames',len(off)-1)
