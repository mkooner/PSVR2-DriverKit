import sys,csv,math; W=sys.argv[1]; V=sys.argv[2].split(','); D=['20261213-203924','20261213-215431','20261213-220450']
def fx(p):
    d={}
    for r in csv.DictReader(open(p)):
        for k in (0,1):
            if r[f'fix{k}']=='1': d[(k,int(r['t_ns']))]=tuple(float(r[c+str(k)]) for c in 'xyz')
    return d
REF={d:fx(f'{W}/clean-{d}.csv') for d in D}
print('same as before at 78 deg, full recordings:',all(fx(f'{W}/e78-clean-{d}.csv')==fx(f'{W}/qfinal-clean-{d}.csv') for d in D)) if '78' in V else None
print('only spots past the angle left; right% (wrong%)'.ljust(52)+'  '.join(f'{v:>15s}' for v in V))
for a in (60,66,72):
    X={v:{d:fx(f'{W}/e{v}-{a}-{d}.csv') for d in D} for v in V}
    for nm,ok in (('2-3 spots',lambda n,f:2<=n<=3),('4-6 spots',lambda n,f:4<=n<=6),('7+ spots',lambda n,f:n>=7),('of these, some past 78 deg',lambda n,f:n>=3 and f>0)):
        o=[];N=0
        for v in V:
            n=r=w=0
            for d in D:
                for l in open(f'{W}/win-{d}-e{a}.txt'):
                    k,t,ph,m,f=l.split(); key=(int(k),int(t))
                    if float(ph)<.1 or key not in REF[d] or not ok(int(m),int(f)): continue
                    q=X[v][d].get(key); e=math.dist(q,REF[d][key]) if q else None; n+=1; r+=e is not None and e<.03; w+=e is not None and e>.05
            N=n; o.append(f'{100*r/max(n,1):5.1f}% ({100*w/max(n,1):.2f}%)')
        print(f'  past {a}: {nm:27s} ({N:5d} pictures)'.ljust(52)+'  '.join(f'{x:>15s}' for x in o))
o=[]
for v in V:
    f=w=x=0;g=0
    for d in D:
        T=fx(f'{W}/e{v}-clean-{d}.csv'); f+=len(T); w+=sum(k in REF[d] and math.dist(p,REF[d][k])>.05 for k,p in T.items()); x+=sum(k not in REF[d] for k in T)
        for k in (0,1): ts=sorted(t for a,t in T if a==k); g+=sum(b-a>300e6 for a,b in zip(ts,ts[1:]))
    o.append(f'{f} {w} +{x} g{g}')
print('  full recordings: poses, wrong, new, losses >0.3 s'.ljust(52)+'  '.join(f'{z:>15s}' for z in o))
