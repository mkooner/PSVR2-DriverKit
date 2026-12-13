import sys,csv,math,os,bisect,collections,re
S=os.path.dirname(os.path.abspath(__file__))
from run import HIDE,START,REC
def load(p,dev):
    d={}
    for r in csv.DictReader(open(p)):
        if int(r['device'])==dev: d.setdefault(int(r['t_ns']),[]).append(([float(r[k]) for k in'xyz'],[float(r[k]) for k in('qx','qy','qz','qw')]))
    return d
ang=lambda a,b:2*math.degrees(math.acos(min(1,abs(sum(x*y for x,y in zip(a,b))))))
pct=lambda v,q:sorted(v)[min(len(v)-1,int(q*len(v)))] if v else float('nan')
def score(name,ref='base'):
    res=collections.defaultdict(lambda:dict(n=0,delay=[],false=0,fixes=0,late=0,never=0,err=[]))
    for rk in REC:
        for dev in(0,1):
            R=load(f'{S}/out-{ref}/{rk}-d0-0-0.csv.fixes',dev); rt=sorted(R)
            for on,off in HIDE:
                for st in START:
                    o=f'{S}/out-{name}/{rk}-d{dev}-{on}-{st}'; T=load(o+'.csv.fixes',dev); tt=sorted(T)
                    t0=int(re.search(r't0 (\d+)',open(o+'.log').read())[1]); k=0; x=res[on]
                    while True:
                        a=t0+int((st+k*(on+off))*1e9); b=a+int(on*1e9); e=b+int(off*1e9); k+=1
                        if e>rt[-1]: break
                        # only where the controller was really tracked around the hidden stretch
                        i=bisect.bisect(rt,a); 
                        if i==0 or a-rt[i-1]>1e8: continue
                        j=bisect.bisect_left(rt,b)
                        if j>=len(rt) or rt[j]-b>1e8: continue
                        x['n']+=1; first=None
                        for t in tt[bisect.bisect_left(tt,b):bisect.bisect_left(tt,e)]:
                            if t not in R: continue
                            p,q=R[t][0]; bad=[1 for pp,qq in T[t] if math.dist(p,pp)>.05 or ang(q,qq)>15]
                            x['fixes']+=1; x['false']+=bool(bad)
                            if first is None and not bad: first=t
                        if first is None: x['never']+=1
                        else: x['delay'].append((first-rt[j])/1e9)
    return res
def short(n,ref='base'):
    r=score(n,ref); D=[(on,d) for on in r for d in r[on]['delay']]; lg=[d for on,d in D if on>=1]; sh=[d for on,d in D if on<1]
    m=lambda v:sum(v)/max(1,len(v))
    print(f"{n:26s} hidden<1s mean {m(sh):.3f} >0.3s {sum(v>.3 for v in sh)}/{len(sh)} | 1-6s mean {m(lg):.3f} p50 {pct(lg,.5):.2f} p90 {pct(lg,.9):.2f} >0.3s {sum(v>.3 for v in lg)}/{len(lg)} | never {sum(x['never'] for x in r.values())} | wrong {sum(x['false'] for x in r.values())}/{sum(x['fixes'] for x in r.values())}")
if __name__=='__main__' and sys.argv[1]=='-s':
    for n in sys.argv[2:]: short(n)
elif __name__=='__main__':
    for n in sys.argv[1:]:
        r=score(n); print('==',n)
        for on in r:
            x=r[on]; d=x['delay']; print(f" hidden {on}s: {x['n']} cases, back after mean {sum(d)/max(1,len(d)):.3f}s median {pct(d,.5):.3f} p90 {pct(d,.9):.3f} worst {max(d,default=0):.2f}; >0.3s {sum(v>.3 for v in d)}; not back in window {x['never']}; wrong fixes {x['false']}/{x['fixes']}")
