exec(open('../rank.py').read().split("if __name__")[0])
print('choose on one fast controller, score on the other (cm, hidden .25 .5 1 2 s)')
for f in('blend','cut_swing','regulator'):
    idx=np.array(fam[f])
    for tr,te,nm in((2,3,'right -> left'),(3,2,'left -> right')):
        s=sum(np.nanmean(E[idx][:,ds==tr,h],1)/np.nanmean(hold[ds==tr,h]) for h in(2,3,4,5)); j=idx[np.argmin(s)]
        print(' %-10s %-14s %-48s'%(f,nm,names[j]),' '.join('%5.1f'%np.nanmean(E[j][ds==te,h]) for h in(2,3,4,5)),'| own best',' '.join('%5.1f'%np.nanmin(np.nanmean(E[idx][:,ds==te,h],1)) for h in(2,3,4,5)))
for k in('today','change','hold'):
    j=names.index(k); print(' %-10s'%k,'left',' '.join('%5.1f'%np.nanmean(E[j][ds==3,h]) for h in(2,3,4,5)),' right',' '.join('%5.1f'%np.nanmean(E[j][ds==2,h]) for h in(2,3,4,5)))
b=names.index('blend|sv0.1 sa2 sm0.1 T0.15 tau0 L0.2 sc1')
print('\nswing length, fast, blend, mean cm at .25 .5 1 2 s')
for L in(.15,.2,.25,.3): j=names.index(f'blend|sv0.1 sa2 sm0.1 T0.15 tau0 L{L:g} sc1'); print('  L',L,'right',' '.join('%5.1f'%np.nanmean(E[j][ds==2,h]) for h in(2,3,4,5)),' left',' '.join('%5.1f'%np.nanmean(E[j][ds==3,h]) for h in(2,3,4,5)))
print('worst case cm blend/today fast',[(round(float(np.nanmax(E[b][~calm,h])),0),round(float(np.nanmax(E[names.index("today")][~calm,h])),0)) for h in(2,3,4,5)])
print('share of fast cases where blend is closer than today',[round(100*float(np.mean((E[b]<E[names.index('today')])[~calm&np.isfinite(hold[:,h]),h]))) for h in(2,3,4,5)])
