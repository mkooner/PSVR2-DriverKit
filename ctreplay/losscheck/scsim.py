import subprocess,os,sys
from concurrent.futures import ThreadPoolExecutor as T
S='/tmp/claude-1000/s/737856447256/scratchpad/samcause/'; N=['slow, under 0.5 m/s','0.5-1.25 m/s','1.25-2 m/s','2-3.6 m/s','over 3.6 m/s','rapid direction change','10-20 cm','20-30 cm','1-6 LEDs facing','behind/over shoulder','both moving over 1 m/s','within 1 s of a loss']
def run(a):
    v,d,x,dr,seed,secs,m=a; o=subprocess.run(['nice','-n','10',S+v,str(R),x,'0',str(seed)],env={**os.environ,'SIM_VIS_TRACE':f'{S}vis-{d}.txt','SIM_SHIFT_BASE':'1','SIM_EV_DELAY_S':'1','SIM_EV_FOR_S':str(secs),'SIM_TRACKER':'1','SIM_DRIFT_PPM':dr,'SIM_MISS_RATE':m},capture_output=True,text=True).stdout
    return [tuple(map(int,l.split()[2:])) for l in o.splitlines() if l.startswith('TAG')]
R=int(sys.argv[1]); secs=int(sys.argv[2]); seeds=range(1,int(sys.argv[3])+1); m=sys.argv[4]; V=sys.argv[5].split(','); res={}
with T(int(os.environ.get('J','16'))) as ex:
    for v in V:
        per=[]
        for s in seeds:
            r=list(ex.map(run,[(v,d,x,dr,s,secs,m) for d in ('20261213-203924','20261213-215431','20261213-220450') for x in ('290','68') for dr in ('-10','0','-20')])); per.append([[sum(q[b][i] for q in r) for i in range(3)] for b in range(12)])
        res[v]=per
print(f'{"scenario":24s} {"simulated":>10s}  '+'   '.join(f'{v[3:]:>26s}' for v in V)); print(' '*37+'   '.join('LEDs dark  blackouts/min  ' for v in V))
for b,n in enumerate(N):
    o=[]
    for v in V:
        t=[sum(p[b][i] for p in res[v]) for i in range(3)]; f=[100*p[b][1]/max(p[b][0],1) for p in res[v]]; o.append(f'{100*t[1]/max(t[0],1):5.2f}% (+-{(max(f)-min(f))/2:.2f}) {t[2]/max(t[0]/3600,1e-9):5.2f}')
    print(f'{n:24s} {t[0]/3600:6.0f} min  '+'    '.join(o))
