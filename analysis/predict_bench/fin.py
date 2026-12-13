exec(open('../rank.py').read().split("if __name__")[0])
for sel,nm in((calm,'calm'),(~calm,'fast')):
    for f in('switch_off','switch_on','hold'): print(nm,'%-10s'%f,'mean',' '.join('%5.1f'%np.nanmean(E[names.index(f)][sel,h]) for h in range(6)),'| worst',' '.join('%5.1f'%np.nanmax(E[names.index(f)][sel,h]) for h in range(6)))
d=E[names.index('switch_on')]-E[names.index('switch_off')]
for h in(2,3,4,5):
    ok=~calm&np.isfinite(d[:,h]); bs=[d[ok&(blk==u),h] for u in ub if (ok&(blk==u)).any()]; s=[np.concatenate([bs[i] for i in rng.integers(0,len(bs),len(bs))]).mean() for _ in range(4000)]; print('%g s: on minus off %.1f cm [%.1f %.1f]'%(H[h],d[ok,h].mean(),*np.percentile(s,[2.5,97.5])))
m=C[:,3:].reshape(n,6,5)
for c,f in(('still',lambda h:m[:,h,0]<.05),('slow',lambda h:(m[:,h,0]>=.05)&(m[:,h,0]<.5)),('medium',lambda h:(m[:,h,0]>=.5)&(m[:,h,0]<1.2)),('fast',lambda h:m[:,h,0]>=1.2),('turned>60',lambda h:m[:,h,3]>60)):
    print(c,*['%s %s'%(k[7:],' '.join('%.1f'%np.nanmean(np.where(f(h),E[names.index(k)][:,h],np.nan)) for h in(2,3,4,5))) for k in('switch_off','switch_on')],sep=' | ')
