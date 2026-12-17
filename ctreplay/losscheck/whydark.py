import sys,pickle; W,LOGS,d=sys.argv[1:4]; exec(open(W+'/truth.py').read())
L,F,P=load(d); G=pickle.load(open(f'{W}/oracle-{d}.pkl','rb')); c={}; seenT=[]; mid=[]
for g in G:
    k=g['k']
    for t,nf,mx,o,R in g['rows']:
        f=(t-g['a'])/(g['z']-g['a']); p=g['pa']+f*(g['pz']-g['pa']); E=[expected(L[k],p,R,x) for x in P[t]]; e=sum(len(x[0]) for x in E); best=max(len(x[0]) for x in E)
        tot=sum(len(x[3]) for x in P[t]); near=min(np.linalg.norm(p-x[1]) for x in P[t])
        key=('expected >=8 LEDs' if e>=8 else 'expected 4-7' if e>=4 else 'expected 0-3 (out of view)')+(' | got %s'%('0' if nf==0 else '1-3' if nf<4 else '4+'))+(' | other hand %s'%('tracked' if t in F[1-k] else 'lost too'))
        c.setdefault(key,[]).append((e,near,tot,len(P[t])))
for k,v in sorted(c.items(),key=lambda x:-len(x[1])): print(d[-6:],f'{len(v):4d}  {k:62s} mean expected {np.mean([x[0] for x in v]):4.1f}, nearest cam {np.median([x[1] for x in v]):.2f} m, cameras delivering {np.mean([x[3] for x in v]):.1f}')
