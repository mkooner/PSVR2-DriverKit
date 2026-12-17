# From the recordings: how often a controller the cameras had to see (8+ LEDs by its true position) had its LEDs dark
import sys; W,LOGS=sys.argv[1:3]; exec(open(W+'/truth.py').read())
for d in ['20261213-203924','20261213-215431','20261213-220450']:
    L,F,P=load(d); T=sorted(P); V=[l.split() for l in open(f'{W}/vis-{d}.txt')]; view=dark=runs=long=0; st=[]
    for k in (0,1):
        ft=np.array(sorted(F[k])); X=np.array([F[k][t][0] for t in ft]); run=0
        for t in T:
            if not ft[0]<=t<=ft[-1]: continue
            i=min(max(np.searchsorted(ft,t),1),len(ft)-1)
            if t in F[k]: p,R=F[k][t]; tr=True
            else:
                a,b=ft[i-1],ft[i]
                if b-a>1.5e9: run=0; continue
                f=(t-a)/(b-a); p=X[i-1]+f*(X[i]-X[i-1]); A,B=F[k][a][1],F[k][b][1]; R=A@expR(logR(A.T@B)*f); tr=False
            e=sum(len(expected(L[k],p,R,c)[0]) for c in P[t])
            if e<8: run=0; continue
            view+=1
            if tr: run=0; continue
            n=0
            for c in P[t]:
                keep=np.ones(len(c[3]),bool)
                if t in F[1-k] and len(c[3]):
                    q,Q=F[1-k][t]; Y=q+L[1-k][:,:3]@Q.T-c[1]; D=np.linalg.norm(Y,axis=1); keep=(np.linalg.norm(c[3][None]-(Y/D[:,None])[:,None],axis=2)*D[:,None]).min(0)>.012
                n+=keep.sum()
            dk=n<=2; dark+=dk; run=run+1 if dk else 0; runs+=run==3; long+=run==12
    m=view/3600; print(f'{d}: in view with 8+ LEDs {m:.1f} controller-min | dark {100*dark/view:.2f}% | blackouts of 3+ pictures {runs/m:.1f}/min | of 0.2 s or more {long/m:.1f}/min')
