import csv,math,sys; W=sys.argv[1]; A=[]; miss={}
for d in ['20261213-203924','20261213-215431','20261213-220450']:
    R={}
    for r in csv.DictReader(open(f'{W}/clean-{d}.csv')):
        for k in (0,1):
            if r[f'fix{k}']=='1': R[(k,int(r['t_ns']))]=tuple(float(r[x+str(k)]) for x in 'xyz')
    for c in ('2-1','3-1','4-1','3-2','4-2'):
        E=[]
        for l in open(f'{W}/dump-{d}-{c}.txt'):
            v=l.split(); E.append((int(v[0]),int(v[1]),int(v[2]),int(v[3]),int(v[4]),float(v[5]),float(v[6]),float(v[7]),float(v[8]),float(v[9]),tuple(map(float,v[10:13]))))
        cnt={(s,k):0 for s in (0,1) for k in (0,1)}
        for e in E[::5]:
            for k in (0,1):
                if (k,e[0]) in R and math.dist(e[10],R[(k,e[0])])<.02: cnt[(e[1],k)]+=1
        side={s:int(cnt[(s,1)]>cnt[(s,0)]) for s in (0,1)}
        for e in E:
            p=R.get((side[e[1]],e[0]))
            if p and e[5]<200: A.append((e[5]-e[6],e[7],e[8],e[3],e[4],math.dist(e[10],p),e[2],e[5]))
print(len(A),'judged candidates')
def tab(name,f,rows):
    print(name)
    for lab,sel in rows:
        v=[a for a in A if f(a) and sel(a)]
        if len(v)>30: w=sum(a[5]>.05 for a in v); print(f'   {lab:34s} {len(v):6d}  right {100*sum(a[5]<.03 for a in v)/len(v):5.1f}%  wrong {100*w/len(v):5.2f}% ({w})')
mb=[(-1,1),(1,2),(2,3),(3,4),(4,5),(5,6),(6,8),(8,10),(10,15),(15,30)]
for sn,sl,sh in (('just seen (under 0.05 s)',0,.05),('0.05-0.3 s ago',.05,.3),('0.3-1 s ago',.3,1),('over 1 s ago',1,9)):
    tab(f'last seen {sn}: margin over the next candidate, enough evidence',lambda a:a[0]>0 and sl<=a[2]<sh,[(f'margin {l}-{h}',lambda a,l=l,h=h:l<=a[1]<h) for l,h in mb])
    tab(f'last seen {sn}: evidence short of what is needed, margin over 10',lambda a:a[1]>10 and sl<=a[2]<sh,[(f'{l} to {h} of need',lambda a,l=l,h=h:l<=a[0]<h) for l,h in ((-20,-10),(-10,-6),(-6,-3),(-3,0),(0,5),(5,50))])
