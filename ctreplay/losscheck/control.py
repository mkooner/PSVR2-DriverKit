import sys; W,LOGS,d=sys.argv[1:4]
src=open(W+'/oracle.py').read().split('for k in (0,1):\n    A=imu')[0]; exec(src)
rng=np.random.default_rng(1); r=[]
for k in (0,1):
    ft=sorted(F[k]); fs=set(ft)
    # fast parts only, like the losses
    cand=[(a,b) for a,b in zip(ft,ft[6:]) if b-a<130e6 and np.linalg.norm(F[k][b][0]-F[k][a][0])/((b-a)/1e9)>1.2]
    for a,b in [cand[i] for i in rng.choice(len(cand),min(60,len(cand)),replace=False)] if cand else []:
        t=ft[ft.index(a)+3]; p,R=F[k][t]; n=sum(len(x[1]) for x in free(t,k)); true=sum(match(L[k],p,R,c,c[3])[0] for c in P[t])
        dR=expR(np.radians(1.4)*(lambda v:v/np.linalg.norm(v))(rng.normal(size=3))); c0=p+0.12*(lambda v:v/np.linalg.norm(v))(rng.normal(size=3))
        g=search(k,R@dR,free(t,k),c0,.45); ok=g is not None and g[1]>=4 and g[1]>=.6*g[2]
        r.append((true,ok,np.linalg.norm(g[4]-p) if g else 9))
for lo,hi in [(0,4),(4,6),(6,10),(10,99)]:
    s=[x for x in r if lo<=x[0]<hi]
    if s: print(d,f'control, {lo}-{hi-1} LEDs really seen: {len(s)} pictures, found {100*np.mean([x[1] for x in s]):.0f}%, within 3 cm {100*np.mean([x[1] and x[2]<.03 for x in s]):.0f}%')
