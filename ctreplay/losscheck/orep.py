import pickle,sys,numpy as np
W=sys.argv[1]; G=[]
for d in ['20261213-203924','20261213-215431','20261213-220450']: G+=pickle.load(open(f'{W}/oracle-{d}.pkl','rb'))
good=lambda g: g is not None and g[1]>=4 and g[1]>=.6*g[2]
tot=dict(); ex=dict(); 
for g in G:
    r=g['rows']; n=len(r)
    if not n: continue
    for t,nf,mx,o,R in r:
        c='no spots at all' if nf==0 else 'right pose there, >=6 LEDs' if good(o) and o[1]>=6 else 'right pose there, 4-5 LEDs' if good(o) else '1-3 free spots' if nf<4 else '4+ free spots, no pose fits'
        ex[c]=ex.get(c,0)+1
print(len(G),'losses,',sum(ex.values()),'pictures (exposures) inside them:')
for c,n in sorted(ex.items(),key=lambda x:-x[1]): print(f'  {100*n/sum(ex.values()):5.1f}%  {c}')
fl=[np.mean([good(x[3]) for x in g['rows']]) for g in G if g['rows']]; dur=[(g['z']-g['a'])/1e9 for g in G if g['rows']]
print('losses where the right pose was there in at least half the pictures: %d (%.1f s of %.1f s)'%(sum(f>=.5 for f in fl),sum(x for f,x in zip(fl,dur) if f>=.5),sum(dur)))
G=[g for g in G if g['rows']]
# how soon was it there after the loss, how long before the return
first=[];last=[]
for g in G:
    i=[x for x,r in enumerate(g['rows']) if good(r[3]) and r[3][1]>=5]
    if i: first.append((g['rows'][i[0]][0]-g['a'])/1e6)
    j=0
    for r in reversed(g['rows']):
        if good(r[3]): j+=1
        else: break
    last.append(j)
print('gyro error over the loss: median %.1f deg, p90 %.1f'%tuple(np.percentile([g['gerr'] for g in G],[50,90])),'| speed before: median %.1f m/s'%np.median([g['v'] for g in G]))
print('pictures in a row with the right pose just before it was found again: median %d, p90 %d'%tuple(np.percentile(last,[50,90])))
