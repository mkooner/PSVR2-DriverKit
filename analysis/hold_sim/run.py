import subprocess,os,sys,concurrent.futures as cf,glob
S=os.path.dirname(os.path.abspath(__file__)); G=os.path.expanduser('~/Documents/Claude/Monado/psvr2-test/logs/')
rec=[S+'/record-a.csv']
REC={'a':('20261119-205843',['--head-rot',rec[0] if rec else 'X','-0.254290,0.013236,0.031568,0.966522']),'b':('20261119-211827',[])}
HIDE=[(0.3,1.7),(0.6,2.0),(1,2.5),(2,3),(4,3),(6,3)]; START=[3.0,3.9,4.8]
def go(name,rk,dev,on,off,st,extra=None,tag=''):
    st_,args=REC[rk]; out=f'{S}/out-{name}{tag}/{rk}-d{dev}-{on}-{st}'; os.makedirs(os.path.dirname(out),exist_ok=True)
    e=dict(os.environ); e.update(extra or {}); 
    if on: e.update(CT_CAP_LEDS='0',CT_CAP_DEVICE=str(dev),CT_CAP_ON_S=str(on),CT_CAP_OFF_S=str(off),CT_CAP_START_S=str(st))
    p=subprocess.run([f'{S}/replay-{name}',f'{G}dataset-{st_}',f'{G}sense-{st_}-L.csv',f'{G}sense-{st_}-R.csv',out+'.csv','--live-fusion','--imu-lag-ms','10']+args,env=e,capture_output=True,text=True)
    open(out+'.log','w').write(p.stdout+p.stderr); return out,p.returncode
if __name__=='__main__':
    name=sys.argv[1]; TAG=os.environ.get('TAG','')
    jobs=[(name,r,0,0,0,0) for r in REC]+[(name,r,d,on,off,st) for r in REC for d in(0,1) for on,off in HIDE for st in START]
    with cf.ThreadPoolExecutor(12) as ex:
        bad=[o for o,rc in ex.map(lambda j:go(*j,tag=TAG),jobs) if rc]
    modes=[m for m in sys.argv[2:]]
    for m in modes:
        x={'CT_CAP_AFTER_LEDS':m[1:],'CT_CAP_AFTER_S':'1.5'}
        if m[0]=='o': x['CT_CAP_AFTER_ONE_CAM']='1'
        with cf.ThreadPoolExecutor(12) as ex: list(ex.map(lambda j:go(*j,extra=x,tag=TAG+'-'+m),jobs[2:]))
    print(name+TAG,len(modes)+1,'sets done')
