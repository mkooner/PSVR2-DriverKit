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

More:

- `partial.py $W $d N cams` writes a CT_DROP_LIST that leaves a controller N LEDs in one or two cameras for 1.5 s of every
  3 s: how much of what it could have the tracker takes, and how often it is wrong, against the whole recording's poses.
- `calibrate.py $W`: how often the best candidate is right by its margin over the next (from a build that dumps them).
- `scen.py $W .` sorts the recordings into scenarios (speed, direction change, distance, few LEDs, behind the shoulder,
  both moving, after a loss) and writes calib_sim's SIM_VIS_TRACE files; `scsim.py $W` runs the calib_sim builds in $W on them.
- `rim.py $W .`: how often LEDs show by their angle from the camera's axis, and how well placed (by angle, not on the flat
  picture, where errors at the edge read several times too large).
- `edgedrop.py $W $d A`: a CT_DROP_LIST that leaves a controller only its blobs past A deg; `edgecmp.py` compares builds.
