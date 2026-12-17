# Leaves a controller only N LEDs (in one camera, or split over two) in windows of 1.5 s, 1.5 s apart; truth = the full recording's poses
import sys; W,d,N,ncam=sys.argv[1],sys.argv[2],int(sys.argv[3]),int(sys.argv[4]); LOGS='.'; exec(open(W+'/truth.py').read())
L,F,P=load(d); T=sorted(P); t0=T[0]; D=open(f'{W}/drop-{d}-{N}-{ncam}.txt','w'); J=open(f'{W}/win-{d}-{N}-{ncam}.txt','w')
for k in (0,1):
    cur=None; keep={}
    for t in T:
        ph=((t-t0)/1e9+1.5*k)%3.0; w=int(((t-t0)/1e9+1.5*k)//3)
        if ph>=1.5 or t not in F[k]: continue
        p,R=F[k][t]; seen=[]
        for c in P[t]:
            if not len(c[3]): seen.append((c,{},np.zeros(0,bool))); continue
            X=p+L[k][:,:3]@R.T-c[1]; dd=np.linalg.norm(X,axis=1); e=np.linalg.norm(c[3][None]-(X/dd[:,None])[:,None],axis=2)*dd[:,None]
            near=e.min(0)<.012; b4={int(e[:,b].argmin()):b for b in range(len(c[3])) if e[:,b].min()<.008}; seen.append((c,b4,near))
        if cur!=w: cur=w; keep={}
        # the same LEDs as long as they are seen, else the lowest-numbered (neighbours on the ring)
        order=sorted(range(len(seen)),key=lambda i:-len(seen[i][1]))[:ncam]; left=N; n=0
        for a,i in enumerate(order):
            want=left if a==len(order)-1 else (N+1)//2; c,b4,near=seen[i]; old=[l for l in keep.get(c[0],[]) if l in b4][:want]
            for l in sorted(b4):
                if len(old)>=want: break
                if l not in old: old.append(l)
            keep[c[0]]=old; left-=len(old); n+=len(old)
        for i,(c,b4,near) in enumerate(seen):
            ok={b4[l] for l in keep.get(c[0],[]) if l in b4} if i in order else set()
            for b in np.where(near)[0]:
                if b not in ok: D.write(f'{t} {c[0]} {b}\n')
        J.write(f'{k} {t} {ph:.3f} {n} {w}\n')
