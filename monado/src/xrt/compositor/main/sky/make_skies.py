# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
# Draws the four sky pictures here (numpy, Pillow; about 10 minutes each). Not part of the build.
# Four 360 degree skies, from formulas only (nothing copied). Linear light inside, sRGB out.
import numpy as np, sys
from PIL import Image, ImageDraw, ImageFont
W,H=6144,3072
def hexc(h): s=np.array([int(h[i:i+2],16) for i in(1,3,5)])/255; return np.where(s<=.04045,s/12.92,((s+.055)/1.055)**2.4).astype(np.float32)
def ss(a,b,x): t=np.clip((x-a)/(b-a),0,1); return t*t*(3-2*t)
def mix(a,b,t): return a+(b-a)*np.asarray(t)[...,None]
def hsh(x,y,z,s):
    n=(x.astype(np.uint32)*374761393+y.astype(np.uint32)*668265263+z.astype(np.uint32)*2147483647+np.uint32(s*974711))&0xffffffff
    n=((n^(n>>13))*1274126177)&0xffffffff; return ((n^(n>>16))&0xffff).astype(np.float32)/65535
def noise(x,y,z,s=1):
    i,j,k=np.floor(x).astype(np.int64),np.floor(y).astype(np.int64),np.floor(z).astype(np.int64)
    f,g,h=x-i,y-j,z-k; f,g,h=[t*t*t*(t*(t*6-15)+10) for t in(f,g,h)]; r=0
    for a in(0,1):
        for b in(0,1):
            for c in(0,1): r=r+hsh(i+a,j+b,k+c,s)*(f if a else 1-f)*(g if b else 1-g)*(h if c else 1-h)
    return r
def fbm(x,y,z,o=5,s=1,gain=.5):
    r=0;a=1;t=0
    for n in range(o): r=r+a*noise(x,y,z,s+n);t+=a;a*=gain;x,y,z=x*2.03+17,y*2.03+5,z*2.03+9
    return r/t
el=((.5-(np.arange(H)+.5)/H)*np.pi).astype(np.float32); lon=(((np.arange(W)+.5)/W-.5)*2*np.pi).astype(np.float32)
EL=el[:,None]; LON=lon[None,:]
def at(az,e): a,b=np.radians(az),np.radians(e); return np.array([np.sin(a)*np.cos(b),np.sin(b),-np.cos(a)*np.cos(b)])
DX,DY,DZ=np.cos(EL)*np.sin(LON),np.broadcast_to(np.sin(EL),(H,W)),-np.cos(EL)*np.cos(LON)
def dot(v): return DX*v[0]+DY*v[1]+DZ*v[2]
def ridged(seed,freq,o=7,rough=.52):
    x,z=np.sin(lon)*freq,np.cos(lon)*freq; r=0;a=1;t=0
    for n in range(o): v=1-np.abs(2*noise(x,np.zeros_like(x)+seed*3.7,z,seed+n)-1); r=r+a*v*v;t+=a;a*=rough;x,z=x*2.07+3,z*2.07+7
    return r/t
def vgrad(stops):
    e=np.degrees(el); p=np.array([s[0] for s in stops]); c=np.array([hexc(s[1]) for s in stops]); t=np.stack([np.interp(e,p,c[:,i]) for i in range(3)],-1)
    return np.repeat(t[:,None,:],W,1).astype(np.float32)
def stars(img,n,seed,band=None,bright=1,floor=0.02):
    r=np.random.default_rng(seed); v=r.normal(size=(n,3)); v/=np.linalg.norm(v,axis=1)[:,None]
    if band is not None: k=r.random(n)<.5; v[k]-=band*(v[k]@band)[:,None]*r.uniform(.72,1,k.sum())[:,None]; v/=np.linalg.norm(v,axis=1)[:,None]
    v=v[v[:,1]>floor]; m=r.random(len(v))**11*.95+.02; tint=r.random(len(v))
    cool,warm=np.array([.72,.83,1.]),np.array([1.,.84,.66])
    for d,b,t in zip(v,m,tint):
        e=np.arcsin(d[1]);x=(np.arctan2(d[0],-d[2])/(2*np.pi)+.5)*W-.5;y=(.5-e/np.pi)*H-.5; sg=.60+.55*b; w=1/max(np.cos(e),.12); rx,ry=int(np.ceil(3*sg*w)),int(np.ceil(3*sg))
        X=np.arange(int(x)-rx,int(x)+rx+2);Y=np.arange(max(int(y)-ry,0),min(int(y)+ry+2,H))
        if not len(Y): continue
        g=np.exp(-((((X-x)/w)**2)[None,:]+((Y-y)**2)[:,None])/(2*sg*sg)); img[np.ix_(Y,X%W)]+=(bright*b*g)[...,None]*((cool if t<.75 else warm)*ss(0,.16,np.float32(e)))
def moon(img,az,e,rad,col,halo,hcol):
    c=dot(at(az,e)); a=np.degrees(np.arccos(np.clip(c,-1,1))); img+= (halo*(np.exp(-(a/rad/1.6)**1.1)*.55+np.exp(-a/16)*.16))[...,None]*hexc(hcol)
    u=at(az,e); rr=np.cross([0,1,0],u); rr/=np.linalg.norm(rr); up=np.cross(u,rr); X,Y=dot(rr)/np.sin(np.radians(rad)),dot(up)/np.sin(np.radians(rad)); m=(a<rad*1.2)
    sea=np.zeros_like(a); sea[m]=fbm(X[m]*2.1+4,Y[m]*2.1+9,np.zeros(m.sum()),6,31); disc=1-ss(rad-.06,rad+.06,a); lum=(.66+.34*(1-ss(.44,.64,sea)))*(1-.22*np.clip(a/rad,0,1)**2)
    img[:]=mix(img,(hexc(col)*lum[...,None]),disc)
def milky(img,band,amt,col,seed):
    c=dot(band); w=np.exp(-(c/.20)**2); n=fbm(DX*3+c*2,DY*3,DZ*3,6,seed); d=fbm(DX*6,DY*6,DZ*6,5,seed+20); img+= (amt*w*np.clip(n-.25,0,1)*(1-.8*np.exp(-(c/.06)**2)*ss(.4,.65,d)))[...,None]*hexc(col)
def ridgeline():
    im=vgrad([(-90,'#05060f'),(-2,'#0a0c1c'),(0,'#b0705f'),(2.5,'#8a5168'),(7,'#523a68'),(15,'#2b2a57'),(32,'#151a3c'),(60,'#0b0f28'),(90,'#070a1d')])*np.array([.62,.62,.66],np.float32)
    band=at(70,38); milky(im,band,.030,'#8f8fd0',5); stars(im,9000,3,band,.95,.10); moon(im,28,24,2.5,'#efe3cf',.085,'#b7a3c0')
    tone=['#6d4a66','#57416b','#423866','#302f5a','#222748','#171c39','#0f132b','#090c1e']
    B=[4.2,4.2,3.6,2.4,.4,-2.8,-8.0,-17];A=[5.5,6.4,7.6,7.6,6.4,6,7,9];F=[1.6,2.1,2.4,3.0,3.4,4.0,4.2,4.6]
    fog=hexc('#5b4a78')
    for i,c in enumerate(tone):
        h=np.radians(B[i]+A[i]*(ridged(11+i*5,F[i],8,.50+.010*i)-.28)*1.9)
        if i>=4: k=[0,0,0,0,210,150,105,70][i]; h=h+np.radians([0,0,0,0,.18,.42,.85,1.5][i])*np.abs(2*noise(np.sin(lon)*k,np.zeros(W)+i,np.cos(lon)*k,40+i)-1)**.8
        dd=h[None,:]-EL; w=np.radians([6,6.5,7,7,6,7,12,30][i]); deep=np.clip(dd/w,0,1); drift=.55+.8*(fbm(DX*5,EL*16+i,DZ*5,4,300+i)-.3)
        body=mix(hexc(c)*.66,fog*[.95,.85,.74,.60,.46,.32,.17,.03][i],deep**1.25*np.clip(drift,0,1.1)); rim=np.exp(-(dd/.0030)**2)*np.exp(-((LON-np.radians(28))/1.0)**2)*[.05,.05,.045,.04,.03,.022,.014,.006][i]
        im=mix(im,body+rim[...,None]*hexc('#e6c9b6'),ss(-.0007,.0007,dd))
    return mix(im,hexc('#05060f'),ss(np.radians(24),np.radians(48),-EL+0*LON)*.8)
def lake():
    im=vgrad([(-90,'#01040a'),(0,'#15363f'),(3,'#103039'),(12,'#0a1f2e'),(35,'#071324'),(70,'#050c1b'),(90,'#040918')])
    band=at(-60,30); milky(im,band,.022,'#86a8c8',8); stars(im,11000,9,band,.95,.03)
    L=LON; 
    for k,(az,sp,base,tall,amp,sd) in enumerate([(-8,1.15,10,34,.30,2),(34,.95,15,30,.20,3),(-62,.8,12,26,.17,4)]):
        wob=.34*(fbm(np.sin(L)*1.5,EL*.5+0*L,np.cos(L)*1.5,4,50+sd)-.5)+.07*np.sin(L*5+EL*5+sd); l=L+wob
        prof=np.exp(-((l-np.radians(az))/sp)**2); foot=np.radians(base)+np.radians(8)*(fbm(np.sin(l)*1.9,0*l,np.cos(l)*1.9,4,60+sd)-.5)*2; t=(EL-foot)/np.radians(tall)
        ray=.30+.70*noise(np.sin(l)*34,EL*1.2,np.cos(l)*34,70+sd)*(.45+.9*noise(np.sin(l)*110,EL*1.6,np.cos(l)*110,80+sd))*1.25; fold=.35+.9*ss(.35,.75,noise(np.sin(l)*4.6,0*l+sd,np.cos(l)*4.6,90+sd))
        v=ss(-.05,.07,t)*np.exp(-np.clip(t,0,None)*2.3); I=(amp*prof*ray*fold*v); im+=I[...,None]*mix(mix(hexc('#baf5cf'),hexc('#2fc79a'),ss(0,.18,t)),hexc('#6a49bd'),ss(.25,.95,t))
    # far shore: hills, then pines with a straight waterline
    for i,(c,b,a,f) in enumerate([('#0f2a33',1.1,4.4,2.0),('#08191f',.5,2.6,3.4)]): h=np.radians(b+a*np.clip(ridged(60+i*7,f,7,.5)-.2,0,1)); im=mix(im,hexc(c)*.75,ss(-.0006,.0006,h[None,:]-EL))
    g=np.arange(W)*2*np.pi/W; tree=np.zeros(W); r=np.random.default_rng(5); dens=ss(.36,.62,noise(np.sin(lon)*3.1,0*lon,np.cos(lon)*3.1,71))
    for _ in range(1500):
        x=r.integers(0,W); s=r.uniform(.25,1)**1.6; hh=np.radians(.5+3.0*s)*dens[x]; w=int(W*hh*.17/(2*np.pi))+1; k=np.arange(-w,w+1); jag=.82+.18*np.abs(np.sin(k*1.9+x)); p=(x+k)%W; tree[p]=np.maximum(tree[p],hh*(1-np.abs(k)/(w+.5))**.8*jag)
    tree=tree+np.radians(.28)*(.4+noise(np.sin(lon)*90,0*lon,np.cos(lon)*90,77)); im=mix(im,hexc('#020709'),ss(-.0006,.0006,tree[None,:]-EL))
    # water: the sky mirrored, rippled, darker toward the feet
    hz=H//2; dist=1/np.maximum(np.tan(-el[hz:]),.012)[:,None]; px,pz=np.sin(LON)*dist,np.cos(LON)*dist; rip=(fbm(px*1.6,0*px,pz*5.2,4,95)-.5)*np.clip(.030*(1.5/dist)**.35,0,.05)+(noise(px*.35,0*px,pz*1.5,99)-.5)*.018
    ys=np.clip(H-1-np.arange(hz,H)[:,None]+rip*H/np.pi,0,hz-1).astype(int); xs=(np.arange(W)[None,:]+(fbm(px*2,0*px+3,pz*2,3,97)-.5)*14).astype(int)%W
    fr=(.09+.84*(1-np.sin(np.abs(el[hz:])))**2.6)[:,None]; w=im[ys,xs]*fr[...,None]+hexc('#03090d')*(1-fr)[...,None]*.7; fog=np.exp(-np.degrees(-el[hz:])/1.3)[:,None]; im[hz:]=mix(w,hexc('#1f4a50')*.45,fog*.5)
    im[:hz]=mix(im[:hz],hexc('#1f4a50')*.45,np.exp(-np.degrees(el[:hz])/1.0)[:,None]*.5+0*LON); return im
def clouds():
    im=vgrad([(-90,'#03090f'),(-1,'#22404a'),(0,'#3f6069'),(2,'#2f525f'),(8,'#1b3a4c'),(20,'#0f2438'),(45,'#081528'),(90,'#050d1c')]); band=at(-100,25); milky(im,band,.022,'#9fb3c9',15); stars(im,9000,21,band,.95,.06)
    moon(im,-24,21,3.2,'#f3efe2',.15,'#a9c3cc'); r=np.random.default_rng(12)
    Mv=at(-24,21); moon_x=np.radians(-24); azm=np.abs(np.angle(np.exp(1j*(LON-moon_x)))); und=mix(hexc('#1d3441'),hexc('#5d7a82'),np.exp(-(azm/.8)**2)*.7+0*EL)*.55; im=mix(im,und,ss(np.radians(.05),np.radians(-.25),EL+0*LON))
    tex=fbm(DX*22,DY*30,DZ*22,5,500); tex2=fbm(DX*60,DY*80,DZ*60,4,520); wob=(tex-.5)*.95+(tex2-.5)*.42
    for i in range(72):                                   # rows of cloud, far to near
        t=i/71; dep=.10+68*t**1.9; rad=.42+8.2*t**1.25; n=int(560*(1-t)**1.2+60); sw=fbm(np.sin(lon)*(3.4-2.2*t),0*lon+i*.83,np.cos(lon)*(3.4-2.2*t),4,540)
        cl=[]
        for _ in range(n):
            x=r.uniform(-np.pi,np.pi); k=sw[int((x/(2*np.pi)+.5)*W)%W]; lift=ss(.40,.72,np.float32(k))
            for p in range(2+int(5*lift)): cl.append((x+r.normal()*np.radians(rad)*.7/np.cos(np.radians(dep)), -dep+rad*(1.25*lift*r.random()-.35), rad*r.uniform(.28,.72)*(.6+.6*lift)))
        cl.sort(key=lambda c:-c[1])
        for x,e,q in cl:
            e0=np.radians(e); q0=np.radians(q); ce=max(np.cos(e0),.15); rx=int(q0/ce*W/(2*np.pi)*1.35)+2; ry=int(q0*H/np.pi*1.35)+2; cx=int((x/(2*np.pi)+.5)*W); cy=int((.5-e0/np.pi)*H); Y=np.arange(max(cy-ry,0),min(cy+ry+1,H)); 
            if not len(Y) or cy-ry>H*.95: continue
            X=np.arange(cx-rx,cx+rx+1); Xi=X%W; ix=np.ix_(Y,Xi); u=((X-cx)*2*np.pi/W*ce/q0)[None,:]; v=((cy-Y)*np.pi/H/q0)[:,None]; w=wob[ix]; d2=np.sqrt(u*u+v*v)-w*.42; al=(1-ss(.62,1.04,d2))*(1-ss(-.1,-1.0,v)*1.0)*.97
            if al.max()<.01: continue
            az=np.abs(np.angle(np.exp(1j*(lon[Xi]-moon_x))))[None,:]; ml=np.exp(-(az/.8)**2); nz=np.sqrt(np.clip(1-u*u-v*v,0,1)); sx=np.sign(np.angle(np.exp(1j*(moon_x-x)))); dirx=min(abs(np.angle(np.exp(1j*(moon_x-x)))),1.2)/1.2*sx
            L=np.clip(.50*v+.42*u*dirx+.16*nz+.16+w*.55,0,1); far=(1-t)**2.2; dark=hexc('#1a3441')*(.46+.34*far); lite=mix(hexc('#3e5f6d')*.80,hexc('#a9b9b4')*.92,ml+0*u); c=mix(dark,lite,np.clip(L*(.75+.55*ml),0,1)); c=c+(np.clip(L-.50,0,1)*ml*.50*(1-.4*t))[...,None]*hexc('#f0eddc'); c=mix(c,np.broadcast_to(hexc('#4c6c74')*.50,c.shape),.62*far+.0*u); c=c*(1-.30*t)
            im[ix]=im[ix]*(1-al[...,None])+c*al[...,None]
    return mix(im,hexc('#070f17'),ss(np.radians(48),np.radians(74),-EL+0*LON)*.92)
def giant():
    im=vgrad([(-90,'#0a0506'),(0,'#8a4a38'),(2,'#6f3b36'),(7,'#4a2a32'),(16,'#2a1c2b'),(35,'#141522'),(60,'#0b1119'),(90,'#080d14')])*np.float32(.60); band=at(120,30); milky(im,band,.016,'#b09a90',25); stars(im,8000,33,band,.9,.06)
    C,R=at(-16,17),21.5; sun=np.array([.72,.50,.48]); sun/=np.linalg.norm(sun); u=C; rr=np.cross([0,1,0],u);rr/=np.linalg.norm(rr);up=np.cross(u,rr); front=dot(u)>.2; s=np.tan(np.radians(R)); X=np.where(front,dot(rr)/np.maximum(dot(u),.2)/s,9);Y=np.where(front,dot(up)/np.maximum(dot(u),.2)/s,9)
    X=-X; tilt=np.radians(-19); U,V=X*np.cos(tilt)-Y*np.sin(tilt),X*np.sin(tilt)+Y*np.cos(tilt); r2=X*X+Y*Y; Zs=np.sqrt(np.clip(1-r2,0,1)); light=np.clip(-X*.0+U*.62+V*.34+Zs*.50+.05,0,1)
    lat=V*.955-Zs*.296; m=r2<1.02; w=np.zeros_like(lat); w[m]=fbm(U[m]*2.4,lat[m]*7,Zs[m]*2.4,6,170)-.5; q=lat+w*.055; bands=.5+.30*np.sin(q*19+1.3)+.17*np.sin(q*43+2)+.10*np.sin(q*91); storm=np.exp(-(((U-.28)/.17)**2+((lat+.33)/.062)**2)); bands=bands+storm*(.5+.4*np.sin(14*np.hypot((U-.28)/.17,(lat+.33)/.062)+w*9))
    col=mix(mix(hexc('#5e2f2b'),hexc('#b98563'),np.clip(bands*1.15,0,1)),hexc('#e4cba3'),np.clip(bands-.62,0,1)*1.1)
    # ring plane: ellipse in (U,V)
    def ring(Ux,Vx): 
        k=np.hypot(Ux,Vx/.296); den=np.clip(ss(1.30,1.36,k)*(1-ss(2.16,2.24,k))*(1-.92*ss(1.80,1.82,k)*(1-ss(1.87,1.89,k)))*(.42+.58*noise(k*46,0*k,0*k,180))*(.62+.5*noise(k*13,0*k+2,0*k,181)),0,1); return k,den
    k,den=ring(U,V); sh_k,sh=ring(U-.22*Zs,V-.30+.20*Zs); col=col*(light**.85*.50)[...,None]*(1-.62*sh*ss(0,.25,light))[...,None]; limb=ss(0,.35,Zs); col=col*(.45+.55*limb)[...,None]+hexc('#3a2430')*(.16+.22*(1-limb))[...,None]+((1-limb)*light*.10)[...,None]*hexc('#d99a78')
    back=V>0; pshadow=1-.93*(ss(-.04,.04,1.0-np.hypot(V/.296*.55-.0,U+.0))*0+ (np.hypot(U+.55,V*1.0+.12)<.80)*(U<0)*back*0)
    rc=hexc('#cdb294')*.30; im=mix(im,np.broadcast_to(rc,im.shape),den*back*.80); im=mix(im,col,(1-ss(.994,1.004,np.sqrt(r2)))); im=mix(im,np.broadcast_to(rc*1.05,im.shape),den*(~back)*.82)
    glow=np.exp(-np.clip(np.sqrt(r2)-1,0,9)*3.2)*(r2>1)*front; im+=(glow*.016)[...,None]*hexc('#d0987a')
    moonv=at(22,31); a=np.degrees(np.arccos(np.clip(dot(moonv),-1,1))); ph=np.clip(dot(at(40,40))-dot(moonv)*.93,0,None); im=mix(im,hexc('#cdbfb0')*(.02+np.clip((dot(np.cross([0,1,0],moonv))*-1+.0)/np.sin(np.radians(1.1)),0,1)*.45)[...,None],1-ss(1.06,1.14,a))
    for i,(c,b,amp,f) in enumerate([('#6a3a36',1.0,1.6,2.0),('#54302f',.4,2.0,2.5),('#43262a',-.6,2.6,2.1),('#341d22',-2.6,3.6,1.8),('#26151b',-6.4,5.2,1.5),('#180d13',-14,8,1.2)]):
        n=fbm(np.sin(lon)*f,0*lon+i*5.3,np.cos(lon)*f,3,190+i,.42); top=np.radians(b+amp*2.2*(n-.42)); sl=np.radians([1.2,1.6,2.4,4,7,16][i]); dd=top[None,:]-EL
        m=fbm(np.sin(lon)*f*1.7+2,0*lon+i,np.cos(lon)*f*1.7,3,210+i); cut=np.radians([.5,.9,1.5,2.6,5,11][i])*(.25+1.9*m)[None,:]; face=1-ss(-.22,.22,(dd-cut*(1+.35*(fbm(DX*f*3,EL*30,DZ*f*3,3,220+i)-.5)))/sl)
        rip=.5+.5*np.sin(dd/np.radians([.11,.14,.2,.3,.5,1.0][i])*2*np.pi+7*fbm(DX*f*4,EL*14,DZ*f*4,3,230+i)); lit=hexc(c)*.95+hexc('#c4734c')*[.05,.042,.034,.024,.014,.006][i]; body=mix(hexc(c)*.34,lit,face*(.62+.38*np.exp(-np.clip(dd,0,9)/sl)))*(1-.15*rip*ss(0,.5,dd/sl))[...,None]; body=body+(np.exp(-(dd/(sl*.06+.0006))**2)*[.05,.045,.04,.03,.018,.008][i])[...,None]*hexc('#e0a37c'); hz=[.55,.40,.26,.14,.06,0][i]; body=mix(body,np.broadcast_to(hexc('#8a4a38')*.42,body.shape),hz); im=mix(im,body,ss(-.0007-.0004*i,.0007+.0004*i,dd))
    return mix(im,hexc('#0b0608'),ss(np.radians(28),np.radians(55),-EL+0*LON)*.8)
def terrace(img_dir,col,edge):
    dx,dy,dz=img_dir; t=1.65/np.maximum(-dy,1e-3); x,z=dx*t,dz*t; r=np.hypot(x,z); a=np.arctan2(x,-z); foot=np.clip(.0012*t/np.maximum(-dy,.05),.002,.2)
    cov=(dy<0)*(1-ss(3.0-foot,3.0+foot,r)); seg=np.array([1,8,16,28]); stone=np.full(r.shape,.5); line=np.zeros_like(r)
    ring=np.clip(np.floor(r/.75),0,3).astype(int); nseg=seg[ring]; cell=np.floor((a/(2*np.pi)+.5+.5*(ring%2)/np.maximum(nseg,1))*nseg); stone=hsh(cell.astype(np.int64),ring,ring*0+3,7); gr=fbm(x*9,0*x,z*9,4,230)
    for R in(.75,1.5,2.25): line=np.maximum(line,1-ss(.006+foot*.4,.011+foot*1.2,np.abs(r-R)))
    f=(a/(2*np.pi)+.5+.5*(ring%2)/np.maximum(nseg,1))*nseg; da=np.abs(f-np.round(f))/np.maximum(nseg,1)*2*np.pi*r; line=np.maximum(line,(ring>0)*(1-ss(.006+foot*.4,.011+foot*1.2,da)))
    rim=np.exp(-((r-2.94)/.045)**2); c=hexc(col)[None,None]*(.62+.28*stone+.30*(gr-.5))[...,None]; c=c*(1-.62*line)[...,None]+(rim*.5)[...,None]*hexc(edge)*.4; return c*(1-.45*ss(1.2,3,r))[...,None],cov
S={'ridgeline':(ridgeline,'#2a2a4a','#c79a8c'),'lake':(lake,'#12262b','#5fc4a0'),'clouds':(clouds,'#1c303a','#b9c8c6'),'giant':(giant,'#2c1a1e','#c98a62')}
def srgb(l): l=np.clip(l,0,1); return np.where(l<=.0031308,12.92*l,1.055*l**(1/2.4)-.055)
def view(pan,yaw,pitch,w,h,fov,tc=None,SS=2):
    f=np.tan(np.radians(fov/2)); x,y=np.meshgrid((np.arange(w*SS)+.5)/(w*SS)*2-1,1-(np.arange(h*SS)+.5)/(h*SS)*2); d=np.stack([x*f,y*f*h/w,-np.ones_like(x)],-1); d/=np.linalg.norm(d,axis=-1,keepdims=True); a,b=np.radians(pitch),np.radians(yaw); c,s=np.cos,np.sin
    d=d@(np.array([[c(b),0,-s(b)],[0,1,0],[s(b),0,c(b)]])@np.array([[1,0,0],[0,c(a),-s(a)],[0,s(a),c(a)]])).T; u=(np.arctan2(d[...,0],-d[...,2])/(2*np.pi)+.5)*W-.5; v=np.clip((.5-np.arcsin(np.clip(d[...,1],-1,1))/np.pi)*H-.5,0,H-1.001); i,j=np.floor(u).astype(int),np.floor(v).astype(int); p,q=(u-i)[...,None],(v-j)[...,None]
    L=(pan[j,i%W]*(1-p)+pan[j,(i+1)%W]*p)*(1-q)+(pan[j+1,i%W]*(1-p)+pan[j+1,(i+1)%W]*p)*q
    if tc: cc,cov=terrace((d[...,0],d[...,1],d[...,2]),*tc); L=mix(L,cc,cov)
    L=L.reshape(h,SS,w,SS,3).mean((1,3)); n=np.random.default_rng(1).random(L.shape[:2])[...,None]-.5; return Image.fromarray((srgb(L)*255+.5+n).clip(0,255).astype('uint8'))
if __name__=='__main__':
    for n in(sys.argv[1:] or S):
        fn,c,e=S[n]; pan=np.clip(fn(),0,1).astype(np.float32); Image.fromarray((srgb(pan)*255+.5+(np.random.default_rng(3).random(pan.shape[:2])[...,None]-.5)).clip(0,255).astype('uint8')).save(f'{n}.jpg',quality=99,subsampling=0,optimize=True)
        print(n,'mean',round(float(np.mean(srgb(pan))),3),flush=True)
