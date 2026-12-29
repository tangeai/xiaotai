"""Independent scene sweep, from other seeds than the tuning data.
No new assumptions about device acoustics. Every case at UI maximum.
Speaker coupling at the ADC is held identical in the two builds."""
from ai_loud import room_test
from arm_echo import digest
from random import Random
import sys
assert __debug__
r=Random(20261228)
print('Independent room variations',digest,flush=True)
rows=[]
for i in range(16):
    level=r.uniform(.038,.15) * (-1 if i%4==0 else 1)
    lag=r.randrange(248,460)
    limit=r.randrange(2800,8150)
    peak=r.randrange(2050,4900)
    seed=r.randrange(1000,9900)
    rows.append(room_test(seed,lag,round(level,3),limit,peak,i%3!=0))
print('summary: pre',sum(r[5] for r in rows),'of',82*len(rows),
      'post',sum(r[6] for r in rows),'of',32*len(rows),
      'min_gain',min(r[7] for r in rows),'max_onset',max(r[8]for r in rows),
      'below_0.65',sum(r[7]<.65 for r in rows),flush=True)
if '--baseline' not in sys.argv:
    assert all(x[4]==50 and x[5]==x[6]==0 for x in rows),rows
    assert all(.70<=x[7]<=1.28 and x[8]<=140 for x in rows),rows
    print('Maximum AI playback control, loudspeaker-only and double talk passed',flush=True)
