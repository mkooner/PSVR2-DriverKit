import numpy as np,sys,collections
H=[.05,.1,.25,.5,1,2]; N=[l.split('\t') for l in open('names.txt')]; names=[n[0] for n in N]; us=np.array([float(n[1]) for n in N]); C=np.loadtxt('cases.csv',delimiter=','); n=len(C)
E=np.fromfile('err.bin',dtype=np.float32).reshape(len(names),n,6)*100
ds=C[:,1].astype(int); t=C[:,2]; blk=ds*1000+np.floor(t/5).astype(int); ub=np.unique(blk); rng=np.random.default_rng(1); fold_of={b:i%5 for i,b in enumerate(rng.permutation(ub))}; fold=np.array([fold_of[b] for b in blk])
fam=collections.OrderedDict()
for i,m in enumerate(names): fam.setdefault(m.split('|')[0],[]).append(i)
calm=ds<2
# choosing score: mean over .25,.5,1,2 s of error relative to hold, calm and fast weighted alike (so neither is ignored)
hold=E[names.index('hold')]
def crit(idx,sel):
    s=0
    for g in(calm,~calm):
        k=sel&g
        if k.sum()<5: continue
        for h in(2,3,4,5): s=s+np.nanmean(E[idx][:,k,h],1)/np.nanmean(hold[k,h])
    return s
def heldout(idx,folds):
    out=np.full((n,6),np.nan); pick=[]
    for te in folds:
        tr=~te
        # drop training cases within 2 s of a test case
        for b in np.where(te)[0]: tr&=~((ds==ds[b])&(abs(t-t[b])<2))
        j=idx[int(np.argmin(crit(idx,tr)))]; pick.append(names[j]); out[te]=E[j][te]
    return out,pick
F5=[fold==f for f in range(5)]
R={}; P={}
for f,idx in fam.items(): R[f],P[f]=heldout(np.array(idx),F5)
np.save('R.npy',R,allow_pickle=True)
def table(sel,title,stat=np.nanmean,order=None):
    print('\n--',title,'n per horizon',[int(np.isfinite(hold[sel,h]).sum()) for h in range(6)])
    rows=sorted(R,key=lambda f:sum(stat(R[f][sel,h])/max(1e-6,stat(R['hold'][sel,h])) for h in(2,3,4))) if order is None else order
    for f in rows: print('%-18s'%f,' '.join('%6.1f'%stat(R[f][sel,h]) if np.isfinite(R[f][sel,h]).any() else '     -' for h in range(6)),'  %5.1f us'%us[fam[f]].mean())
    return rows
rms=lambda x:np.sqrt(np.nanmean(x**2))
if __name__=='__main__':
    print('held-out position error, cm; hidden',H)
    o=table(np.ones(n,bool),'ALL mean'); table(calm,'CALM mean',order=o); table(~calm,'FAST mean',order=o); table(~calm,'FAST RMSE',rms,order=o); table(~calm,'FAST max',np.nanmax,order=o)
    for f in P: print(f,collections.Counter(P[f]).most_common(3))
