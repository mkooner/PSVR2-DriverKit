from hold import *
import sys
turn=lambda c,h: np.degrees(np.arccos(np.clip((np.trace(c['R0'].T@atR(c,h))-1)/2,-1,1)))
def dr(c,h,tv=1e9,acc=True):
    p=np.zeros(3); v=c['v'].copy(); tt=0
    for t,a in zip(c['t'],c['aw']):
        if t>h: break
        d=t-tt; tt=t; v=(v+a*d*acc)*np.exp(-d/tv); p+=v*d
    return c['p0']+p,v
for c in CASES: c['p15'],c['v15']=dr(c,.15)
def coast(tau,lz=0,fwd=0):
    def f(c,h):
        if h<=.15: return c['p15']
        x=h-.15; p=c['p15']+c['v15']*tau*(1-np.exp(-x/tau)) if tau>0 else c['p15'].copy()
        if lz: p=p+(atR(c,h)-atR(c,.15))@np.array([0,0,-lz])
        return p
    return f
def imu_spring(tv,tp,lz=0):
    # keep integrating the accelerometer, velocity and offset both pulled back (an error can't build up)
    memo={}
    def f(c,h):
        if h<=.15: return c['p15']
        k=id(c)
        if k not in memo:
            o=np.zeros(3); v=c['v15'].copy(); tt=.15; out=[]
            for t,a in zip(c['t'],c['aw']):
                if t<=.15: continue
                d=t-tt; tt=t; v=(v+a*d)*np.exp(-d/tv); o=(o+v*d)*np.exp(-d/tp); out.append((t,o.copy()))
            memo[k]=out
        i=min(np.searchsorted([x[0] for x in memo[k]],h),len(memo[k])-1); p=c['p15']+memo[k][i][1]
        if lz: p=p+(atR(c,h)-atR(c,.15))@np.array([0,0,-lz])
        return p
    return f
W=[('now (IMU 150 ms, coast .15)',coast(.15)),('coast .05',coast(.05)),('coast .08',coast(.08)),('stop at 150 ms',coast(0)),('coast .05 + lever .1',coast(.05,.1)),('coast .05 + lever .2',coast(.05,.2)),('coast .05 + lever .3',coast(.05,.3)),('coast .15 + lever .2',coast(.15,.2)),('spring .15/.3',imu_spring(.15,.3)),('spring .15/.6',imu_spring(.15,.6)),('spring .3/.3',imu_spring(.3,.3)),('spring .3/.15',imu_spring(.3,.15)),('spring .15/.3 + lever .2',imu_spring(.15,.3,.2)),('spring .1/.3',imu_spring(.1,.3))]
vel=lambda c:np.linalg.norm(c['v'])
for nm,sel in [('all',lambda c,h:True),('turned >40',lambda c,h:turn(c,h)>40),('turned 15-40',lambda c,h:15<turn(c,h)<=40),('turned <15',lambda c,h:turn(c,h)<=15),('speed .3-1.2 m/s',lambda c,h:.3<vel(c)<1.2),('speed >1.2',lambda c,h:vel(c)>=1.2),('rec a',lambda c,h:c['ds'][0]=='a'),('rec b',lambda c,h:c['ds'][0]=='b')]:
    n=[sum(h in c['tr'] and sel(c,h) for c in CASES) for h in H]; print('--',nm,'n',n)
    for w,f in W: ev(w,f,sel)
