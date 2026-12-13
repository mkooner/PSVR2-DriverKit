import sys; sys.argv=['x']; exec(open('../rank.py').read().split("if __name__")[0])
# learned: a fitted 3D lever, and ridge regression on the motion at the cut
X=np.fromfile('feat.bin',dtype=np.float32).reshape(n,2,6,21).astype(float); hand=np.where((ds==0)|(ds==3),-1.,1.) # left mirrored in x
def learned(ci,kind,lam):
    out=np.full((n,6),np.nan); lev=[]
    for te in F5:
        tr_=~te
        for b in np.where(te)[0]: tr_&=~((ds==ds[b])&(abs(t-t[b])<2))
        def feats(i,h):
            x=X[i,ci,h]; D=x[12:21].reshape(3,3).copy(); D[:,0]*=hand[i]; cols=[D]
            if kind=='ridge':
                v=x[6:9]; w=x[9:12]; cols+=[v[:,None],(v*np.linalg.norm(v))[:,None],np.cross(w,v)[:,None]]
            return np.hstack(cols)
        for h in range(2,6):
            use=[h] if kind=='ridge' else range(2,6); A=[];B=[];W=[]
            for i in np.where(tr_)[0]:
                for hh in use:
                    if np.isfinite(X[i,ci,hh,0]): A.append(feats(i,hh));B.append(X[i,ci,hh,0:3]-X[i,ci,hh,3:6]);W+= [1.]*3
            A=np.vstack(A);B=np.concatenate(B); w=np.linalg.solve(A.T@A+lam*np.eye(A.shape[1]),A.T@B)
            for i in np.where(te)[0]:
                if np.isfinite(X[i,ci,h,0]): out[i,h]=100*np.linalg.norm(X[i,ci,h,3:6]+feats(i,h)@w-X[i,ci,h,0:3])
        lev.append(w[:3].round(2))
    return out,lev
for nm,ci,k,l in[('learned_lever',1,'lever',.1),('learned_ridge',1,'ridge',1.)]:
    R[nm],lv=learned(ci,k,l); P[nm]=[str(x) for x in lv]; fam[nm]=[0]
def ord_(f): return sum(np.nanmean(R[f][:,h])/np.nanmean(R['hold'][:,h]) for h in(2,3,4))
o=sorted(R,key=ord_); print('held-out, cm; hidden',H); table(np.ones(n,bool),'ALL mean',order=o); table(calm,'CALM mean',order=o); table(~calm,'FAST mean',order=o); table(~calm,'FAST p90',lambda x:np.nanpercentile(x,90),order=o)
for f in P: print(f,collections.Counter(P[f]).most_common(2))
# paired differences, resampling whole 5 s blocks
def boot(a,b,sel,h):
    d=(R[a]-R[b])[:,h]; ok=sel&np.isfinite(d); bs=[d[ok&(blk==u)] for u in ub if (ok&(blk==u)).any()]; s=[]
    for _ in range(4000):
        k=rng.integers(0,len(bs),len(bs)); s.append(np.concatenate([bs[i] for i in k]).mean())
    return d[ok].mean(),*np.percentile(s,[2.5,97.5])
print('\nfast: difference in mean error, cm [95% range]; minus = first is better')
for a,b in[('cut_swing','today'),('cut_swing','change'),('cut_swing','hold'),('cut_swing','cut_only'),('cut_swing','swing_only'),('regulator','cut_swing'),('blend','cut_swing'),('learned_lever','cut_swing'),('learned_ridge','cut_swing')]:
    print('%-30s'%f'{a} vs {b}',' '.join('%gs %+.1f [%+.1f %+.1f]'%(H[h],*boot(a,b,~calm,h)) for h in(2,3,4,5)))
# motion classes
m=C[:,3:].reshape(n,6,5); cls={'still':lambda h:m[:,h,0]<.05,'slow':lambda h:(m[:,h,0]>=.05)&(m[:,h,0]<.5),'medium':lambda h:(m[:,h,0]>=.5)&(m[:,h,0]<1.2),'fast':lambda h:m[:,h,0]>=1.2,'reversal':lambda h:m[:,h,2]>0,'turned >60 deg':lambda h:m[:,h,3]>60,'turned >60, moved <15 cm':lambda h:(m[:,h,3]>60)&(m[:,h,4]<.15)}
print('\nby motion (all data), mean cm:')
for c,f in cls.items():
    print(' ',c,'n',[int((f(h)&np.isfinite(hold[:,h])).sum()) for h in range(6)])
    for k in('today','change','hold','cut_swing','regulator','blend'): print('     %-10s'%k,' '.join('%6.1f'%np.nanmean(np.where(f(h),R[k][:,h],np.nan)) if (f(h)&np.isfinite(hold[:,h])).sum()>4 else '     -' for h in range(6)))
