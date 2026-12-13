import numpy as np,csv,os
from mkmath import mat
G=os.path.expanduser('~/Documents/Claude/Monado/psvr2-test/logs/')
def fixes(p,dev):
    d={}
    for r in csv.DictReader(open(p)):
        if int(r['device'])==dev: d.setdefault(int(r['t_ns']),[]).append([float(r[k]) for k in('x','y','z','qx','qy','qz','qw')])
    t=np.array(sorted(d)); P=[]
    for k in t:
        a=np.array(d[k]); m=np.median(a[:,:3],0); P.append(a[np.argmin(np.linalg.norm(a[:,:3]-m,axis=1))])
    return t,np.array(P)
def imu(p):
    a=np.loadtxt(p,delimiter=',',comments='#',usecols=range(12)); return np.loadtxt(p,delimiter=',',comments='#',usecols=[0],dtype=np.int64),a[:,2:5],a[:,5:8],mat(a[:,8:12])
H=[.15,.3,.5,1,2,4]
def load(rk,stamp,dev,side):
    ft,F=fixes(f'out-base/{rk}-d0-0-0.csv.fixes',dev); it,g,a,Q=imu(G+f'sense-{stamp}-{side}.csv'); return ft,F[:,:3],mat(F[:,3:]),it,g,a,Q
DS=[('a','20261119-205843',0,'L'),('a','20261119-205843',1,'R'),('b','20261119-211827',0,'R'),('b','20261119-211827',1,'L')]
CASES=[]
for ds in DS:
    ft,P,R,it,g,a,Q=load(*ds); n=0; nxt=0
    for i in range(6,len(ft)-10):
        if ft[i]<nxt or ft[i]-ft[i-6]>15e7: continue
        j=np.searchsorted(it,ft[i]); 
        if j>=len(it)-10: break
        dt=(ft[i-6:i+1]-ft[i])/1e9; v=np.polyfit(dt,P[i-6:i+1],1)[0]
        k=np.searchsorted(it,ft[i]+int(4.2e9)); s=slice(j,min(k,len(it)))
        Rt=R[i]@(Q[j].T@Q[s]); ti=(it[s]-ft[i])/1e9
        aw=np.einsum('nij,nj->ni',Rt,a[s])-np.array([0,9.81,0])
        tr={}
        for h in H:
            m=np.searchsorted(ft,ft[i]+int(h*1e9))
            if m<len(ft) and abs((ft[m]-ft[i])/1e9-h)<.02: tr[h]=P[m]
        CASES.append(dict(ds=ds,p0=P[i],v=v if np.linalg.norm(v)<6 else v*0,R0=R[i],t=ti,R=Rt,aw=aw,tr=tr)); nxt=ft[i]+int(2e8)
def atR(c,h): return c['R'][min(np.searchsorted(c['t'],h),len(c['t'])-1)]
def cur(c,h):
    # shown follows the fusion up to 150 ms (taken as v0 here), then coasts
    return c['p0']+c['v']*(min(h,.15)+.15*(1-np.exp(-max(h-.15,0)/.15)))
def arm(l,T=None):
    def f(c,h):
        w=1 if T is None else 1-np.exp(-h/T)
        return cur(c,h)+w*(atR(c,h)-c['R0'])@l
    return f
def armonly(l,tau):
    # the swing's own share of the velocity is in the lever; only the rest coasts
    def f(c,h):
        k=np.searchsorted(c['t'],.02); vl=(c['R'][k]-c['R0'])@l/max(c['t'][k],1e-3)
        return c['p0']+(c['v']-vl)*(tau*(1-np.exp(-h/tau)))+(atR(c,h)-c['R0'])@l
    return f
def leaky(tv,tp):
    def f(c,h):
        p=np.zeros(3); v=c['v'].copy(); tt=0
        for t,a in zip(c['t'],c['aw']):
            if t>h: break
            d=t-tt; tt=t; v+=a*d; v*=np.exp(-d/tv); p+=v*d
        return c['p0']+p
    return f
def ev(name,f,sel=lambda c,h:True,out=True):
    r=[]
    for h in H:
        e=[np.linalg.norm(f(c,h)-c['tr'][h]) for c in CASES if h in c['tr'] and sel(c,h)]
        r.append((np.mean(e)*100,np.median(e)*100,np.percentile(e,90)*100,len(e)) if e else (np.nan,)*3+(0,))
    if out: print('%-26s'%name,' '.join('%5.1f/%5.1f/%5.1f'%x[:3] for x in r))
    return r
def fit(cs,hs=(.5,1,2)):
    A=[];B=[]
    for c in cs:
        for h in hs:
            if h in c['tr']: A.append(atR(c,h)-c['R0']); B.append(c['tr'][h]-cur(c,h))
    A=np.concatenate(A);B=np.concatenate(B); return np.linalg.solve(A.T@A+1e-3*np.eye(3),A.T@B)
if __name__=='__main__':
    turn=lambda c,h: np.degrees(np.arccos(np.clip((np.trace(c['R0'].T@atR(c,h))-1)/2,-1,1)))
    print(len(CASES),'starts; columns hidden',H,'s: mean/median/p90 cm; n',[ev('',cur,out=False)[i][3] for i in range(6)])
    L={}
    for d in DS:
        l=fit([c for c in CASES if c['ds']==d]); L[d]=l; print('lever fitted on',d[0],d[3],l.round(3))
    for nm,sel in [('all',lambda c,h:True),('turned >40 deg',lambda c,h:turn(c,h)>40),('turned <15 deg',lambda c,h:turn(c,h)<15)]:
        print('--',nm); ev('frozen (no coast)',lambda c,h:c['p0'],sel); ev('now',cur,sel)
        # cross-validated: the lever from the other recording, same hand mirrored mean
        def cv(c,h):
            o=[L[d] for d in DS if d[0]!=c['ds'][0]]; l=np.mean([x*np.array([1 if d[3]==c['ds'][3] else -1,1,1]) for x,d in zip(o,[d for d in DS if d[0]!=c['ds'][0]])],0); return arm(l)(c,h)
        ev('arm, lever from other rec',cv,sel)
        for z in(.1,.2,.3): ev(f'arm lever z={z}',arm(np.array([0,0,-z])),sel)
        for tv in(.15,.3,.6): ev(f'accelerometer leaky {tv}',leaky(tv,0),sel)
