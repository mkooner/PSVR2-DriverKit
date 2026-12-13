# sim.sh bin... : hidden returns, slips while hidden, random hiding
cd $(dirname $0); export PSSENSE_LOG=error SIM_TRACKER=1 SIM_ACQUIRE_S=0.05
one(){ b=$1; shift; echo "$b|$*|$(env "$@" ./$b $N 290 ${DO:-0} 7 2>/dev/null | grep -E "${PAT:-^RET}" | sed 's/^RET //')"; }
export -f one
for b in "$@"; do
 for o in "0.5 1" "1.5 1.5" "3 3" "6 6" "15 10"; do set -- $o; echo "N=1000 one $b SIM_OUTAGE_FOR=$1 SIM_OUTAGE_JITTER=$2"; echo "N=1000 one $b SIM_OUTAGE_FOR=$1 SIM_OUTAGE_JITTER=$2 SIM_AMBIENT_LEVEL=14"; done
 for sl in 800 -800 1600 -1600 4000; do echo "N=1000 one $b SIM_OUTAGE_FOR=1 SIM_OUTAGE_JITTER=4 SIM_OUTAGE_SLIP_US=$sl"; done
 echo "N=300 PAT=tracked one $b SIM_SHIFT_US=1600"; echo "N=300 PAT=tracked one $b SIM_SHIFT_BASE=1"; echo "N=300 DO=0.3 PAT=tracked one $b SIM_SHIFT_BASE=1"; echo "N=300 DO=0.3 PAT=tracked one $b SIM_SHIFT_US=1600"
done | xargs -P 10 -I{} bash -c "{}" | sort -t'|' -k2,2 -k1,1
