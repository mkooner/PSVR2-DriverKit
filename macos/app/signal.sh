#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Says what picture signal this Mac offers the headset and sends it, for a problem report: the modes and which of them can be
# compressed (DSC), the port's limit, the lanes, and how fast the headset's USB is. VR needs 4000x2040 at 89.91 or 119.88 Hz.
# It only reads what macOS already knows; nothing is changed, and no serial numbers are printed.
#
#   macos/app/signal.sh
#
# macos/service.sh writes it to ~/Library/Logs/PSVR2-DriverKit/headset-signal.log at start and before stop, collect-logs.sh into
# the report. What the headset itself says about its input is in monado-service.log ("DisplayPort receiver").
#
# Exit codes: 0, 64 wrong option.

. "$(dirname "$(/usr/bin/readlink -f "${BASH_SOURCE[0]}")")/common.sh" || exit 1
case ${1:-} in
'') ;;
-h | --help) usage; exit 0 ;;
*) bad_usage "Unknown option: $1" ;;
esac

echo "Mac: $(sysctl -n hw.model), $(sysctl -n machdep.cpu.brand_string), macOS $(sw_vers -productVersion)"
echo "Screens that aren't built in:"
tool=$(displays_path)
if [ -x "$tool" ]; then
	"$tool" list 2>/dev/null | awk '$1 == "Display" { p = /\(external\)/; n += p } p && NF && !/^\* =/ { print "  " $0 } END { if (!n) print "  none" }'
else
	echo "  the tool that lists them isn't there"
fi

ioreg -w0 -l -p IOService -r -n dcpext 2>/dev/null | sed -nE 's/.*"MaxTotalPixelRate" = ([0-9]+).*/\1/p' | sort -un |
	awk '{ printf "Most that a port sends: %.0f million pixels a second (VR needs 890 at 89.91 Hz, 1187 at 119.88 Hz)\n", $1 / 1e6; n++ }
		END { if (!n) print "Most that a port sends: not said by macOS" }'

# The signal's modes, which can be others than those that macOS offers. Its values are dictionaries in one line.
ioreg -w0 -l -r -c IOMobileFramebuffer -d 1 2>/dev/null | /usr/bin/perl -e '
	use strict;
	my ($external, $modes, $screens, $said) = (0, "", 0, 0);
	sub value {
		my $s = shift;
		if ($$s =~ /\G\{/gc) { my %h; until ($$s =~ /\G\}/gc) { $$s =~ /\G,?"([^"]*)"=/gc or die; my $k = $1; $h{$k} = value($s) } return \%h }
		if ($$s =~ /\G\(/gc) { my @a; until ($$s =~ /\G\)/gc) { $$s =~ /\G,/gc; push @a, value($s) } return \@a }
		return $1 if $$s =~ /\G"([^"]*)"/gc or $$s =~ /\G(<[^>]*>)/gc or $$s =~ /\G([^,(){}]+)/gc;
		die;
	}
	sub show {
		return unless $external && $modes ne "";
		$screens++;
		my $all = eval { value(\$modes) };
		if (ref $all ne "ARRAY") { print "  a list that could not be read\n"; return }
		my %seen;
		for my $m (@$all) {
			my ($h, $v) = @$m{"HorizontalAttributes", "VerticalAttributes"};
			next unless ref $h && ref $v;
			my $hz = ($v->{PreciseSyncRate} || $v->{SyncRate} || 0) / 65536;
			my @colours = ref $m->{ColorModes} ? @{$m->{ColorModes}} : ();
			my $line = sprintf "  %dx%d at %.2f Hz, %.0f million pixels a second, compression: %d of %d colour types%s\n", $h->{Active}, $v->{Active}, $hz,
				$h->{Total} * $v->{Total} * $hz / 1e6, scalar(grep { $_->{SupportsDSC} } @colours), scalar(@colours),
				ref $m->{DSCRequiredColorElementIDs} && @{$m->{DSCRequiredColorElementIDs}} ? ", needed for " . @{$m->{DSCRequiredColorElementIDs}} : "";
			print $line unless $seen{$line}++;
		}
	}
	print "Signal modes of them:\n";
	while (<STDIN>) {
		if (/^\+-o /) { show(); ($external, $modes) = (0, "") }
		$external = 1 if /^\s*"external" = Yes/;
		$modes = $1 if /^\s*"TimingElements" = (.*)$/;
	}
	show();
	print "  none\n" unless $screens;'

echo "USB-C ports:"
/bin/bash "$root/macos/tools/port-state.sh" 2>/dev/null |
	grep -E '^== Port|Active transports|DisplayPortPinAssignment|LaneCount|HPDAsserted|Sink|LinkRate|LinkStatus|^Headset ' | sed 's/^ */  /'
# 1: 1.5, 2: 12, 3: 480 Mbit/s, 4: 5, 5: 10 Gbit/s
ioreg -p IOUSB -r -c IOUSBHostDevice -l -w0 2>/dev/null | awk '
	function flush() { if (v == 1356 && p == 3294) print "Headset on USB: speed " (s == "" ? "not said" : s) " (2 is 12 Mbit/s, 3 is 480 Mbit/s, 4 and more is USB 3)"; v = p = s = "" }
	/^[ |]*\+-o / { flush() }
	/"idVendor" = / { v = $NF } /"idProduct" = / { p = $NF } /"(USBSpeed|Device Speed)" = / { s = $NF }
	END { flush() }'
exit 0
