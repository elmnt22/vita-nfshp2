"""touchup.py: put back every object that a player-camera recording (run_p<race>/census.npz) really saw,
in that cell and its 8 neighbours. Only ever removes entries from the hidden lists. Writes the final lists."""
import numpy as np,lists,sys,contextlib,io
def merged(ts):
    out=None;sig=None
    for t in ts:
        c=lists.cells(*lists.bake(f'bake/{t}.bin'),8.);assert sig in(None,lists.SIG);sig=lists.SIG
        if out is None:out=c;continue
        n={}
        for k in out:
            v=[(max(l[0],m[0]),min(l[1],m[1]),np.intersect1d(l[2],m[2])) for l in out[k] for m in c.get(k,[]) if max(l[0],m[0])<min(l[1],m[1])]
            if v:n[k]=v
        out=n
    return out
def touch(C,recs):
    add={}
    for p in recs:
        r=dict(np.load(p))
        for i in range(len(r['eye'])):
            a,b=r['off'][i],r['off'][i+1];e=r['eye'][i];k=r['key'][a:b][r['seen'][a:b]>0]
            x,y=np.floor(e[:2]/lists.SIZE).astype(int)
            for X in(x-1,x,x+1):
                for Y in(y-1,y,y+1):
                    for j,l in enumerate(C.get((X,Y),[])):
                        if (X,Y)==(x,y) and not l[0]<=e[2]<=l[1]:continue
                        if not l[0]-8<=e[2]<=l[1]+8:continue
                        add.setdefault((X,Y,j),set()).update(k.tolist())
    n=0;tot=sum(len(l[2]) for v in C.values() for l in v);D={}
    for c,v in C.items():
        D[c]=[]
        for j,l in enumerate(v):
            q=np.setdiff1d(l[2],np.array(sorted(add.get((*c,j),())),'u4'));n+=len(l[2])-len(q);D[c].append((l[0],l[1],q.astype('u4')))
    print(f'put back {n} of {tot} entries');return D
R=lambda t:f'run_p{t}/census.npz'
if __name__=='__main__':
    if sys.argv[1]=='holdout':
        C=merged(['22','25'])
        for a,b in(('22','25'),('25','22')):print('fit',a,'test',b);lists.test(touch(C,[R(a)]),R(b))
    else:
        for g in sys.argv[1:]:
            ts=g.split('+');D=touch(merged(ts),[R(t) for t in ts]);lists.write(D,f'final/{lists.SIG:08x}.bin')
            for t in ts:lists.test(D,R(t))
