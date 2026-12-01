# Frames from a recording, both eyes, unwarped about as the driver does (an equidistant lens assumed), square root brightening.
import struct,sys,os,numpy as np,cv2
R=os.environ.get('RECOLOR_DIR',os.path.dirname(os.path.abspath(__file__))+'/work'); rec=sys.argv[1]; O=os.environ.get('OUT',R+'/out'); W=H=1016; S=1024
def bc4(raw):
    b=np.frombuffer(raw,np.uint8).reshape(-1,8); a0=b[:,0].astype(int); a1=b[:,1].astype(int); bits=np.zeros(len(b),np.uint64)
    for i in range(6): bits|=b[:,2+i].astype(np.uint64)<<np.uint64(8*i)
    idx=np.stack([((bits>>np.uint64(3*k))&np.uint64(7)).astype(int) for k in range(16)],1)
    p=np.zeros((len(b),8),int); p[:,0]=a0; p[:,1]=a1; g=a0>a1
    for i in range(2,8): p[:,i]=np.where(g,((8-i)*a0+(i-1)*a1)//7,0)
    for i in range(2,6): p[:,i]=np.where(g,p[:,i],((6-i)*a0+(i-1)*a1)//5)
    p[:,6]=np.where(g,p[:,6],0); p[:,7]=np.where(g,p[:,7],255)
    return np.take_along_axis(p,idx,1).astype(np.uint8).reshape(len(b)//256,256,4,4).transpose(0,2,1,3).reshape(-1,1024)[:H,:W]
NP=1024; A=np.radians(150); u=(np.arange(NP)+.5)/NP-.5; yaw,pit=np.meshgrid(u*A,u*A)
d=np.stack([np.cos(pit)*np.sin(yaw),np.sin(pit),np.cos(pit)*np.cos(yaw)],-1)
th=np.arccos(np.clip(d[...,2],-1,1)); r=th/np.radians(75)*(W/2); ph=np.arctan2(d[...,1],d[...,0])
mx=(W/2+r*np.cos(ph)).astype(np.float32); my=(H/2+r*np.sin(ph)).astype(np.float32); out=th>np.radians(75); n=S*H//2
f=open(rec,'rb'); assert f.read(4)==b'PV2C'; recs=[]; pos=8; size=os.path.getsize(rec)
while pos+16<=size:
    f.seek(pos); ns,ln,dr=struct.unpack('<QII',f.read(16)); recs.append((ns,pos+16,ln)); pos+=16+ln
full=[x for x in recs if x[2]>=256+2*n]; T=(full[-1][0]-full[0][0])/1e9
print(len(recs),'records',len(full),'with both pictures',f'{T:.1f} s',f'{len(full)/T:.1f} Hz')
def get(i):
    f.seek(full[i][1]); b=f.read(full[i][2]); o=[]
    for e in range(2):
        g=bc4(b[256+e*n:256+(e+1)*n]); g=cv2.remap(g,mx,my,cv2.INTER_LINEAR); g[out]=0; o.append((255*np.sqrt(g/255.)).astype(np.uint8))
    return np.hstack(o)
os.makedirs(O+'/frames',exist_ok=True)
for k in range(1,12): cv2.imwrite(f'{O}/frames/pick_{k:02d}.png',get(len(full)*k//12))
for k in range(120): cv2.imwrite(f'{O}/frames/seq_{k:03d}.png',get(len(full)//2+k))
t=[cv2.resize(cv2.imread(f'{O}/frames/pick_{k:02d}.png'),(800,400)) for k in range(1,9)]
cv2.imwrite(O+'/grey_sheet.png',np.vstack([np.hstack(t[i:i+2]) for i in range(0,8,2)]))
