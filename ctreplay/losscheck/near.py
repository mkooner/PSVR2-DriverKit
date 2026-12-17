import sys; W=sys.argv[1]; exec(open(W+'/truth.py').read()); B=[(0,.1),(.1,.125),(.125,.175),(.175,.225),(.225,.275),(.275,.35),(.35,.8)]; S={b:[] for b in B}
for d in ['20261213-203924','20261213-215431','20261213-220450']:
    L,F,P=load(d)
    for k in (0,1):
        for t in list(F[k])[::2]:
            p,R=F[k][t]
            for c in P.get(t,[]):
                r=np.linalg.norm(p-c[1]); b=next((b for b in B if b[0]<=r<b[1]),None)
                if b is None: continue
                u,D,i=expected(L[k],p,R,c)
                if len(u)<3 or not len(c[3]): continue
                e=np.linalg.norm(c[3][None]-u[:,None],axis=2)*D[:,None]; m=e.min(1); hit=m<.01
                S[b].append((len(u),hit.sum(),np.median(m[hit])*1000 if hit.any() else np.nan))
print('distance to the camera | pictures | LEDs expected | seen | LED position error')
for b,v in S.items():
    if v: v=np.array(v); print(f'  {b[0]*100:4.1f}-{b[1]*100:4.1f} cm | {len(v):5d} | {v[:,0].mean():4.1f} | {100*v[:,1].sum()/v[:,0].sum():3.0f}% | {np.nanmedian(v[:,2]):.2f} mm')
