import numpy as np, sys
W=sys.argv[1]; LOGS=sys.argv[2]
def qR(q):
    x,y,z,w=q; return np.array([[1-2*(y*y+z*z),2*(x*y-z*w),2*(x*z+y*w)],[2*(x*y+z*w),1-2*(x*x+z*z),2*(y*z-x*w)],[2*(x*z-y*w),2*(y*z+x*w),1-2*(x*x+y*y)]])
def logR(R):
    c=np.clip((np.trace(R)-1)/2,-1,1); a=np.arccos(c); v=np.array([R[2,1]-R[1,2],R[0,2]-R[2,0],R[1,0]-R[0,1]]); return v/2 if a<1e-6 else v*a/(2*np.sin(a))
def expR(v):
    a=np.linalg.norm(v); 
    if a<1e-12: return np.eye(3)
    k=v/a; K=np.array([[0,-k[2],k[1]],[k[2],0,-k[0]],[-k[1],k[0],0]]); return np.eye(3)+np.sin(a)*K+(1-np.cos(a))*K@K
def load(d):
    L={0:[],1:[]};F={0:{},1:{}};P={}
    for l in open(f'{W}/tr-{d}.txt'):
        p=l.rstrip('\n').split(',')
        if p[0]=='L': L[int(p[1])].append([float(x) for x in p[3:9]])
        elif p[0]=='F': v=[float(x) for x in p[4:11]]; F[int(p[1])][int(p[2])]=(np.array(v[:3]),qR(v[3:]))
        elif p[0]=='P':
            v=[float(x) for x in p[3:10]]; B=[list(map(float,b.split(':'))) for b in p[10:]]
            r=np.array([[b[0],b[1],-1.0] for b in B]).reshape(-1,3); r/=np.maximum(np.linalg.norm(r,axis=1,keepdims=True),1e-9)
            R=qR(v[3:]); P.setdefault(int(p[2]),[]).append((int(p[1]),np.array(v[:3]),R,r@R.T,np.array([[b[2],b[3],b[4]] for b in B]).reshape(-1,3)))
    return {k:np.array(v) for k,v in L.items()},F,P
def expected(leds,p,R,cam):   # LEDs that should face and be inside this camera: directions, distance, index
    X=p+leds[:,:3]@R.T-cam[1]; d=np.linalg.norm(X,axis=1); u=X/d[:,None]; n=leds[:,3:]@R.T
    ok=(np.einsum('ij,ij->i',-u,n)>0.2079)&(u@(-cam[2][:,2])>np.cos(np.radians(78))); return u[ok],d[ok],np.where(ok)[0]
def match(leds,p,R,cam,rays,tol=0.010):
    """LEDs of this pose that land on a blob (within tol metres at the LED), and expected."""
    u,d,i=expected(leds,p,R,cam)
    if len(u)==0 or len(rays)==0: return 0,len(u),set()
    D=np.linalg.norm(rays[None]-u[:,None],axis=2)*d[:,None]; used=set(); n=0
    for a in np.argsort(D.min(1)):
        b=int(D[a].argmin())
        if D[a,b]<tol and b not in used: used.add(b); n+=1
    return n,len(u),used
def imu(d,h):
    A=np.array([[float(x) for x in l.split(',')[:8]] for l in open(f'{LOGS}/sense-{d}-{h}.csv') if l[0]!='#' and l.count(',')>=11]); return A[np.argsort(A[:,0])]
def gyro_rot(A,t0,t1,M,bias):
    i=np.searchsorted(A[:,0],[t0,t1]); R=np.eye(3); t=t0
    for r in A[i[0]:i[1]+1]:
        e=min(r[0],t1); 
        if e>t: R=R@expR(M@(r[2:5]-bias)*(e-t)/1e9); t=e
    return R
def calib(A,F,td):
    ts=sorted(F); w=[];g=[]
    for a,b in zip(ts,ts[1:]):
        if b-a<25e6:
            v=logR(F[a][1].T@F[b][1])/((b-a)/1e9); i=np.searchsorted(A[:,0],[a+td,b+td])
            if i[1]-i[0]>=3 and 1<np.linalg.norm(v)<15: w.append(v); g.append(A[i[0]:i[1],2:5].mean(0))
    w=np.array(w);g=np.array(g); U,S,V=np.linalg.svd((g-g.mean(0)).T@(w-w.mean(0))); D=np.diag([1,1,np.sign(np.linalg.det(V.T@U.T))]); M=V.T@D@U.T
    r=w-g@M.T; return M,np.zeros(3),np.median(np.linalg.norm(r,axis=1)),len(w)
