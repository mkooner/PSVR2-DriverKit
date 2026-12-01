#!/usr/bin/env bash
# Runs a command at the lowest priority on 4 cores, and ends it the moment VR starts.
VR='vrserver|vrmonitor|vrcompositor|monado-service|wayvr|wwhd'
pgrep -x "$VR" >/dev/null && { echo "VR is running: not started."; exit 99; }
setsid nice -n 19 ionice -c3 taskset -c 0-3 "$@" & p=$!
while kill -0 $p 2>/dev/null; do
	pgrep -x "$VR" >/dev/null && { kill -TERM -- -$p; echo "VR was started: ended."; wait $p; exit 98; }
	sleep 0.5
done
wait $p
