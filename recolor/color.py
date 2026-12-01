import sys,os,subprocess,glob,numpy as np,cv2
R=os.environ.get('RECOLOR_DIR',os.path.dirname(os.path.abspath(__file__))+'/work'); O=os.environ.get('OUT',R+'/out'); D=O+'/frames/'; env=dict(os.environ,LD_PRELOAD='/usr/lib/libcudnn.so.9')
picks=sorted(glob.glob(D+'pick_*.png')); seq=sorted(glob.glob(D+'seq_*.png'))
def levels(g):  # black level off, then brightened: what the sensor's grey floor hides
    x=g.astype(np.float32)/255; lin=x*x; lo=np.percentile(lin[x>0.05],1); hi=np.percentile(lin,99.7)
    return np.clip((lin-lo)/(hi-lo),0,1)**0.45*(g>8)
def eyes(p,mode):
    g=cv2.imread(p,0); g=g if mode=='plain' else (levels(g)*255).astype(np.uint8)
    return [g[:,:1024],g[:,1024:]]
def run(size,files,mode,tag):
    L=[[cv2.cvtColor((cv2.cvtColor(e,cv2.COLOR_GRAY2BGR)/255.).astype(np.float32),cv2.COLOR_BGR2Lab)[...,0] for e in eyes(f,mode)] for f in files]
    a=[]
    for pair in L:
        for l in pair:
            s=cv2.resize(l,(size,size),interpolation=cv2.INTER_AREA)
            rgb=cv2.cvtColor(np.dstack([s,s*0,s*0]),cv2.COLOR_Lab2RGB); a.append(rgb.transpose(2,0,1))
    i,o=f'{O}/{tag}.in',f'{O}/{tag}.out'; np.array(a,np.float32).tofile(i)
    print(subprocess.run([R+'/bench',f'{R}/model/ddcolor-tiny-{size}-b2-fp16.onnx','1',i,o],env=env,capture_output=True,text=True).stdout.strip())
    ab=np.fromfile(o,np.float32).reshape(-1,2,2,size,size); os.remove(i); os.remove(o); return L,ab
def paint(l,ab):
    ab=cv2.resize(ab.transpose(1,2,0),(1024,1024),interpolation=cv2.INTER_LINEAR)
    return (np.clip(cv2.cvtColor(np.dstack([l,ab]).astype(np.float32),cv2.COLOR_Lab2BGR),0,1)*255).astype(np.uint8)
def lab(im,t): return cv2.putText(im,t,(12,40),cv2.FONT_HERSHEY_SIMPLEX,1.2,(255,255,255),2)
use=[picks[k] for k in (1,3,4,7)]
res={}
for mode in ('plain','levels'):
    for size in (256,384,512): res[mode,size]=run(size,use,mode,'t')
for mode in ('plain','levels'):
    rows=[]
    for k in range(len(use)):
        l=res[mode,256][0][k][1]; g=(np.dstack([l]*3)*2.55).astype(np.uint8)
        rows.append(np.hstack([cv2.resize(lab(x.copy(),t),(512,512)) for x,t in [(g,'grey'),(paint(l,res[mode,256][1][k][1]),'256'),(paint(l,res[mode,384][1][k][1]),'384'),(paint(l,res[mode,512][1][k][1]),'512')]]))
    cv2.imwrite(f'{O}/color_{mode}.png',np.vstack(rows))
print('saturation (mean ab length) ',{k:round(float(np.hypot(*v[1].transpose(2,0,1,3,4)).mean()),1) for k,v in res.items()})
# over time and between the eyes: 120 pictures in a row, what's outside the image circle left out
m=cv2.imread(seq[0],0)[:,:1024]>8
for size in (256,384,512):
    L,ab=run(size,seq,'levels','s'); mm=cv2.resize(m.astype(np.uint8),(size,size))>0
    d=np.hypot(*(ab[1:]-ab[:-1]).transpose(2,0,1,3,4))[...,mm]; s=np.hypot(*ab.transpose(2,0,1,3,4))[...,mm].mean(); sm=np.copy(ab)
    for t in range(1,len(sm)): sm[t]=sm[t-1]*.85+ab[t]*.15
    ds=np.hypot(*(sm[1:]-sm[:-1]).transpose(2,0,1,3,4))[...,mm]
    e=np.hypot(*(ab[:,0].mean((0,2,3))-ab[:,1].mean((0,2,3))))
    print(f'{size}: colour strength {s:.1f}; change per picture mean {d.mean():.2f}, p99 {np.percentile(d,99):.1f}, pictures jumping >5 on average {(d.reshape(119,-1).mean(1)>5).sum()}; smoothed: mean {ds.mean():.2f} p99 {np.percentile(ds,99):.1f}; left/right average differs {e:.1f}')
    if True:
        w=cv2.VideoWriter(f'{O}/seq_{size}.mp4',cv2.VideoWriter_fourcc(*'mp4v'),60,(1536,512))
        for t in range(120): w.write(np.hstack([cv2.resize(x,(512,512)) for x in ((np.dstack([L[t][1]]*3)*2.55).astype(np.uint8),paint(L[t][1],ab[t,1]),paint(L[t][1],sm[t,1]))]))
        w.release()
