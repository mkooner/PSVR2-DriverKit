import sys,pickle; W,LOGS,d=sys.argv[1:4]; exec(open(W+'/truth.py').read())
L,F,P=load(d); rows=[]
for k in (0,1):
    ft=sorted(F[k])
    for a,t,b in zip(ft,ft[1:],ft[2:]):
        if b-a>60e6: continue
        for c in P[t]:
            p,R=F[k][t]; u,D,i=expected(L[k],p,R,c)
            if len(u)<4 or not len(c[3]): continue
            # how fast its image moves in this camera (rad/s), camera motion left out
            va=(F[k][b][0]-F[k][a][0])/((b-a)/1e9); w=np.linalg.norm(va-(va@(p-c[1]))*(p-c[1])/np.sum((p-c[1])**2))/np.linalg.norm(p-c[1])
            e=np.linalg.norm(c[3][None]-u[:,None],axis=2)*D[:,None]; hit=e.min(1)<.01; j=e.argmin(1)[hit]
            rows.append((w,np.linalg.norm(va),hit.mean(),np.median(c[4][j,2]) if hit.any() else np.nan,np.median(c[4][j,:2].max(1)) if hit.any() else np.nan,np.linalg.norm(p-c[1])))
r=np.array(rows); print(d,'tracked pictures by speed:')
for lo,hi in [(0,.5),(.5,1.25),(1.25,2),(2,3),(3,9)]:
    s=r[(r[:,1]>=lo)&(r[:,1]<hi)]
    if len(s)>20: print(f'   {lo}-{hi} m/s: {len(s):5d} pictures, expected LEDs seen {100*s[:,2].mean():3.0f}%, brightness {np.nanmedian(s[:,3]):.2f}, spot size {np.nanmedian(s[:,4]):.1f} px, image speed {np.median(s[:,0]):.1f} rad/s')
for lo,hi in [(0,.12),(.12,.17),(.17,.25),(.25,.4),(.4,2)]:
    s=r[(r[:,5]>=lo)&(r[:,5]<hi)]
    if len(s)>20: print(f'   {lo}-{hi} m away: {len(s):5d} pictures, expected LEDs seen {100*s[:,2].mean():3.0f}%, spot size {np.nanmedian(s[:,4]):.1f} px, brightness {np.nanmedian(s[:,3]):.2f}')
G=pickle.load(open(f'{W}/oracle-{d}.pkl','rb')); n=0; print('  losses that began or stayed dark in plain view:')
T=sorted(P); t0=T[0]
for g in G:
    k=g['k']; seq=[]
    for t,nf,mx,o,R in g['rows']:
        f=(t-g['a'])/(g['z']-g['a']); p=g['pa']+f*(g['pz']-g['pa']); e=sum(len(expected(L[k],p,R,x)[0]) for x in P[t]); seq.append((e,nf))
    dk=sum(e>=8 and q<=3 for e,q in seq)
    if dk>=3:
        n+=1
        if n<=14: print(f"    t={(g['a']-t0)/1e9:5.1f}s dev{k} {(g['z']-g['a'])/1e6:4.0f} ms, {g['v']:.1f} m/s, dark {dk}/{len(seq)}; expected/got: {' '.join('%d/%d'%x for x in seq[:22])}")
print('   ',n,'of',len(G),'losses')
