import sys,math,glob,re,os
from score import load,ang,HIDE,START,REC
# list wrong-lock stretches
for n in sys.argv[1:]:
    ev=[]
    for rk in REC:
        for dev in(0,1):
            R=load(f'out-base/{rk}-d0-0-0.csv.fixes',dev)
            for on,off in HIDE:
                for st in START:
                    T=load(f'out-{n}/{rk}-d{dev}-{on}-{st}.csv.fixes',dev);cur=None
                    for t in sorted(T):
                        if t not in R: continue
                        p,q=R[t][0];d=[(math.dist(p,a),ang(q,b)) for a,b in T[t]];bad=any(x>.05 or y>15 for x,y in d)
                        if bad:
                            if cur is None: cur=[t,t,0,0,0]
                            cur[1]=t;cur[2]+=1;cur[3]=max(cur[3],max(x for x,_ in d));cur[4]=max(cur[4],max(y for _,y in d))
                        elif cur: ev.append((rk,dev,on,st,cur));cur=None
                    if cur: ev.append((rk,dev,on,st,cur))
    L=[e for e in ev if e[4][1]-e[4][0]>2e8]
    print(n,'stretches',len(ev),'over 0.2s',len(L))
    for e in L: print('   ',e[:4],'len %.2fs fixes %d max %.0f cm %.0f deg'%((e[4][1]-e[4][0])/1e9,e[4][2],100*e[4][3],e[4][4]))
