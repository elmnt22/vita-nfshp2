"""lists.py <bake.bin> [--margin M] [--test rec.npz ...] [--write out.bin]"""
import sys,struct,argparse,numpy as np
SIZE=16.0;TH=0
def bake(path):
    raw=np.fromfile(path,'u4');assert raw[0]==0x32424956;global SIG;SIG=int(raw[1]);n=int(raw[2]);pts=raw[3:3+3*n].view('f4').reshape(-1,3).copy()
    vis=[[] for _ in range(n)];hid=[[] for _ in range(n)];at=3+3*n;looks=np.zeros(n,int);L=12
    while at<len(raw):
        s,c=int(raw[at]),int(raw[at+1]);k=raw[at+2:at+2+2*c:2];h=raw[at+3:at+2+2*c:2]<=TH;p=s//L;looks[p]+=1
        vis[p].append(k[~h]);hid[p].append(k[h]);at+=2+2*c
    assert (looks==L).all(),np.bincount(looks)
    cat=lambda l:np.unique(np.concatenate(l)) if l else np.zeros(0,'u4')
    return pts,[cat(v) for v in vis],[cat(h) for h in hid]
def cells(pts,vis,hid,margin):
    grid={}
    for i,p in enumerate(pts):
        for x in range(int(np.floor((p[0]-margin)/SIZE)),int(np.floor((p[0]+margin)/SIZE))+1):
            for y in range(int(np.floor((p[1]-margin)/SIZE)),int(np.floor((p[1]+margin)/SIZE))+1):grid.setdefault((x,y),[]).append(i)
    out={}
    for c,ids in grid.items():
        ids=sorted(ids,key=lambda i:pts[i][2]);layers=[[ids[0]]]
        for i in ids[1:]:
            if pts[i][2]-pts[layers[-1][-1]][2]>5:layers.append([])
            layers[-1].append(i)
        for l in layers:
            q=pts[l];inside=((np.floor(q[:,:2]/SIZE)==np.array(c)).all(1)).sum()
            if inside<1 and len(l)<3:continue            # barely on reachable ground: draw everything
            v=np.unique(np.concatenate([vis[i] for i in l]));h=np.unique(np.concatenate([hid[i] for i in l]))
            out.setdefault(c,[]).append((float(q[:,2].min())+.2,float(q[:,2].max())+6.5,np.setdiff1d(h,v)))
    for c,v in out.items():  # stacked roads: a level's list ends where the next level begins
        v.sort(key=lambda l:l[0])
        for i in range(len(v)-1):v[i]=(v[i][0],min(v[i][1],float(np.nextafter(np.float32(v[i+1][0]),np.float32(-1e9)))),v[i][2])
    return out
def test(C,path):
    r=dict(np.load(path));n=len(r['eye']);T=H=0;miss=0;loss=np.zeros(n);bad={}
    for i in range(n):
        a,b=r['off'][i],r['off'][i+1];e=r['eye'][i];d=r['draws'][a:b];T+=int(d.sum())
        c=next((x for x in C.get(tuple(np.floor(e[:2]/SIZE).astype(int)),[]) if x[0]<=e[2]<=x[1]),None)
        if c is None:miss+=1;continue
        k=r['key'][a:b];m=np.isin(k,c[2]);H+=int(d[m].sum());s=r['seen'][a:b][m];loss[i]=s.sum()
        for kk,ss in zip(k[m][s>50],s[s>50]):bad.setdefault(int(kk),[]).append(int(ss))
    print(f'{path}: {n} frames, no list {100*miss/n:.2f}%, removes {100*H/T:.1f}% of draws; lost px >0 {100*(loss>0).mean():.2f}% >50 {100*(loss>50).mean():.2f}% >500 {100*(loss>500).mean():.2f}% max {loss.max():.0f}')
    for k,v in sorted(bad.items(),key=lambda x:-len(x[1]))[:6]:print(f'   object {k>>16}/{k&65535}: {len(v)} frames, up to {max(v)} px')
def write(C,out):
    CC=[];E=[];B=[];U={}
    for (x,y) in sorted(C):
        for lo,hi,drop in C[x,y]:
            first=len(E);s=drop>>16
            for sec in np.unique(s):
                v=0
                for i in drop[s==sec]&65535:v|=1<<int(i)
                w=(v.bit_length()+31)//32;u=(w,v)
                if u not in U:U[u]=len(B);B+=[(v>>(32*i))&0xffffffff for i in range(w)]
                E.append((int(sec),w,U[u]))
            CC.append((x,y,lo,hi,first,len(E)-first))
    with open(out,'wb') as f:
        f.write(struct.pack('<5If',0x32534956,SIG,len(CC),len(E),len(B),SIZE))
        for c in CC:f.write(struct.pack('<iiffII',*c))
        for e in E:f.write(struct.pack('<HHI',*e))
        f.write(np.array(B,'u4').tobytes())
    print(out,'cells',len(CC),'KB',(24+24*len(CC)+8*len(E)+4*len(B))//1024)
if __name__=='__main__':
    a=argparse.ArgumentParser();a.add_argument('bake');a.add_argument('--margin',type=float,nargs='+',default=[8.]);a.add_argument('--test',nargs='*',default=[]);a.add_argument('--write');a.add_argument('--th',type=int,default=0);a=a.parse_args();TH=a.th
    b=bake(a.bake);print('points',len(b[0]),'z',b[0][:,2].min(),b[0][:,2].max(),'x',b[0][:,0].min(),b[0][:,0].max(),'y',b[0][:,1].min(),b[0][:,1].max())
    for m in a.margin:
        C=cells(*b,m);print('margin',m,'cells',len(C))
        for t in a.test:test(C,t)
    if a.write:write(C,a.write)
