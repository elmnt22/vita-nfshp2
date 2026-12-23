import numpy as np,lists
a=lists.cells(*lists.bake('bake/22.bin'),8.);s=lists.SIG;b=lists.cells(*lists.bake('bake/25.bin'),8.);assert s==lists.SIG
out={};skip=0
for c in a:
    v=[]
    for l in a[c]:
        for m in b.get(c,[]):
            lo,hi=max(l[0],m[0]),min(l[1],m[1])
            if lo<hi:v.append((lo,hi,np.intersect1d(l[2],m[2])))
    if v:out[c]=v
    else:skip+=1
print('merged',len(a),len(b),'->',len(out),'skipped',skip);lists.write(out,f'lists_out/{s:08x}.bin')
