#!/bin/bash
# collect-logs.sh and remove-personal-data.pl. All names, numbers and addresses here are made up.
. "$(dirname "$0")/lib.sh"

export PERSONAL_HOME=/Volumes/Big/jdoe PERSONAL_WORDS=$'jdoe\nJane Doe\nJane\nDoe\nJanes-MacBook\nMAC5ER1AL\nmax'
clean() { out=$(printf '%s\n' "$1" | /usr/bin/perl "$app/remove-personal-data.pl"); }
becomes() { clean "$1"; if [ "$out" = "$2" ]; then ok; else bad "cleaning \"$1\", wanted \"$2\"" "$out"; fi; }
becomes '/Volumes/Big/jdoe/x y/a.log' '~/x y/a.log'
becomes '/Users/other.one/Library' '/Users/[name]/Library'
becomes 'file:///Users/Other%20One/x' 'file:///Users/[name]/x'
becomes '"\/Users\/someone\/x"' '"\/Users\/[name]\/x"'
becomes '/Users/Shared/x' '/Users/Shared/x'
becomes '/private/var/folders/hf/abc_123/T/x' '/private/var/folders/[temporary]/T/x'
becomes 'owner JDOE, by Jane Doe.' 'owner [name], by [name].'
becomes "Jane's Mac, Janes-MacBook.local, -Users-jdoe-Code" '[name] Mac, [name].local, -Users-[name]-Code'
becomes 'maximum of max: maxwell' 'maximum of [name]: maxwell'
becomes 'write to a.b+c@mail.example.org now' 'write to [email] now'
becomes 'serial: AB12CD34, next' 'serial: [serial number], next'
becomes '"USB Serial Number" = "XY-0001"' '"USB Serial Number" = "[serial number]"'
becomes 'iSerialNumber=77 kUSBSerialNumberString = "Z9"' 'iSerialNumber=[serial number] kUSBSerialNumberString = "[serial number]"'
becomes 'headset serial number E123456789 found' 'headset serial number [serial number] found'
becomes 'serial MAC5ER1AL' 'serial [serial number]'
becomes 'id MAC5ER1AL' 'id [name]'
becomes 'read monado/psvr2-calibration-E1_23-4.bin' 'read monado/psvr2-calibration-[serial number].bin'
becomes 'controller A0:B1:c2:D3:e4:F5 connected' 'controller [address] connected'
becomes 'uuid 00000000-1111-2222-3333-444444444444' 'uuid [id]'
becomes 'serial port is open, serialized 3 views' 'serial port is open, serialized 3 views'
becomes '[13:11:42.802][Info ] swapchain Width=896 vendor 0x054C product 0x0CDE' '[13:11:42.802][Info ] swapchain Width=896 vendor 0x054C product 0x0CDE'
S='[serial number]'
becomes 'Serial No.: Q7' "Serial No.: $S"
becomes 'serial-number: QX71' "serial-number: $S"
becomes 'serial #QX71-2 found' "serial #$S found"
becomes 'the serial number is QX7123.' "the serial number is $S."
becomes 'serial [QX7123] ok' "serial [$S] ok"
becomes 'S/N: QX7123' "S/N: $S"
becomes 'SN=QX7123, ok' "SN=$S, ok"
becomes 'S/N QX7123' "S/N $S"
becomes 'pcb_id QX7123 read' "pcb_id $S read"
becomes 'pcb_id: "QX7123"' "pcb_id: \"$S\""
becomes '  iSerial                 3 QX7123' "  iSerial                 3 $S"
becomes '  iSerial                 0' '  iSerial                 0'
becomes 'serials: QX7123, QY8234 and more' "serials: $S and more"
becomes 'serial numbers QX7123, QY8234' "serial numbers $S"
becomes 'serial: QX71 2345 AB67, next' "serial: $S, next"
becomes '"serial": "QX 71 b", "x": 1' "\"serial\": \"$S\", \"x\": 1"
becomes '/dev/x/usb-Sony_PS_VR2_QX7123-if00 -> x' "/dev/x/usb-Sony_PS_VR2_$S-if00 -> x"
becomes '/Users/other name/Library' '/Users/[name]/Library'
becomes '"/Users/other name"' '"/Users/[name]"'
becomes '/Users/one and /Users/two/x' '/Users/[name] and /Users/[name]/x'
becomes '/home/name2/x, /home/name3' '/home/[name]/x, /home/[name]'
becomes 'head: PS VR2 HMD (PS VR2 HMD S/N), view count: 2' 'head: PS VR2 HMD (PS VR2 HMD S/N), view count: 2'
becomes '		head: PS VR2 HMD (QX71234), view count: 2' "		head: PS VR2 HMD ($S), view count: 2"
becomes '		eyes: PS VR2 HMD (qx 71)' "		eyes: PS VR2 HMD ($S)"
becomes 'head: Simulated HMD (Simulated HMD), view count: 2' 'head: Simulated HMD (Simulated HMD), view count: 2'
clean $'bad \xff byte jdoe'; case $out in *jdoe*) bad "a line that isn't text" "$out" ;; *) ok ;; esac

# The whole report
have_packages; have_build
logs="$home/Library/Logs/PSVR2-DriverKit"
me=$(id -un)
fake_app "$T/fake app"
IOREG_STATE=usb
run launch.sh "$T/fake app" exit 3 --mail someone@example.org "$home/secret" "/Users/$me/x"
for n in 1 2 3 4 5 6 7; do echo "old log $n of $me, headset FAKESERIAL0042, Mac MACSERIAL99" >"$logs/launch-20200101-00000$n-1.log"; done
touch -t 202001010000 "$logs"/launch-2020*
echo "build log" >"$logs/build-20200101-000000.log"
run collect-logs.sh; is_code 0 "report"
report=$(ls "$logs"/report-*.txt)
check "one report" [ -f "$report" ]
says "report-" "where it is"; says "Read it" "to be read before sending"
out=$(cat "$report")
for w in "macOS" "connected and on" "ended with code 3" "fake app: exit" "build log" "XRT_MACOS_METAL_HANDLES" "XRT_COMPOSITOR_SCALE_PERCENTAGE"; do says "$w" "report"; done
for w in "$home" "/Users/$me" "someone@example.org" FAKESERIAL MACSERIAL99 "00000000-1111"; do says_not "$w" "report"; done
check "only the newest logs" [ "$(grep -c '^old log' "$report")" = 4 ]
check "for its owner's eyes" [ "$(stat -f %Lp "$report")" = 600 ]
check "the logs themselves are as before" grep -q FAKESERIAL0042 "$logs/launch-20200101-000001-1.log"
run collect-logs.sh --output "$T/my report.txt"; is_code 0 "to another file"; check "to another file" [ -s "$T/my report.txt" ]
run collect-logs.sh --output "$T/my report.txt"; is_code 1 "never over a file"
run collect-logs.sh --output "$T/no folder/x"; is_code 1 "a folder that isn't there"
run collect-logs.sh --nonsense; is_code 64 "unknown option"
# Without Apple's command line tools, git opens a window that offers them: it isn't asked then
printf '#!/bin/bash\nexit 2\n' >"$bin/xcode-select"; printf '#!/bin/bash\n: >"%s"\n' "$T/git-was-run" >"$bin/git"; chmod +x "$bin/xcode-select" "$bin/git"
run collect-logs.sh --output "$T/no tools.txt"; is_code 0 "without the command line tools"; check "git isn't asked" [ ! -e "$T/git-was-run" ]
rm "$bin/xcode-select" "$bin/git"
rm -rf "$home/Library" "$build" "$brew/opt/ninja"; IOREG_STATE=absent
run collect-logs.sh; is_code 0 "with nothing there"; says "report-" "with nothing there"
done_testing
