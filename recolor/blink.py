# How much a recording blinks (colour, brightness), its grain and plain white, through the whole path: OUT=<test-lit.sh's folder>.
import os,struct,math,numpy as np,cv2,subprocess
R=os.environ.get('RECOLOR_DIR',os.path.dirname(os.path.abspath(__file__))+'/work'); O=os.environ['OUT']; N_=900
src=open(os.path.dirname(os.path.abspath(__file__))+'/frames.py').read().split("os.makedirs")[0].replace("rec=sys.argv[1]","rec=O0").replace("R=os.environ","O0=os.environ['OUT']+'/camera.pv2c'; R=os.environ",1); exec(src)
S=np.array([[float(x) for x in l.split(',')[1:10]] for l in open(O+'/head.csv') if l.startswith('S,')]); tS=S[:,0]; qS=S[:,5:9]
def qm(a,b): x,y,z,w=a; X,Y,Z,W=b; return np.array([w*X+x*W+y*Z-z*Y,w*Y-x*Z+y*W+z*X,w*Z+x*Y-y*X+z*W,w*W-x*X-y*Y-z*Z])
ax=lambda d,i: np.array([math.sin(math.radians(d)/2) if k==i else 0 for k in range(3)]+[math.cos(math.radians(d)/2)])
mount=[qm(ax(17.3,1),ax(-28.7,0)),qm(ax(-17.2,1),ax(-27.8,0))]
pos=[qS[np.abs(tS-r[0]).argmin()] for r in full]; turn=np.array([0]+[2*math.degrees(math.acos(min(1,abs(a@b)))) for a,b in zip(pos,pos[1:])])
s0=max(range(0,len(full)-N_,30),key=lambda i:turn[i:i+N_].sum()); print('pictures',s0,'to',s0+N_,'turning %.0f deg in 5 s'%turn[s0:s0+N_].sum())
dec=lambda s: np.where(s<=.04045,s/12.92,((s+.055)/1.055)**2.4); lut=(dec(np.arange(256)/255.)*65535).astype(np.uint16)
G=[get(s0+i) for i in range(N_)]
with open(O+'/l.u16','wb') as f:
    for g in G: f.write(lut[g].tobytes())
np.array([[qm(pos[s0+i],mount[e]) for e in (0,1)] for i in range(N_)],np.float32).tofile(O+'/l.q')

import time,threading
env=dict(os.environ,RECOLOR_CAMERA='1',RECOLOR_PROGRAM=R+'/build/src/xrt/targets/recolor/psvr2-recolor',RECOLOR_MODEL=R+'/model/ddcolor-tiny-256-b2-fp16.onnx',RECOLOR_IN=O+'/l.u16',RECOLOR_POSES=O+'/l.q',XRT_LOG='info',PSVR2_SKYBOX='none')
def smi():
    u,p,m,c=[float(x) for x in subprocess.run(['nvidia-smi','--query-gpu=utilization.gpu,power.draw,memory.used,clocks.gr','--format=csv,noheader,nounits'],capture_output=True,text=True).stdout.split(',')]; return u,p,m,c
def sample(sec=None,proc=None):
    r=[]; t=time.time()
    while (time.time()-t<sec) if sec else proc.poll() is None: r.append(smi()); time.sleep(.25)
    return np.array(r)
idle=sample(sec=4); print('idle: GPU %.0f%%, %.0f W, %.0f MiB, %.0f MHz'%tuple(idle.mean(0)))

env.update(RECOLOR_HZ='20',RECOLOR_VIVID='1',RECOLOR_LIFT='1',RECOLOR_SHARP='0.2',RECOLOR_HANDS='skin',RECOLOR_NEED='40',RECOLOR_COLOUR='12',RECOLOR_BRIGHT='0.40')
V=[('grey',dict(RECOLOR_CAMERA='0')),('recolor',dict(RECOLOR_CLEAN='8'))]
j=lambda a: np.abs(a[1:-1]-(a[:-2]+a[2:])/2)
tu=turn[s0:s0+N_]; still=[i for i in range(400,N_-1) if tu[i-1:i+2].max()<0.15]; print('pictures with the head nearly still:',len(still))
for n,x in V:
    p=subprocess.Popen([R+'/build/tests/tests_psvr2_passthrough_gpu','[recolorlive]'],env=dict(env,RECOLOR_OUT=O+'/l.rgba',**x),stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
    g=[]; th=threading.Thread(target=lambda: g.extend(sample(proc=p))); th.start(); out=p.communicate()[0]; th.join()
    print('##',n,'exit',p.returncode,'GPU %.0f%%'%np.array(g)[len(g)//2:,0].mean()); print('\n'.join(l for l in out.splitlines() if 'pictures/s' in l or 'curve' in l or 'tint' in l or 'late' in l))
    v=np.memmap(O+'/l.rgba',np.uint8,'r').reshape(-1,2,512,512,4)
    for e in (0,1):
        lab=np.stack([cv2.cvtColor(cv2.resize(np.array(v[t,e,...,2::-1]),(64,64),interpolation=cv2.INTER_AREA).astype(np.float32)/255,cv2.COLOR_BGR2Lab) for t in range(300,len(v))]); d=np.hypot(j(lab[...,1]),j(lab[...,2])); c=np.hypot(lab[...,1],lab[...,2])
        L=lambda t: cv2.cvtColor(np.array(v[t,e,...,2::-1]).astype(np.float32)/255,cv2.COLOR_BGR2Lab)[...,0]
        w=[(np.array(v[t,e,...,:3]).min(-1)>=254).mean()*100 for t in range(300,len(v),10)]; b=lab[...,0].mean((1,2)); print('   plain white: mean %.2f%% of the picture, worst %.1f%%; mean brightness per 1.7 s:'%(np.mean(w),max(w)),[int(x) for x in b[::100]])
        gr=[]; fine=[]; med=[]; gt=[]
        for t in still[::6]:
            a,b,k=L(t-1),L(t),L(t+1); gr.append(np.median(np.abs(b-(a+k)/2)))
            h=b-cv2.GaussianBlur(b,(0,0),1.5); fine.append(np.median(np.abs(h))); med.append(np.percentile(np.abs(cv2.GaussianBlur(b,(0,0),1.0)-cv2.GaussianBlur(b,(0,0),3)),95))
        print('  %s: blink brightness %.2f colour %.2f, colour %.1f, brightness %.0f | still: grain between pictures %.2f, grain in one %.2f, strong edges (95%%) %.2f'%('LR'[e],j(lab[...,0]).mean(),d.mean(),c.mean(),lab[...,0].mean(),np.mean(gr),np.mean(fine),np.mean(med)),flush=True)
    for t in (300,450,600): cv2.imwrite(O+'/blink-%s-%d.png'%(n,t),np.hstack([np.array(v[t,e,...,2::-1]) for e in (0,1)]))
    del v
for f in ('l.u16','l.q','l.rgba'): os.remove(O+'/'+f)
