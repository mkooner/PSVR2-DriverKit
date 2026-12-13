import io,contextlib
with contextlib.redirect_stdout(io.StringIO()):
    import hold2 as h
from hold2 import *
print('mean/median/p90 cm at',H)
W=[('now',coast(.15))]+[(f'coast {t} lever {l}',coast(t,l)) for t in(0,.03,.05) for l in(0,.05,.1,.15)]
for nm,sel in [('all',lambda c,h:True),('turned >40',lambda c,h:turn(c,h)>40),('turned <=40',lambda c,h:turn(c,h)<=40),('speed >.3',lambda c,h:vel(c)>.3)]:
    print('--',nm)
    for w,f in W: ev(w,f,sel)
