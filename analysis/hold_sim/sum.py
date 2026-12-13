import sys,re,collections
T=collections.OrderedDict(); names=sys.argv[1:]
for l in sys.stdin:
    b,c,r=l.rstrip().split('|',2)
    m=re.search(r'mean (\S+) .*p90 (\S+) .*over0.3 (\S+)% over1 (\S+)% never (\d+)',r)
    if m: v=f"{float(m[1]):.2f}/{m[2]}/{m[3]}%"+(f" never{m[5]}" if m[5]!='0' else '')
    else: v=re.search(r'tracked (\S+%) \(worst run (\S+%)',r); v=f"{v[1]} w{v[2]}" if v else ''
    k=c.replace('SIM_OUTAGE_','').replace('SIM_',''); T.setdefault(k,{}).setdefault(b,[]).append(v)
print('%-44s'%'mean/p90/over 0.3 s',*['%-20s'%n for n in names])
for k,d in T.items():
    for i in range(max(map(len,d.values()))): print('%-44s'%k,*['%-20s'%(sorted(d.get(n,[]),reverse=True)[i:i+1] or [''])[0] for n in names])
