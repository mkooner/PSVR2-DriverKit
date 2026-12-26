#!/bin/bash
# port-state.sh — the read-only USB-C port report used in test H-01
# (docs/macos-port/audit/hardware-12v.md, "Result of H-01").
#
# WP-05 of the macOS port. Prints, for every USB-C port:
#   - identity over USB-PD (vendor, product, first record) if any
#   - provisioned transports
#   - wires / lane count (pin configuration, DP pin assignment, MaxLaneCount)
#   - active transports
#   - hot-plug detect state (asserted, link, sinks)
#   - USB devices (is the headset 054c:0cde on the bus?)
#   - macOS accessory permission state
#
# READ-ONLY: it only reads the IORegistry with ioreg. It never writes a
# setting, never needs sudo, and never touches the port controller
# (CLAUDE.md safety rule 5). No serial numbers or personal data are
# printed (CLAUDE.md rule 7): only whitelisted keys, and USB product names.
#
# Usage: macos/tools/port-state.sh
# Exit code: 0 always (a report, not a test). 1 if ioreg itself is missing.

set -u

if ! command -v ioreg >/dev/null 2>&1; then
    echo "port-state: ioreg not found; nothing to read." >&2
    exit 1
fi

# PS VR2 over USB: vendor 0x054C = 1356, product 0x0CDE = 3294 (decimal in ioreg).
HEADSET_VID_DEC=1356
HEADSET_PID_DEC=3294

# Print the value of one key from a block of ioreg text, or the fallback.
# usage: kv BLOCK KEY FALLBACK
kv() {
    local block="$1" key="$2" fallback="$3" line value
    line=$(printf '%s\n' "$block" | grep -m1 "\"$key\" = ") || true
    if [ -n "$line" ]; then
        value=${line#*\"$key\" = }
        value=${value%\"}          # trailing quote of a string value
        value=${value#\"}          # leading quote
        printf '%s' "$value"
    else
        printf '%s' "$fallback"
    fi
}

# Format ("CC","USB2","USB3") as "CC, USB2, USB3"; () or empty as the fallback.
fmt_list() {
    local raw="$1" fallback="$2"
    if [ -z "$raw" ] || [ "$raw" = "()" ]; then
        printf '%s' "$fallback"
    else
        printf '%s' "$raw" | tr -d '()" ' | sed 's/,/, /g'
    fi
}

# Print whitelisted lines from a block that match a key pattern, cleaned of
# the ioreg "|" gutter, or the fallback when there are none. Each line ends
# with a newline.
# usage: grep_keys BLOCK 'regex on the key' 'fallback text' [extra grep -v pattern]
grep_keys() {
    local block="$1" pattern="$2" fallback="$3" exclude="${4:-}" out
    out=$(printf '%s\n' "$block" \
          | grep -iE "\"[^\"]*($pattern)[^\"]*\" *=" \
          | { if [ -n "$exclude" ]; then grep -vi "$exclude"; else cat; fi; } \
          | sed 's/^[| ]*//' | head -8) || true
    if [ -n "$out" ]; then
        printf '%s\n' "$out"
    else
        printf '%s\n' "$fallback"
    fi
}

echo "port-state: read-only USB-C port report"
echo "date: $(date '+%Y-%m-%d %H:%M:%S %z')"
echo "macOS: $(sw_vers -productVersion 2>/dev/null || echo unknown)"
echo "This script reads the IORegistry only; it changes no setting."
echo

# --- Find the USB-C port entries (AppleHPM on Apple Silicon) -----------------
# Primary class on this Mac; the class name can differ on other M-series Macs,
# so fall back to any AppleHPMInterface* class.
PORTS=$(ioreg -p IOService -w0 -r -c AppleHPMInterfaceType18 2>/dev/null \
        | sed -nE 's/^\+-o ([^ ]+).*/\1/p')
if [ -z "$PORTS" ]; then
    PORTS=$(ioreg -p IOService -w0 2>/dev/null \
            | grep -E '<class AppleHPMInterface' \
            | sed -nE 's/^[^o]*-o ([^ ]+).*/\1/p')
fi

if [ -z "$PORTS" ]; then
    echo "No AppleHPM USB-C port entries found in the IORegistry."
    echo "This report expects Apple Silicon with the AppleHPM port driver."
else
    for port in $PORTS; do
        BLOCK=$(ioreg -p IOService -r -n "$port" -l -w0 2>/dev/null)

        supported=$(fmt_list "$(kv "$BLOCK" TransportsSupported '()')" "(none)")
        provisioned=$(fmt_list "$(kv "$BLOCK" TransportsProvisioned '()')" "(none)")
        active=$(fmt_list "$(kv "$BLOCK" TransportsActive '()')" "(none)")
        unauthorized=$(fmt_list "$(kv "$BLOCK" TransportsUnauthorized '()')" "(none)")

        echo "== $port =="
        echo "  Supported transports    : $supported"
        echo "  Provisioned transports  : $provisioned"
        echo "  Active transports       : $active"
        echo "  Connection              : ConnectionActive=$(kv "$BLOCK" ConnectionActive '(absent)') ActiveCable=$(kv "$BLOCK" ActiveCable '(absent)')"

        # Identity over USB-PD: vendor/product records appear in the port
        # subtree once a device answers (H-01: vendor 0x054C, product 0x0CDE,
        # first record 0x6C60054C for the headset). Whitelisted keys only;
        # decimal vendor/product ids get a hex note for comparison with H-01.
        echo "  Identity over USB-PD    :"
        grep_keys "$BLOCK" 'Vendor|Product|UVDM|VDM' "none presented" "Update Count" \
            | awk '{
                line = $0
                if (match(line, /"(VendorID|ProductID)" = [0-9]+/)) {
                    num = substr(line, RSTART, RLENGTH)
                    sub(/.*= /, "", num)
                    printf "    %s  (= 0x%04X)\n", line, num
                } else {
                    printf "    %s\n", line
                }
            }'

        # Wires and lanes: pin configuration, DP pin assignment, lane count.
        echo "  Wiring / lanes          :"
        echo "    Pin Configuration = $(kv "$BLOCK" 'Pin Configuration' '(absent)')"
        echo "    DisplayPortPinAssignment = $(kv "$BLOCK" DisplayPortPinAssignment '(absent)')"
        grep_keys "$BLOCK" 'LaneCount' "(no lane-count key reported)" | sed 's/^/    /'

        # Hot-plug detect and DisplayPort link/sink state.
        echo "  Hot-plug detect         : HPDAsserted=$(kv "$BLOCK" HPDAsserted '(absent)')"
        grep_keys "$BLOCK" 'Sink|LinkRate|LinkStatus|ConnectionSpeed' "(no link or sink state reported)" | sed 's/^/    /'

        # macOS accessory permission state.
        echo "  Accessory permission    : UserAuthorizationStatus=$(kv "$BLOCK" UserAuthorizationStatusDescription '(absent)') AuthorizationRequired=$(kv "$BLOCK" AuthorizationRequired '(absent)')"
        echo "    TransportsUnauthorized: $unauthorized"
        grep_keys "$BLOCK" 'Pending' "(no pending-request key reported)" | sed 's/^/    /'
        echo
    done
fi

# --- USB devices --------------------------------------------------------------
# IOUSBHostDevice entries only, whitelisted keys only: product name, vendor
# id, product id. Never serial numbers or other personal data
# (CLAUDE.md rule 7).
echo "== USB devices =="
USB=$(ioreg -p IOUSB -r -c IOUSBHostDevice -l -w0 2>/dev/null | awk '
    function flush() {
        if (name != "" || vid != "") {
            printf "device: %s", (name != "" ? name : "(unnamed)")
            if (vid != "" && pid != "")
                printf "  (idVendor %d = 0x%04X, idProduct %d = 0x%04X)", vid, vid, pid, pid
            printf "\n"
        }
        name = ""; vid = ""; pid = ""
    }
    function num(key,   line) { line = $0; sub(".*\"" key "\" = ", "", line); return line + 0 }
    /^[ |]*\+-o / { flush(); next }
    /"USB Product Name" = "/ { name = $0; sub(/.*"USB Product Name" = "/, "", name); sub(/".*$/, "", name) }
    /"idVendor" = / { vid = num("idVendor") }
    /"idProduct" = / { pid = num("idProduct") }
    END { flush() }
')
if [ -n "$USB" ]; then
    printf '%s\n' "$USB"
else
    echo "(no USB devices on the bus)"
fi

HEADSET=$(ioreg -p IOUSB -r -c IOUSBHostDevice -l -w0 2>/dev/null \
          | awk -v vid="$HEADSET_VID_DEC" -v pid="$HEADSET_PID_DEC" '
    function num(key,   line) { line = $0; sub(".*\"" key "\" = ", "", line); return line + 0 }
    # Compared when a device block ends: ioreg may list either number first.
    function flush() { if (v == vid && p == pid) found = 1; v = ""; p = "" }
    /^[ |]*\+-o / { flush(); next }
    /"idVendor" = / { v = num("idVendor") }
    /"idProduct" = / { p = num("idProduct") }
    END { flush(); print found ? "present" : "absent" }
')
echo "Headset (054c:0cde) on USB: $HEADSET"
echo
echo "End of report. Nothing was changed by this script."
