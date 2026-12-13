import numpy as np,csv,sys
def mat(q):
    q=q/np.linalg.norm(q,axis=-1,keepdims=True); x,y,z,w=np.moveaxis(q,-1,0)
    return np.stack([1-2*(y*y+z*z),2*(x*y-z*w),2*(x*z+y*w),2*(x*y+z*w),1-2*(x*x+z*z),2*(y*z-x*w),2*(x*z-y*w),2*(y*z+x*w),1-2*(x*x+y*y)],-1).reshape(q.shape[:-1]+(3,3))
def log(M):
    v=np.stack([M[...,2,1]-M[...,1,2],M[...,0,2]-M[...,2,0],M[...,1,0]-M[...,0,1]],-1)/2; s=np.linalg.norm(v,axis=-1); a=np.arctan2(s,(np.trace(M,axis1=-2,axis2=-1)-1)/2)
    return v*(a/np.maximum(s,1e-9))[...,None]
def quat(M):
    o=[]
    for m in M:
        w=np.sqrt(max(0,1+m[0,0]+m[1,1]+m[2,2]))/2
        if w>1e-2: q=[(m[2,1]-m[1,2])/(4*w),(m[0,2]-m[2,0])/(4*w),(m[1,0]-m[0,1])/(4*w),w]
        else:
            e,v=np.linalg.eigh(np.array([[m[0,0]-m[1,1]-m[2,2],0,0,0],[m[0,1]+m[1,0],m[1,1]-m[0,0]-m[2,2],0,0],[m[0,2]+m[2,0],m[1,2]+m[2,1],m[2,2]-m[0,0]-m[1,1],0],[m[2,1]-m[1,2],m[0,2]-m[2,0],m[1,0]-m[0,1],np.trace(m)]])); q=v[:,-1]
        o.append(q)
    return np.array(o)
C={}
for l in open('campose.txt'):
    f=l.strip().split(',')
    if f[1]=='0': C[int(f[2])]=list(map(float,f[3:]))
tc=np.array(sorted(C)); P=np.array([C[t] for t in tc]); Cm=mat(P[:,3:])
V=[[int(r['submit_ns'])]+[float(r[k]) for k in('qx','qy','qz','qw')] for r in csv.DictReader(l for l in open(sys.argv[1]) if l[0]!='#') if r['valid']=='1' and r['pos_tracked']=='1' and float(r['qw'])!=1.0]
V.sort(); tv=np.array([v[0] for v in V]); q=np.array([v[1:] for v in V])
for i in range(1,len(q)):
    if q[i]@q[i-1]<0: q[i]*=-1
best=None
for lag in np.arange(-40,41,4)*1e6:
    t=tc+lag; ok=(t>tv[0])&(t<tv[-1]); n=ok.sum(); Hq=np.stack([np.interp(t[ok]-tv[0],tv-tv[0],q[:,k]) for k in range(4)],-1); Hm=mat(Hq); Ck=Cm[ok]
    d=30; A=log(np.swapaxes(Hm[:-d],1,2)@Hm[d:]); Bv=log(np.swapaxes(Ck[:-d],1,2)@Ck[d:]); k=np.linalg.norm(Bv,axis=1)>.1; w=np.ones(k.sum())
    for _ in range(20):
        U,_s,Vt=np.linalg.svd((A[k]*w[:,None]).T@Bv[k]); M=U@np.diag([1,1,np.linalg.det(U@Vt)])@Vt; e=np.linalg.norm(A[k]-Bv[k]@M.T,axis=1); w=1/(1+(e/.02)**2)
    if best is None or np.median(e)<best[0]: best=(np.median(e),lag,M,k.sum())
print('mount: median error %.2f deg, lag %.0f ms, %d pairs'%(np.degrees(best[0]),best[1]/1e6,best[3]), 'cam0 in head, deg',np.degrees(log(best[2])).round(1))
H=Cm@best[2].T; pos=P[:,:3]-H@np.array([0,0,-.07])
with open('record-a.csv','w') as f:
    for t,p,qq in zip(tc,pos,quat(H)): f.write('O,%d,%.6f,%.6f,%.6f,%.7f,%.7f,%.7f,%.7f\n'%(t,*p,*qq))
