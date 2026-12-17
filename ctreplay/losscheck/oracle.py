import sys,pickle; W,LOGS,d=sys.argv[1:4]; exec(open(W+'/truth.py').read())
L,F,P=load(d); T=sorted(P); out=[]; TD=8e6
hand={}
for k in (0,1):
    c=[(calib(imu(d,h),F[k],TD)[2],h) for h in 'LR']; hand[k]=min(c)[1]
def free(t,k):
    r=[]
    for c in P[t]:
        keep=np.ones(len(c[3]),bool); o=1-k
        if t in F[o] and len(c[3]):
            p,R=F[o][t]; X=p+L[o][:,:3]@R.T-c[1]; D=np.linalg.norm(X,axis=1); u=X/D[:,None]
            keep&=(np.linalg.norm(c[3][None]-u[:,None],axis=2)*D[:,None]).min(0)>0.012
        r.append((c,c[3][keep],c[4][keep]))
    return r
def search(k,R,fr,c0,rad):
    leds=L[k]; N=leds[:,3:]@R.T; off=leds[:,:3]@R.T; lines=[]
    for vi,(c,rays,_) in enumerate(fr):
        for b in range(len(rays)):
            for l in np.where(-(N@rays[b])>0.15)[0]:
                a=c[1]-off[l]; s=(c0-a)@rays[b]
                if s>0.04 and np.linalg.norm(a+s*rays[b]-c0)<rad: lines.append((vi,b,l,a,rays[b]))
    if len(lines)<2: return None
    V=np.array([x[0] for x in lines]);B=np.array([x[1] for x in lines]);E=np.array([x[2] for x in lines]);A=np.array([x[3] for x in lines]);D=np.array([x[4] for x in lines])
    i,j=np.triu_indices(len(lines),1); ok=~((V[i]==V[j])&((B[i]==B[j])|(E[i]==E[j]))); i,j=i[ok],j[ok]
    w=A[i]-A[j]; bb=(D[i]*D[j]).sum(1); dd=(D[i]*w).sum(1); ee=(D[j]*w).sum(1); den=1-bb*bb; g=den>1e-5; i,j,w,bb,dd,ee,den=[x[g] for x in (i,j,w,bb,dd,ee,den)]
    s=(bb*ee-dd)/den;u=(ee-bb*dd)/den; pa=A[i]+s[:,None]*D[i]; pb=A[j]+u[:,None]*D[j]; m=(pa+pb)/2
    g=(s>.04)&(u>.04)&(np.linalg.norm(pa-pb,axis=1)<.012)&(np.linalg.norm(m-c0,axis=1)<rad); m=m[g]
    if len(m)==0: return None
    key=np.round(m/.006).astype(int); _,ix,cnt=np.unique(key,axis=0,return_index=True,return_counts=True); ix=ix[np.argsort(-cnt)][:60]; best=None
    for q in m[ix]:
        for _ in range(2):   # recentre on the proposals around it
            z=m[np.linalg.norm(m-q,axis=1)<.012]; q=z.mean(0)
        n=e=0; cams=0
        for c,rays,_ in fr:
            a,x,_u=match(leds,q,R,c,rays,.012); n+=a; e+=x; cams+=a>0
        sc=n-0.45*(e-n)
        if best is None or sc>best[0]: best=(sc,n,e,cams,q)
    return best
for k in (0,1):
    A=imu(d,hand[k]); M,b,_,_=calib(A,F[k],TD); ft=sorted(F[k])
    for a,z in zip(ft,ft[1:]):
        if not 100e6<=z-a<=1200e6: continue
        pa,Ra=F[k][a]; pz,Rz=F[k][z]; tot=Ra@gyro_rot(A,a+TD,z+TD,M,b); err=logR(tot.T@Rz); rows=[]
        for t in [t for t in T if a<t<z]:
            f=(t-a)/(z-a); R=Ra@gyro_rot(A,a+TD,t+TD,M,b)@expR(err*f); fr=free(t,k); nf=sum(len(x[1]) for x in fr)
            g=search(k,R,fr,pa+f*(pz-pa),.45) if nf>=2 else None
            lit=sum(len(x[1]) for x in fr); rows.append((t,nf,max([len(x[1]) for x in fr]+[0]),g,R))
        i=[x for x in ft if a-50e6<=x<a]; v=np.linalg.norm(pa-F[k][i[0]][0])/((a-i[0])/1e9) if i else 0
        wi=np.linalg.norm(A[np.searchsorted(A[:,0],a):np.searchsorted(A[:,0],z),2:5],axis=1); out.append(dict(d=d,k=k,a=a,z=z,v=v,rows=rows,gerr=np.degrees(np.linalg.norm(err)),spin=np.degrees(np.median(wi)) if len(wi) else 0,other=np.mean([t in F[1-k] for t,*_ in rows]) if rows else 0,pa=pa,pz=pz))
pickle.dump(out,open(f'{W}/oracle-{d}.pkl','wb'))
