#!/bin/bash
# launch.sh, status.sh, stop.sh and settings.sh, with small stand-in programs
. "$(dirname "$0")/lib.sh"
fake="$T/my apps/fake app"
fake_app "$fake"
state="$home/Library/Application Support/PSVR2-DriverKit"
run_dir() { echo "$state/$(cat "$state/last")"; }
gone() { ! kill -0 "$1" 2>/dev/null; }
alive() { kill -0 "$1" 2>/dev/null; }

# Nothing there yet
run status.sh; is_code 1 "nothing running"; says "nothing is running" "nothing running"; says "isn't built" "status names the missing build"
run stop.sh; is_code 0 "stop with nothing running"; says "Nothing to stop" "stop with nothing running"
run launch.sh "$fake" key; is_code 3 "no build"; says "macos/app/build.sh" "no build"
check "no build: the program wasn't started" [ ! -e "$T/fake-out" ]
have_build
echo "XRT_MACOS_METAL_HANDLES:BOOL=OFF" >"$build/CMakeCache.txt"
run launch.sh "$fake" key; is_code 3 "a build that can't show a picture"
have_build
run launch.sh; is_code 64 "no program"
run launch.sh "$T/not there"; is_code 6 "a program that isn't there"
: >"$T/plain.txt"; run launch.sh "$T/plain.txt"; is_code 6 "a file that isn't a program"
: >"$T/game.exe"; chmod +x "$T/game.exe"; run launch.sh "$T/game.exe"; is_code 6 "a Windows program without monado-service"; says "Start Monado OpenXR first" "a Windows program without monado-service"

# A Windows program goes through monado-service with macos/pcvr.sh, here a stand-in; stop.sh asks it to close, then ends Wine
cat >"$repo/macos/service.sh" <<'EOF'
echo "running, pid 5"
EOF
cat >"$repo/macos/pcvr.sh" <<'EOF'
printf '%s' "$1" >>"$HOME/pcvr"; shift; printf ' [%s]' "$@" >>"$HOME/pcvr"; echo " in $PWD" >>"$HOME/pcvr"
case $(tail -n 1 "$HOME/pcvr") in run*) while [ ! -e "$HOME/closed" ]; do sleep 0.1; done ;; close*) touch "$HOME/closed" ;; esac
EOF
chmod -x "$T/game.exe"
run launch.sh --headset --display-id 3 "$T/game.exe" "two words"; is_code 0 "a Windows program"; says "monado-service has" "a Windows program"
run status.sh; is_code 0 "a Windows program"; says "game.exe is running" "a Windows program"
run stop.sh; is_code 0 "stop a Windows program"; says "code 0" "it closed by itself"
file_has "$home/pcvr" "run [$T/game.exe] [two words] in $T" "started in its own folder, arguments unchanged"
check "asked to close, then Wine ended" [ "$(cut -d' ' -f1 "$home/pcvr" | tr '\n' ' ')" = "ready run close quit " ]
rm "$home/pcvr" "$home/closed"
run launch.sh --graphics vulkan --xrizer "$T/game.exe"; is_code 0 "a Windows program with Xrizer"; run stop.sh
file_has "$home/pcvr" "run [--graphics] [vulkan] [--xrizer] [$T/game.exe] in $T" "Xrizer is passed on"
# A Mac program, which may open Windows games: it gets the settings for Xrizer, only with --xrizer
printf '#!/bin/bash\necho "override=${VR_OVERRIDE:-none} path=${WINEPATH:-none}"\n' >"$T/opens games"; chmod +x "$T/opens games"
printf '#!/bin/bash\n[ "$1" = xrizer-for-launchers ] && [ ! -e "$HOME/no-xrizer" ] || exit 2\necho "/a folder/xrizer"\n' >"$repo/macos/pcvr.sh"
run launch.sh --xrizer "$T/opens games"; is_code 0 "a Mac program with Xrizer"
file_has "$(ls -t "$home"/Library/Logs/PSVR2-DriverKit/launch-* | head -n 1)" 'override=Z:\a folder\xrizer path=Z:\a folder\xrizer' "Xrizer for a Mac program"
sleep 1; run launch.sh "$T/opens games"; is_code 0 "a Mac program without Xrizer"
file_has "$(ls -t "$home"/Library/Logs/PSVR2-DriverKit/launch-* | head -n 1)" 'override=none path=none' "no Xrizer unless asked"
touch "$home/no-xrizer"; run launch.sh --xrizer "$T/opens games"; is_code 6 "Xrizer isn't there"; says "Xrizer isn't ready" "Xrizer isn't there"
# Alloy: its VR games get the settings that lead to our driver; any other Mac program doesn't
alloy="$T/Alloy.app"; mkdir -p "$alloy/Contents/MacOS"
printf '#!/bin/bash\necho "hook=${CX_APPLEGPTK_LIBD3DSHARED_PATH:-none} parts=${PSVR2_LAUNCHER_PARTS:-none} runtime=$XR_RUNTIME_JSON native=${MWXR_NATIVE_RUNTIME_JSON:-none}"\n' >"$alloy/Contents/MacOS/Alloy"; chmod +x "$alloy/Contents/MacOS/Alloy"
printf '#!/bin/bash\n[ "$1" = for-launchers ] && [ ! -e "$HOME/no-tools" ] || { echo "DXMT is not here" >&2; exit 2; }\necho "/a folder/for"\n' >"$repo/macos/pcvr.sh"
bundle() { plutil -create xml1 "$alloy/Contents/Info.plist"; plutil -insert CFBundleExecutable -string Alloy "$alloy/Contents/Info.plist"; plutil -insert CFBundleIdentifier -string "$1" "$alloy/Contents/Info.plist"; }
newest_log() { ls -t "$home"/Library/Logs/PSVR2-DriverKit/launch-* | head -n 1; }
sleep 1; bundle in.co.flake.Alloy; run launch.sh "$alloy"; is_code 0 "Alloy"
file_has "$(newest_log)" 'hook=/a folder/for/libpcvr_launcher_hook.dylib parts=/a folder/for runtime=Z:\a folder\for\wineopenxr64.json native=/a folder/for/driver/openxr_monado.json' "the settings for Alloy's games"
touch "$home/no-tools"; sleep 1; run launch.sh "$alloy"; is_code 0 "Alloy opens without the tools too"; says "don't reach the headset" "Alloy without the tools"
file_has "$(newest_log)" "hook=none parts=none runtime=$build/openxr_monado-dev.json native=none" "Alloy without the tools"
rm "$home/no-tools"; sleep 1; bundle org.example.other; run launch.sh "$alloy"; is_code 0 "another Mac app"
file_has "$(newest_log)" "hook=none parts=none runtime=$build/openxr_monado-dev.json native=none" "another Mac app gets no hook"
rm "$repo/macos/service.sh" "$repo/macos/pcvr.sh" "$home/pcvr"

# Start, arguments unchanged, status, starting twice, stop
args=(key "two words" "" '$HOME `date` "quoted" '"it's" '*' 'back\slash' --help -- '--build-dir' 'é;&|')
extra_env=(XR_RUNTIME_JSON=/something/else XRT_MACOS_DISPLAY_ID=7)
run launch.sh --simulated "$fake" "${args[@]}"; is_code 0 "start"; says "Started" "start"
extra_env=()
for a in "${args[@]}"; do file_has "$T/fake-out" "arg[$a]" "argument"; done
check "as many arguments as given" [ "$(grep -c '^arg\[' "$T/fake-out")" = "${#args[@]}" ]
file_has "$T/fake-out" "XR_RUNTIME_JSON=$build/openxr_monado-dev.json" "our runtime"
file_has "$T/fake-out" "SIMULATED_ENABLE=1" "simulated"
file_has "$T/fake-out" "XRT_MACOS_WINDOWED=1" "in a window"
file_has "$T/fake-out" "XRT_MACOS_DISPLAY_ID=(unset)" "in a window"
file_has "$T/fake-out" "XRT_COMPOSITOR_SCALE_PERCENTAGE=100" "no setting of ours"
first=$(cat "$(run_dir)/pid")
run status.sh; is_code 0 "running"; says "$fake" "running"; says "process $first" "running"; says "simulated" "running"
run launch.sh "$fake" key; is_code 4 "started twice"; says "already running" "started twice"
check "the first one still runs" alive "$first"
run build.sh; is_code 3 "no build while it runs (packages come first)"
have_packages; run build.sh; is_code 4 "no build while it runs"
run stop.sh; is_code 0 "stop"; says "code 0" "it ended by itself, on the key press"
check "it is gone" gone "$first"
run status.sh; is_code 1 "stopped"; says "code 0" "stopped"
check "the program's words are in the log" grep -q "fake app: key" "$home/Library/Logs/PSVR2-DriverKit"/launch-*.log
run stop.sh; is_code 0 "stop again"

# Through a link, to a script and to the folder
run launch.sh "$fake" term
ln -s "$app/status.sh" "$T/link status"; ln -s "$app" "$T/link app"
rc=0; out=$(env -i HOME="$home" PATH=/usr/bin:/bin "$T/link status" 2>&1) || rc=$?; is_code 0 "script by a link"; says "$fake" "script by a link"
rc=0; out=$(env -i HOME="$home" PATH=/usr/bin:/bin "$T/link app/stop.sh" --wait 1 2>&1) || rc=$?; is_code 0 "folder by a link"; says "Stopped" "folder by a link"
rc=0; out=$(env -i HOME="$home" PATH=/usr/bin:/bin "$T/link status" --help 2>&1) || rc=$?; is_code 0 "help by a link"; says "Exit codes" "help by a link"

# Two at the same moment: one wins
(run launch.sh "$fake" term; echo "$rc" >"$T/a") & (run launch.sh "$fake" term; echo "$rc" >"$T/b") & wait
check "two at the same moment: one starts, one is told" [ "$(sort "$T/a" "$T/b" | tr '\n' ' ')" = "0 4 " ]

# Ends when asked with a signal
run stop.sh --wait 1; is_code 0 "stop with a signal"; says "code 143" "stop with a signal"

# Doesn't want to end
run launch.sh "$fake" stubborn; is_code 0 "stubborn"
p=$(cat "$(run_dir)/pid")
run stop.sh --wait 1; is_code 1 "stubborn: not stopped"; says "--force" "stubborn: says what to do"
check "never by force without being asked" alive "$p"
run stop.sh --wait 1 --force; is_code 0 "stubborn: by force"
check "stubborn is gone" gone "$p"

# Ends by itself
run launch.sh "$fake" exit 0; is_code 0 "ends at once, well"; says "already ended" "ends at once, well"
run launch.sh "$fake" exit 9; is_code 5 "ends at once, badly"; says "code 9" "ends at once, badly"; says "fake app: exit" "shows the log"
printf '#!/bin/bash\necho "  head: PS VR2 HMD (AB12CD34EF), view count: 2"\nexit 9\n' >"$T/tells a number"; chmod +x "$T/tells a number"
mkdir -p "$home/in home"; cp "$T/tells a number" "$home/in home/app"; run launch.sh "$home/in home/app"
check "no name of the home folder in the log's first lines" grep -qxF "== program: ~/in home/app" "$(ls -t "$home/Library/Logs/PSVR2-DriverKit"/launch-*.log | head -1)"
run launch.sh "$T/tells a number"; is_code 5 "a serial number in the log"; says "PS VR2 HMD" "a serial number in the log"; says_not "AB12CD34EF" "a serial number in the log"
run status.sh; is_code 1 "after it ended"; says "code 9" "after it ended"

# A process number that another program has now
sleep 60 & other=$!; disown; started+=("$other")
run launch.sh "$fake" term
r=$(run_dir); p=$(cat "$r/pid"); kill -9 "$p"; for _ in 1 2 3 4 5 6 7 8 9 10; do [ -e "$r/exit" ] && break; sleep 0.1; done
rm -f "$r/exit"
run status.sh; is_code 1 "stale number"; says "ended without" "stale number"
run stop.sh; is_code 0 "stale number: nothing to stop"
echo "$other" >"$r/pid"; echo "$other" >"$r/pid2" # the number is reused, and the record still agrees with itself
run status.sh; is_code 1 "reused number"; says "another program" "reused number"
run stop.sh --force --wait 1; is_code 0 "reused number"
check "reused number: the other program lives" alive "$other"
TZ=UTC LC_ALL=C ps -o lstart= -p "$other" | awk '{$1=$1; print}' >"$r/start" # even with the same start time
run stop.sh --force --wait 1
check "same start time, other path: it lives" alive "$other"
TZ=UTC LC_ALL=C ps -o comm= -p "$other" >"$r/path"; echo "Thu Jan 1 00:00:00 1970" >"$r/start"
run stop.sh --force --wait 1
check "same path, other start time: it lives" alive "$other"
echo "../../x" >"$state/last"; run status.sh; is_code 1 "a damaged note"
printf 'run-1-1' >"$state/last"; run stop.sh; is_code 0 "a note of a folder that's gone"
extra_env=(run=/something/else state=running)
run status.sh; is_code 1 "a note of a folder that's gone"; says_not "Log:" "no log of a folder that's gone"
rm "$state/last"; run status.sh; is_code 1 "no note"; says_not "Log:" "no log without a note"
extra_env=()

# A record that was edited wrongly: the process number is kept twice, and the two copies must agree
run launch.sh "$fake" term
r=$(run_dir); p=$(cat "$r/pid")
echo "$$" >"$r/pid" # one copy is changed; the record no longer agrees with itself
run status.sh; is_code 1 "an edited record"; says "can't be certain" "an edited record"
run stop.sh --wait 1; is_code 1 "an edited record: nothing is ended"; says "can't be certain" "an edited record: nothing is ended"
check "an edited record: the program was left alone" alive "$p"
for n in "" 0 nonsense; do # a copy that can't be a process number
	echo "$n" >"$r/pid"
	run status.sh; is_code 1 "number \"$n\""; says "can't be certain" "number \"$n\""
	run launch.sh "$fake" key; is_code 4 "number \"$n\": no second one"
done
check "still left alone" alive "$p"
echo "$p" >"$r/pid"; rm "$r/pid2"
run status.sh; is_code 0 "no second copy: that isn't a wrong one"
echo "$p" >"$r/pid"; echo "$p" >"$r/pid2" # put the two copies back together
run stop.sh --wait 1; is_code 0 "the record put back: it is stopped"

# A start script that turns into the program, one that starts it, an app folder, a relative path
printf '#!/bin/bash\nsleep 0.6\nexec "%s" "$@"\n' "$fake" >"$T/turns into"; chmod +x "$T/turns into"
run launch.sh "$T/turns into" key; run status.sh; is_code 0 "a script that turned into the program"
run stop.sh; is_code 0 "a script that turned into the program"; says "code 0" "a script that turned into the program"
printf '#!/bin/bash\n"%s" "$@"\necho after\n' "$fake" >"$T/starts it"; chmod +x "$T/starts it"
run launch.sh "$T/starts it" term
child=$(pgrep -P "$(cat "$(run_dir)/pid")"); started+=("$child")
run stop.sh --wait 1; is_code 0 "a script that started the program"; check "its program is gone too" gone "$child"
# Such a script goes when asked, its program doesn't: it isn't stopped until both are gone
run launch.sh "$T/starts it" stubborn
p=$(cat "$(run_dir)/pid"); child=$(pgrep -P "$p"); started+=("$child")
run stop.sh --wait 1; is_code 1 "its program doesn't end"; says_not "Stopped" "its program doesn't end"
check "the script is gone" gone "$p"; check "its program isn't" alive "$child"
run status.sh; is_code 0 "its program is left"; says "$child" "its program is left"
run launch.sh "$fake" key; is_code 4 "its program is left: no second one"
run stop.sh --wait 1 --force; is_code 0 "what is left, by force"; check "what is left is gone" gone "$child"
run status.sh; is_code 1 "all gone"

# A start script that ends at once while its program goes on
printf '#!/bin/bash\n"%s" "$@" &\nexit 0\n' "$fake" >"$T/leaves it"; chmod +x "$T/leaves it"
run launch.sh "$T/leaves it" term; is_code 0 "a script that leaves its program"; says "Started" "a script that leaves its program"
r=$(run_dir); child=$(pgrep -g "$(cat "$r/pid")"); started+=("$child")
run status.sh; is_code 0 "a script that leaves its program"; says "process $child" "a script that leaves its program"
run launch.sh "$fake" key; is_code 4 "no second one beside it"; check "its record is kept" [ "$(run_dir)" = "$r" ]
run stop.sh --wait 1; is_code 0 "a script that leaves its program"; check "that program is gone" gone "$child"

# The same, but nobody watched any more: no signal without being certain
run launch.sh "$T/leaves it" term
r=$(run_dir); child=$(pgrep -g "$(cat "$r/pid")"); started+=("$child")
kill -9 "$(cat "$r/parent")"; sleep 0.2
run status.sh; is_code 1 "not certain"; says "can't be certain" "not certain"; says "$child" "not certain"
run stop.sh --wait 1 --force; is_code 1 "not certain"; says "can't be certain" "not certain"; check "not certain: left alone" alive "$child"
run launch.sh "$fake" key; is_code 4 "not certain: no second one"; check "not certain: record kept" [ "$(run_dir)" = "$r" ]
# The script is gone, its program isn't, and one copy of the number is wrong
p=$(cat "$r/pid"); echo 99999999 >"$r/pid"
run status.sh; is_code 1 "wrong number, only a group left"; says "can't be certain" "wrong number, only a group left"
echo "$p" >"$r/pid"
# The clock was set forward by years: the Mac's start seems to be later than the program's
touch -t 200001010000 "$r/parent"
run status.sh; says "can't be certain" "the clock was set"
# Started before the Mac was: it can't be the same one, so nothing is in the way of a new start
b=$(cat "$r/boot"); touch "$r/parent"; echo "00000000-0000-0000-0000-000000000000" >"$r/boot"
run status.sh; is_code 1 "before this start of the Mac"; says "nothing is running" "before this start of the Mac"
run stop.sh --wait 1 --force; is_code 0 "before this start of the Mac"; check "before this start of the Mac: left alone" alive "$child"
echo 99999999 >"$r/pid2"; run status.sh; says "nothing is running" "before this start of the Mac, wrong number"; echo "$p" >"$r/pid2"
# The same for a record without the identifier: by the time
rm "$r/boot"; touch -t 200001010000 "$r/parent"
run status.sh; is_code 1 "before the last boot"; says "nothing is running" "before the last boot"; says_not "certain" "before the last boot"
run stop.sh --wait 1 --force; is_code 0 "before the last boot"; check "before the last boot: left alone" alive "$child"
touch "$r/parent"; echo "$b" >"$r/boot"
kill -9 "$child"; sleep 0.2
run status.sh; is_code 1 "ended after all"; says "nothing is running" "ended after all"

# The watcher is gone, the program isn't: its number, start time and path still tell
run launch.sh "$fake" term; r=$(run_dir); p=$(cat "$r/pid"); kill -9 "$(cat "$r/parent")"; sleep 0.2
run status.sh; is_code 0 "without a watcher"
run stop.sh --wait 1; is_code 0 "without a watcher"; check "without a watcher: gone" gone "$p"

# Process numbers that mean "everything" or the system
for n in 0 1 -1 01; do
	echo "$n" >"$r/pid"; run status.sh; is_code 1 "process number $n"
	run stop.sh --wait 0 --force; is_code 0 "process number $n"; says "Nothing to stop" "process number $n"
done

mkdir -p "$T/My Game.app/Contents/MacOS"; cp "$fake" "$T/My Game.app/Contents/MacOS/the game"
plutil -create xml1 "$T/My Game.app/Contents/Info.plist"; plutil -insert CFBundleExecutable -string "the game" "$T/My Game.app/Contents/Info.plist"
run launch.sh "$T/My Game.app/" exit 0; is_code 0 "an app folder"; file_has "$T/fake-out" "arg[exit]" "an app folder"
mkdir -p "$T/No Game.app"; run launch.sh "$T/No Game.app"; is_code 6 "an app folder without a program"
mv "$build" "$T/other build"; sed -i '' "s|$build|$T/other build|" "$T/other build/openxr_monado-dev.json"
run launch.sh --build-dir "$T/other build" "$fake" exit 0; is_code 0 "another build folder"
file_has "$T/fake-out" "XR_RUNTIME_JSON=$T/other build/openxr_monado-dev.json" "another build folder"
extra_env=("DRIVERKIT_BUILD_DIR=$T/other build")
run launch.sh "$fake" exit 0; is_code 0 "another build folder, by variable"
extra_env=()
sed -i '' "s|\"$T/other build/|\"|" "$T/other build/openxr_monado-dev.json" # OpenXR allows a path relative to the file
run launch.sh --build-dir "$T/other build" "$fake" exit 0; is_code 0 "the library beside the manifest"
extra_env=("DRIVERKIT_BUILD_DIR=$T/other build")

# The real headset: only when it's there, on a screen that isn't the Mac's own
cat >"$T/displays" <<'EOF'
#!/bin/bash
# The mode of screen 5 is in the file "mode"; "calls" has what was set; "refuse" is an exit code for the next set of 4000x2040.
d=$(dirname "$0"); mode=$(cat "$d/mode")
show() { echo "${1%@*} @ ${1#*@} Hz"; }
case $1 in
list)
	echo "Display 1 (built-in), vendor 0x0610, model 0xA066, 27.9 cm x 17.5 cm"; echo "  current: 2408x1506 @ 60 Hz"; echo "   * 2408x1506 @ 60 Hz"
	[ ! -e "$d/unplugged" ] || exit 0
	echo "Display 5 (external), vendor 0x4DD9, model 0x1234, 10 cm x 10 cm"; echo "  current: $(show "$mode")"; echo "  5 modes offered:"
	for m in $(cat "$d/offers"); do
		[ "$m" = "$mode" ] && echo "   * $(show "$m")" || echo "     $(show "$m") (scaled, looks like 1x1)"
	done
	[ ! -e "$d/mirrored" ] || echo "  WARNING: display 5 is mirroring another display — a mirrored headset cannot carry per-eye stereo"
	echo "Display 6 (external), vendor 0x10AC, model 0x1234, 60 cm x 34 cm, main screen"; echo "  current: 2000x1020 @ 90 Hz"; echo "   * 2000x1020 @ 90 Hz" ;;
set)
	echo "$2 $3" >>"$d/calls"
	[ ! -e "$d/unplugged" ] || exit 2
	case $3 in 4000*) if [ -e "$d/refuse" ]; then r=$(cat "$d/refuse"); [ "$r" != 7 ] || echo 1920x1080@60 >"$d/mode"; exit "$r"; fi ;; esac
	echo "$3" >"$d/mode" ;;
extend) echo "extend $2" >>"$d/calls"; rm "$d/mirrored" ;;
*) echo "$*" >>"$d/calls" ;;
esac
EOF
echo 1920x1080@50 >"$T/mode"
echo 1920x1080@50 1920x1080@60 4000x2040@89.91 4000x2040@119.88 3200x1632@90 >"$T/offers"
chmod +x "$T/displays"; rm "$T/fake-out"
extra_env+=("DRIVERKIT_DISPLAYS_TOOL=$T/displays")
run launch.sh --headset --display-id 5 "$fake" exit 0; is_code 7 "headset absent"; says "not connected" "headset absent"
IOREG_STATE=port; run launch.sh --headset --display-id 5 "$fake" exit 0; is_code 7 "headset without power"; says "no power" "headset without power"
IOREG_STATE=usb
run launch.sh --headset "$fake" exit 0; is_code 64 "headset without a screen"
run launch.sh --headset --display-id 1 "$fake" exit 0; is_code 7 "the Mac's own screen"
run launch.sh --headset --display-id 9 "$fake" exit 0; is_code 7 "a screen that isn't there"
run launch.sh --headset --display-id 6 "$fake" exit 0; is_code 7 "the screen with the menu bar"; says "main screen" "the screen with the menu bar"
check "none of these started it" [ ! -e "$T/fake-out" ]
check "nor changed a screen" [ ! -e "$T/calls" ]
run launch.sh --headset --display-id 5 "$fake" exit 0; is_code 0 "headset"
file_has "$T/fake-out" "SIMULATED_ENABLE=0" "headset"; file_has "$T/fake-out" "XRT_MACOS_WINDOWED=0" "headset"
file_has "$T/fake-out" "XRT_MACOS_DISPLAY_ID=5" "headset"; file_has "$T/fake-out" "XRT_MACOS_FLAT=0" "headset: VR unless told otherwise"

run launch.sh --display-id 5 "$fake" exit 0; is_code 64 "a screen without --headset"

# Settings
conf="$home/.config/PSVR2-DriverKit/macos.conf"
run settings.sh; is_code 0 "settings, no file"; says "$conf" "where the file goes"; check "the file isn't made" [ ! -e "$conf" ]
mkdir -p "$(dirname "$conf")"
printf '# mine\nXRT_COMPOSITOR_SCALE_PERCENTAGE=70\nXRT_LOG=$(touch %s/bad)\nPATH=/nowhere\nHAND_TRACKING=1\nPSVR2_LOG=debug' "$T" >"$conf"
run settings.sh; is_code 1 "settings with mistakes"; says "70" "settings"; says "XRT_LOG" "a wrong value is named"; says "HAND_TRACKING" "an unknown one is named"
run launch.sh "$fake" exit 0; is_code 0 "with settings"
file_has "$T/fake-out" "XRT_COMPOSITOR_SCALE_PERCENTAGE=70" "from the file"; file_has "$T/fake-out" "XRT_LOG=info" "a wrong value isn't used"
extra_env+=(XRT_COMPOSITOR_SCALE_PERCENTAGE=90)
run launch.sh "$fake" exit 0; file_has "$T/fake-out" "XRT_COMPOSITOR_SCALE_PERCENTAGE=90" "the terminal's goes first"
check "nothing in the file is run" [ ! -e "$T/bad" ]

# The headset's screen gets the size and the rate that were chosen, and its earlier mode afterwards
screen() { # <what> <mode now> <every set so far, one after another>
	check "$1: the screen is at $2, not $(cat "$T/mode")" [ "$(cat "$T/mode")" = "$2" ]
	check "$1: set was $(tr '\n' ';' <"$T/calls")" [ "$(tr '\n' ';' <"$T/calls")" = "$3" ]
	: >"$T/calls"
}
for bad in PSVR2_MACOS_PANEL_SIZE=3200x1632 XRT_MACOS_METAL_CPU_WAIT=yes; do
	echo "$bad" >"$conf"; run settings.sh; is_code 1 "$bad"; says "Not used" "$bad"
done
echo 'XRT_MACOS_FLAT=1' >"$conf"; : >"$T/calls"
printf '#!/bin/bash\necho "  head: PS VR2 HMD (X), view count: 2"\nexec "%s" "$@"\n' "$fake" >"$T/on the headset"; chmod +x "$T/on the headset" # launch.sh waits for that line
hs=(launch.sh --headset --display-id 5 "$T/on the headset")
run "${hs[@]}" term; is_code 0 "flat"; says "1920x1080@60. Its earlier mode, 1920x1080@50, comes back" "flat"; says_not "Note:" "flat"
screen "flat" 1920x1080@60 "5 1920x1080@60;"
file_has "$T/fake-out" "PSVR2_REFRESH_HZ=60" "flat"; file_has "$T/fake-out" "PSVR2_MACOS_PANEL_SIZE=(unset)" "flat"
run stop.sh --wait 1; is_code 0 "flat, stopped"; says "back in its earlier mode, 1920x1080@50" "flat, stopped"; screen "flat, stopped" 1920x1080@50 "5 1920x1080@50;"
printf 'XRT_MACOS_FLAT=1\nPSVR2_REFRESH_HZ=119.88\n' >"$conf"
run "${hs[@]}" term; says "you chose doesn't count" "flat, with choices"; run stop.sh --wait 1; : >"$T/calls"
printf 'XRT_MACOS_FLAT=0\nXRT_MACOS_METAL_CPU_WAIT=0\n' >"$conf"
usual_env=("${extra_env[@]}"); extra_env+=(PSVR2_MACOS_PANEL_SIZE=3200x1632) # from the terminal only
run settings.sh; is_code 0 "Metal"
run "${hs[@]}" term; is_code 0 "3200"; says_not "Note:" "3200"; screen "3200" 3200x1632@90 "5 3200x1632@90;"
file_has "$T/fake-out" "PSVR2_MACOS_PANEL_SIZE=3200x1632" "3200"; file_has "$T/fake-out" "PSVR2_REFRESH_HZ=90" "3200: the list's own rate"
file_has "$T/fake-out" "XRT_MACOS_METAL_CPU_WAIT=0" "Metal's setting"
run "${hs[@]}" term; is_code 4 "a second one"; screen "a second one" 3200x1632@90 ""
extra_env=("${usual_env[@]}")
# It ends by itself: nobody stops it
kill "$(cat "$(run_dir)/pid")"; for _ in $(seq 50); do [ ! -e "$(run_dir)/exit" ] || break; sleep 0.1; done
screen "ended by itself" 1920x1080@50 "5 1920x1080@50;"
printf 'XRT_MACOS_FLAT=0\nPSVR2_REFRESH_HZ=119.88\n' >"$conf"
run "${hs[@]}" exit 9; is_code 5 "fails at once"; says "back in its earlier mode" "fails at once"; screen "fails at once" 1920x1080@50 "5 4000x2040@119.88;5 1920x1080@50;"
printf '#!/nowhere\n' >"$T/no start"; chmod +x "$T/no start"
run launch.sh --headset --display-id 5 "$T/no start"; is_code 5 "can't start"; screen "can't start" 1920x1080@50 "5 4000x2040@119.88;5 1920x1080@50;"
echo 4000x2040@119.88 >"$T/mode"; run "${hs[@]}" term; run stop.sh --wait 1; screen "in that mode already" 4000x2040@119.88 ""
echo 1920x1080@50 >"$T/mode"
# 90 and 120 Hz, each to the end: the screen, the driver, and back; and on a screen that hasn't got it
offers=$(cat "$T/offers")
for rate in 89.91 119.88; do
	printf 'XRT_MACOS_FLAT=0\nPSVR2_REFRESH_HZ=%s\n' "$rate" >"$conf"
	run "${hs[@]}" term; is_code 0 "$rate"; screen "$rate" "4000x2040@$rate" "5 4000x2040@$rate;"
	file_has "$T/fake-out" "PSVR2_REFRESH_HZ=$rate" "$rate"; file_has "$T/fake-out" "PSVR2_MACOS_PANEL_SIZE=4000x2040" "$rate"
	run stop.sh --wait 1; is_code 0 "$rate, stopped"; screen "$rate, stopped" 1920x1080@50 "5 1920x1080@50;"
	echo "${offers/4000x2040@$rate /}" >"$T/offers"; rm "$T/fake-out"
	other=119.88; [ $rate = 89.91 ] || other=89.91
	run "${hs[@]}" term; is_code 0 "only $other"; says "doesn't offer 4000x2040 at $rate Hz for the headset's screen, so $other Hz is used" "only $other"
	file_has "$T/fake-out" "PSVR2_REFRESH_HZ=$other" "only $other"; run stop.sh --wait 1; screen "only $other" 1920x1080@50 "5 4000x2040@$other;5 1920x1080@50;"
	echo 1920x1080@50 1920x1080@60 >"$T/offers"; rm "$T/fake-out"
	run "${hs[@]}" term; is_code 9 "$rate not offered"; says "nothing was changed: macOS doesn't offer 4000x2040 at $rate Hz" "$rate not offered"
	screen "$rate not offered" 1920x1080@50 ""; check "$rate not offered: not started" [ ! -e "$T/fake-out" ]
	echo "$offers" >"$T/offers"
done
# Not offered, refused, or another mode than asked for
echo XRT_MACOS_FLAT=0 >"$conf"; extra_env+=(PSVR2_MACOS_PANEL_SIZE=2000x1020); rm -f "$T/fake-out"
run "${hs[@]}" term; is_code 9 "not offered"; says "doesn't offer 2000x1020 at 89.91 Hz" "not offered"; says "1920x1080 at 50, 60 Hz; 4000x2040 at 89.91, 119.88 Hz; 3200x1632 at 90 Hz." "not offered"
extra_env=("${usual_env[@]}" PSVR2_MACOS_PANEL_SIZE=3200x1632); printf 'XRT_MACOS_FLAT=0\nPSVR2_REFRESH_HZ=119.88\n' >"$conf"
run "${hs[@]}" term; is_code 9 "the size, but not at that rate"; screen "not offered" 1920x1080@50 ""
extra_env=("${usual_env[@]}"); echo 'XRT_MACOS_FLAT=0' >"$conf"
echo 5 >"$T/refuse"; run "${hs[@]}" term; is_code 9 "refused"; check "refused: it stays" [ "$(cat "$T/mode")" = 1920x1080@50 ]
echo 7 >"$T/refuse"; run "${hs[@]}" term; is_code 9 "another mode"; says "back in its earlier mode" "another mode"; check "another mode: put back" [ "$(cat "$T/mode")" = 1920x1080@50 ]
rm "$T/refuse"; check "none of these started it" [ ! -e "$T/fake-out" ]; run status.sh; is_code 1 "none of these started it"; : >"$T/calls"
# The watcher is gone: stop.sh does it, or the next start
run "${hs[@]}" term; kill -9 "$(cat "$(run_dir)/parent")"; run stop.sh --wait 1; is_code 0 "no watcher"; screen "no watcher" 1920x1080@50 "5 4000x2040@89.91;5 1920x1080@50;"
run "${hs[@]}" term; kill -9 "$(cat "$(run_dir)/parent")" "$(cat "$(run_dir)/pid")"; sleep 0.2
run launch.sh "$fake" exit 0; is_code 0 "no watcher, the next start"; screen "no watcher, the next start" 1920x1080@50 "5 4000x2040@89.91;5 1920x1080@50;"
# macOS shows the Mac's own picture on it: ended before anything else
: >"$T/mirrored"; run "${hs[@]}" term; is_code 0 "mirrored"; check "mirrored: no more" [ ! -e "$T/mirrored" ]
screen "mirrored" 4000x2040@89.91 "extend 5;5 4000x2040@89.91;"; run stop.sh --wait 1; : >"$T/calls"
# monado-service (macos/service.sh), with a stand-in for launchctl: the same for the headset's screen
cp "$real_root/macos/service.sh" "$repo/macos/"
cat >"$bin/launchctl" <<'EOF'
#!/bin/bash
f="$HOME/launchd"
case $1 in
print) [ -e "$f" ] || exit 113; [ -e "$f-dies" ] || echo "	pid = 4242" ;;
bootstrap) cp "$3" "$f" ;;
bootout) rm "$f" ;;
esac
EOF
chmod +x "$bin/launchctl"
svc="$repo/build-macos-service/src/xrt/targets/service"; mkdir -p "$svc"; printf '#!/bin/bash\n' >"$svc/monado-service"; chmod +x "$svc/monado-service"
has() { check "$2: $1" [ "$(plutil -extract "EnvironmentVariables.${1%%=*}" raw "$home/launchd" 2>/dev/null)" = "${1#*=}" ]; }
serve() { run ../service.sh start XRT_MACOS_DISPLAY_ID=5 "$@"; }
serve; is_code 0 "service"; says "4000x2040@89.91. Its earlier mode, 1920x1080@50, comes back at stop" "service"; screen "service" 4000x2040@89.91 "5 4000x2040@89.91;"
has SIMULATED_ENABLE=0 service; has PSVR2_REFRESH_HZ=89.91 service; has PSVR2_MACOS_PANEL_SIZE=4000x2040 service; has XRT_MACOS_DISPLAY_ID=5 service
run ../service.sh status; is_code 0 "service, which headset"; says "with the PS VR2" "service, which headset"
run ../service.sh stop; is_code 0 "service, stopped"; says "back in its earlier mode, 1920x1080@50" "service, stopped"; screen "service, stopped" 1920x1080@50 "5 1920x1080@50;"
serve PSVR2_REFRESH_HZ=119.88 XRT_MACOS_FLAT=0; screen "service, 120" 4000x2040@119.88 "5 4000x2040@119.88;"; has PSVR2_REFRESH_HZ=119.88 "service, 120"; run ../service.sh stop; : >"$T/calls"
serve PSVR2_MACOS_PANEL_SIZE=3200x1632; screen "service, 3200" 3200x1632@90 "5 3200x1632@90;"; has PSVR2_REFRESH_HZ=90 "service, 3200"; run ../service.sh stop; : >"$T/calls"
serve XRT_MACOS_FLAT=1; screen "service, flat" 1920x1080@60 "5 1920x1080@60;"; has XRT_MACOS_FLAT=1 "service, flat"; run ../service.sh stop; : >"$T/calls"
: >"$T/mirrored"; serve; screen "service, mirrored" 4000x2040@89.91 "extend 5;5 4000x2040@89.91;"; run ../service.sh stop; : >"$T/calls"
# It runs whatever the screen offers, and says when there will be no VR
echo 1920x1080@50 1920x1080@60 4000x2040@120 >"$T/offers"; serve PSVR2_REFRESH_HZ=89.91; is_code 0 "service, only 120"; says "so 120 Hz is used" "service, only 120"; says_not "WARNING" "service, only 120"
screen "service, only 120" 4000x2040@120 "5 4000x2040@120;"; has PSVR2_REFRESH_HZ=120 "service, only 120"; run ../service.sh stop; : >"$T/calls"
echo 1920x1080@50 1920x1080@60 >"$T/offers"; serve PSVR2_REFRESH_HZ=89.91; is_code 0 "service, not offered"; says "won't show VR: its screen stays at 1920x1080@50. macOS doesn't offer 4000x2040 at 89.91 Hz" "service, not offered"
screen "service, not offered" 1920x1080@50 ""; has PSVR2_REFRESH_HZ=50 "service, not offered"; has XRT_MACOS_DISPLAY_ID=5 "service, not offered"; run ../service.sh stop; : >"$T/calls"
echo "$offers" >"$T/offers"
echo 7 >"$T/refuse"; serve; is_code 0 "service, refused"; says "It didn't take 4000x2040@89.91" "service, refused"; check "service, refused: put back" [ "$(cat "$T/mode")" = 1920x1080@50 ]; rm "$T/refuse"; run ../service.sh stop; : >"$T/calls"
: >"$home/launchd-dies"; serve; is_code 1 "service, ends at once"; screen "service, ends at once" 1920x1080@50 "5 4000x2040@89.91;5 1920x1080@50;"; rm "$home/launchd-dies"
run ../service.sh start XRT_MACOS_DISPLAY_ID=6; is_code 7 "service, the main screen"; run ../service.sh start XRT_MACOS_DISPLAY_ID=9; is_code 7 "service, no such screen"
serve; rm "$home/launchd"; : >"$T/calls"; run ../service.sh stop; screen "service, gone with the login" 1920x1080@50 "5 1920x1080@50;"
run ../service.sh start SIMULATED_ENABLE=1 XRT_MACOS_WINDOWED=1; is_code 0 "service, simulated"; screen "service, simulated" 1920x1080@50 ""; run ../service.sh status; says "with the simulated headset" "service, simulated"; run ../service.sh stop
run ../service.sh start XRT_MACOS_WINDOWED=1; has SIMULATED_ENABLE=0 "service, the PS VR2 without its screen"; has XRT_MACOS_WINDOWED=1 "service, the PS VR2 without its screen"; run ../service.sh stop
# Unplugged while it runs
run "${hs[@]}" term; : >"$T/unplugged"; run stop.sh --wait 1; is_code 0 "unplugged"; says "isn't there any more" "unplugged"
run status.sh; says "Screen: The headset's screen isn't there" "unplugged"; rm "$T/unplugged"; echo 1920x1080@50 >"$T/mode"
rm -f "$conf"; extra_env+=(PSVR2_MACOS_PANEL_SIZE=3200x1632); : >"$T/calls"
run launch.sh "$fake" exit 0; says "does nothing with the simulated headset" "a size, simulated"; screen "simulated" 1920x1080@50 ""
done_testing
