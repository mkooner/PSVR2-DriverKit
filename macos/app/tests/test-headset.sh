#!/bin/bash
# headset.sh, with recorded answers of ioreg
. "$(dirname "$0")/lib.sh"

IOREG_STATE=absent; run headset.sh; is_code 1 "absent"; says "not connected" "absent"
IOREG_STATE=port; run headset.sh; is_code 2 "on the port only"; says "no power" "on the port only"
IOREG_STATE=usb; run headset.sh; is_code 0 "on USB"; says "connected and on" "on USB"
run headset.sh --details; is_code 0 "details"; says "Port-USB-C@1" "details"; says_not "FAKESERIAL" "no serial number"
IOREG_STATE=othersony; run headset.sh; is_code 1 "another Sony device isn't the headset"
IOREG_STATE=noports; run headset.sh; is_code 3 "ports can't be read"; says "can't tell" "ports can't be read"
IOREG_STATE=broken; run headset.sh; is_code 3 "ioreg fails"
run headset.sh --nonsense; is_code 64 "unknown option"
done_testing
