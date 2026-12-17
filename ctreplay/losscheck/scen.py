# Per picture and controller: LEDs that geometry says the cameras could see (tracked pose, or between the ends of a loss), and which scenarios it belongs to
import sys; W,LOGS=sys.argv[1:3]; exec(open(W+'/truth.py').read())
TAGS=['slow <0.5 m/s','0.5-1.25 m/s','1.25-2 m/s','2-3.6 m/s','over 3.6 m/s','direction change','10-20 cm','20-30 cm','1-6 LEDs facing','behind/over shoulder','both moving >1 m/s','within 1 s of a loss']
tot={}
for d in ['20261213-203924','20261213-215431','20261213-220450']:
    L,F,P=load(d); T=np.array(sorted(P)); pos={};vis={};trk={}
    for k in (0,1):
        ft=np.array(sorted(F[k])); X=np.array([F[k][t][0] for t in ft]); p=np.stack([np.interp(T,ft,X[:,i]) for i in range(3)],1); i=np.clip(np.searchsorted(ft,T),1,len(ft)-1); gap=ft[i]-ft[i-1]
        near=np.where(abs(ft[i]-T)<abs(ft[i-1]-T),i,i-1); trk[k]=np.isin(T,ft); ok=(T>=ft[0])&(T<=ft[-1])&((gap<1.5e9)|trk[k]); pos[k]=p
        v=np.full(len(T),-1)
        for j in np.where(ok)[0]:
            R=F[k][ft[near[j]]][1]
            if not trk[k][j]:
                a,b=F[k][ft[i[j]-1]][1],F[k][ft[i[j]]][1]; R=a@expR(logR(a.T@b)*(T[j]-ft[i[j]-1])/max(1,gap[j]))
            v[j]=sum(len(expected(L[k],p[j],R,c)[0]) for c in P[T[j]])
            if trk[k][j]: v[j]=sum(match(L[k],p[j],R,c,c[3])[0] for c in P[T[j]])
        vis[k]=v
    ts=(T-T[0])/1e9; S={}; V={}
    for k in (0,1):
        a=np.searchsorted(T,T-5e7); b=np.clip(np.searchsorted(T,T+5e7),0,len(T)-1); dt=np.maximum((T[b]-T[a])/1e9,.01)[:,None]; V[k]=(pos[k][b]-pos[k][a])/dt; S[k]=np.linalg.norm(V[k],axis=1)
    out=[]
    for k in (0,1):
        sp=S[k]; a=np.searchsorted(T,T-1e8); b=np.clip(np.searchsorted(T,T+1e8),0,len(T)-1); turn=(np.einsum('ij,ij->i',V[k][a],V[k][b])<0)&(S[k][a]>.7)&(S[k][b]>.7)
        dist=np.array([min(np.linalg.norm(pos[k][j]-c[1]) for c in P[T[j]]) for j in range(len(T))]); head=np.array([np.mean([c[1] for c in P[t]],0) for t in T]); fw=np.array([np.mean([-c[2][:,2] for c in P[t]],0) for t in T]); fw/=np.linalg.norm(fw,axis=1,keepdims=True); rel=pos[k]-head; fwd=np.einsum('ij,ij->i',rel,fw)
        ft=np.array(sorted(F[k])); ends=[z for a1,z in zip(ft,ft[1:]) if z-a1>1e8]; aft=np.zeros(len(T),bool)
        for z in ends: aft|=(T>=z-1.2e9)&(T<=z+1e9)
        c=[sp<.5,(sp>=.5)&(sp<1.25),(sp>=1.25)&(sp<2),(sp>=2)&(sp<3.6),sp>=3.6,turn,(dist>=.1)&(dist<.2),(dist>=.2)&(dist<.3),(vis[k]>=1)&(vis[k]<=6),(fwd<0.02)&(rel[:,1]>-.35),(S[0]>1)&(S[1]>1),aft]
        m=sum((x.astype(int)<<i) for i,x in enumerate(c)); out.append((vis[k],m))
        g=vis[k]>=0
        for i,x in enumerate(c):
            e=tot.setdefault(i,np.zeros(3)); e+=[(x&g).sum(),(x&g&(vis[k]>=4)).sum(),(x&g&(vis[k]>=4)&trk[k]).sum()]
    # even 60 Hz grid
    grid=np.arange(0,ts[-1],.016683); j=np.clip(np.searchsorted(ts,grid),0,len(ts)-1)
    with open(f'{W}/vis-{d}.txt','w') as f:
        for q in j: f.write(f"{out[0][0][q]} {out[0][1][q]} {out[1][0][q]} {out[1][1][q]}\n")
print('in the recordings: scenario | seconds | 4+ LEDs facing a camera | tracked of those')
for i,n in enumerate(TAGS): e=tot[i]; print(f'  {n:24s} {e[0]/60:6.1f} s   {100*e[1]/max(e[0],1):3.0f}%   {100*e[2]/max(e[1],1):5.1f}%')
