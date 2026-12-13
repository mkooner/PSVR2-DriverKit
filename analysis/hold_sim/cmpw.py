import score,math,re,sys,bisect
from run import *
S=score.S; m=sys.argv[1]; A='base-'+m; N=sys.argv[2]+'-'+m
for rk in REC:
  for dev in(0,1):
    R=score.load(f'{S}/out-base/{rk}-d0-0-0.csv.fixes',dev)
    for on,off in HIDE:
      for st in START:
        o=f'/{rk}-d{dev}-{on}-{st}'; B=score.load(f'{S}/out-{A}{o}.csv.fixes',dev);T=score.load(f'{S}/out-{N}{o}.csv.fixes',dev); t0=int(re.search(r't0 (\d+)',open(f'{S}/out-{N}{o}.log').read())[1])
        e=lambda X,t:' '.join(f"{100*math.dist(R[t][0][0],p):.1f}cm/{score.ang(R[t][0][1],q):.0f}" for p,q in X[t]) if t in X else '-'
        bad=lambda X,t:t in X and t in R and any(math.dist(R[t][0][0],p)>.05 or score.ang(R[t][0][1],q)>15 for p,q in X[t])
        for t in sorted(set(T)|set(B)):
            if t in R and bad(T,t)!=bad(B,t):
                ph=((t-t0)/1e9-st)%(on+off)
                if ph>=on: print(rk,dev,on,st,'t+%.3f'%(ph-on),'k',int(((t-t0)/1e9-st)//(on+off)),'NEW WRONG' if bad(T,t) else 'fixed','| now',e(B,t),'| new',e(T,t))
