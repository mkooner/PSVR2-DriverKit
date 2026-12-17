exec(open('/tmp/claude-1000/s/737856447256/scratchpad/samcause/truth.py').read())
from collections import defaultdict
BR=[0,20,40,60,65,70,74,78,82,86,90,95]; E=defaultdict(list); FL=defaultdict(list); RA=defaultdict(list); seen=defaultdict(int); n=defaultdict(int); ctl=defaultdict(int); allr=defaultdict(int); cs=defaultdict(lambda:[0,0])
for d in ('20261213-203924','20261213-215431','20261213-220450'):
    L,F,P=load(d)
    for k in (0,1):
        for t,(p,R) in F[k].items():
            if t not in P: continue
            for c in P[t]:
                X=p+L[k][:,:3]@R.T-c[1]; D=np.linalg.norm(X,axis=1); u=X/D[:,None]; nn=L[k][:,3:]@R.T; ax=-c[2][:,2]
                ang=np.degrees(np.arccos(np.clip(u@ax,-1,1))); face=np.einsum('ij,ij->i',-u,nn)>0.42   # clearly facing
                rays=c[3]
                for i in np.where(face&(ang<95)&(D>.12))[0]:
                    b=np.searchsorted(BR,ang[i],side='right')-1; n[b]+=1; cs[(c[0],b)][0]+=1
                    if len(rays)==0: continue
                    e=np.linalg.norm(rays-u[i],axis=1); j=e.argmin()
                    if e[j]*D[i]<.010:
                        seen[b]+=1; cs[(c[0],b)][1]+=1; E[b].append(e[j]*381)
                        v=rays[j]; r=lambda x:np.array([x@c[2][:,0],x@c[2][:,1]])/max(1e-3,x@ax); q=r(v)-r(u[i]); FL[b].append(np.hypot(*q)*381)
                        rd=u[i]-ax*(u[i]@ax); rd/=max(1e-9,np.linalg.norm(rd)); RA[b].append((v-u[i])@rd*381)
                    # control: the same LED turned 25 deg about the camera's axis, off the controller
                for q in rays: allr[np.searchsorted(BR,np.degrees(np.arccos(np.clip(q@ax,-1,1))),side='right')-1]+=1
rm=lambda v: np.sqrt(np.mean(np.square(v))) if len(v) else float('nan')
print('angle from axis | LEDs that should show | on a spot | error by angle (px, rms / median) | outward | same error on the flat picture (rms) | by camera: share on a spot')
for b in range(len(BR)-1):
    if n[b]: print(f'  {BR[b]:2d}-{BR[b+1]:2d} deg: {n[b]:7d} | {100*seen[b]/n[b]:5.1f}% | {rm(E[b]):.2f} / {np.median(E[b]) if E[b] else float("nan"):.2f} | {np.mean(RA[b]) if RA[b] else float("nan"):+.2f} | {rm(FL[b]):6.2f} | '+' '.join(f'cam{c} {100*cs[(c,b)][1]/max(1,cs[(c,b)][0]):.0f}% ({cs[(c,b)][0]})' for c in range(4))+f' | spots of any kind out there {allr[b]}')
