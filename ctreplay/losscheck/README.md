# What was in the pictures during a tracking loss

From a recording, finds where a lost controller really was in every picture of every loss (gyro rotation, exhaustive
position search, and where it came back, which the live tracker can't know), to tell "nothing to see" from "seen and not
taken".

    CT_TRACE=$W/tr-$d.txt ct_replay dataset-$d sense-$d-L.csv sense-$d-R.csv $W/tr-$d.csv   # full trace of a replay

Then, in the logs folder:

    python3 oracle.py  $W . $d    # search, writes oracle-$d.pkl
    python3 orep.py    $W         # summary over the recordings
    python3 control.py $W . $d    # the same search on tracked pictures: has to find them (93-100% with 6+ LEDs)
    python3 whydark.py $W . $d    # LEDs expected against seen: out of view, or in view and dark
    python3 blur.py    $W . $d    # LEDs seen, brightness and spot size by speed and distance
    python3 near.py    $W .       # the same by distance, close up

Needs numpy. The recordings' names are in the scripts.
