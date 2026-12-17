# In windows of 1.5 s, 1.5 s apart, a controller keeps only its spots at least A degrees off a camera's axis
import sys; W,d,A=sys.argv[1],sys.argv[2],float(sys.argv[3]); LOGS='.'; exec(open(W+'/truth.py').read())
L,F,P=load(d); T=sorted(P); t0=T[0]; D=open(f'{W}/drop-{d}-e{A:.0f}.txt','w'); J=open(f'{W}/win-{d}-e{A:.0f}.txt','w')
for k in (0,1):
    for t in T:
        ph=((t-t0)/1e9+1.5*k)%3.0
        if ph>=1.5 or t not in F[k]: continue
        p,R=F[k][t]; n=f=0
        for c in P[t]:
            if not len(c[3]): continue
            X=p+L[k][:,:3]@R.T-c[1]; dd=np.linalg.norm(X,axis=1); e=np.linalg.norm(c[3][None]-(X/dd[:,None])[:,None],axis=2)*dd[:,None]
            a=np.degrees(np.arccos(np.clip(c[3]@-c[2][:,2],-1,1)))
            for b in np.where(e.min(0)<.012)[0]:
                if a[b]<A: D.write(f'{t} {c[0]} {b}\n')
                else: n+=1; f+=a[b]>78
        J.write(f'{k} {t} {ph:.3f} {n} {f}\n')
