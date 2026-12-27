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
: >"$T/game.exe"; chmod +x "$T/game.exe"; run launch.sh "$T/game.exe"; is_code 6 "a Windows program"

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
file_has "$T/fake-out" "XRT_COMPOSITOR_SCALE_PERCENTAGE=(unset)" "no setting of ours"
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
echo "Display 1 (built-in), vendor 0x0610, model 0xA066, 27.9 cm x 17.5 cm"
echo "Display 5 (external), vendor 0x4DD9, model 0x1234, 10 cm x 10 cm"
echo "Display 6 (external), vendor 0x10AC, model 0x1234, 60 cm x 34 cm, main screen"
EOF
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
run launch.sh --headset --display-id 5 "$fake" exit 0; is_code 0 "headset"
file_has "$T/fake-out" "SIMULATED_ENABLE=0" "headset"; file_has "$T/fake-out" "XRT_MACOS_WINDOWED=0" "headset"
file_has "$T/fake-out" "XRT_MACOS_DISPLAY_ID=5" "headset"; file_has "$T/fake-out" "XRT_MACOS_FLAT=1" "headset"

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
done_testing
