#!/usr/bin/perl
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Takes personal data out of text, for collect-logs.sh: standard input to standard output.
#   $PERSONAL_HOME   the home folder
#   $PERSONAL_WORDS  one a line: names of the user and the Mac, serial numbers of this Mac and what is plugged in
# It works on bytes, so a line that isn't proper text is cleaned too.
use strict;
use warnings;

my $home = $ENV{PERSONAL_HOME} // '';
$home =~ s{/+$}{};
# The longest first: a full name before its parts.
my @words = sort { length $b <=> length $a } grep { length > 1 } split /\n/, $ENV{PERSONAL_WORDS} // '';
my $words = join '|', map { quotemeta } @words;


# A folder name after /Users/ or /home/: to the closing quote, or with up to three spaces if a "/" follows, or one word.
my $name = qr{(?:(?<=["']/Users/)|(?<=["']/home/))[^/"']+(?=["'/])|[^/\s"':,;)\]]+(?:\ [^/\s"':,;)\]]+){1,3}(?=/)|[^/\s"':,;)\]]+};
my $json_name = qr{[^\\/\s"':,;)\]]+(?:\ [^\\/\s"':,;)\]]+){1,3}(?=\\/)|[^\\/\s"':,;)\]]+};
# More of the same serial number, or the next one in a list: words of capitals and digits.
my $more = qr{(?:(?:\s*[,;]\s*|\ )["']?(?=[A-Z-]*[0-9])[A-Z0-9-]{2,}(?![\w.]))*};
my $sign = qr{["']?\s*[:=]\s*[<(\[\{]*["']?};
my $serial = qr{(?:(?<=")[^"]+(?=")|(?<=')[^']+(?=')|[^\s"'<>()\[\]\{\},;]+["']?$more)};

while (<STDIN>) {
	s/\Q$home\E(?![\w.-])/~/g if $home ne '';
	s{(/Users/|(?<![\w\].~-])/home/)(?!Shared\b)$name}{$1\[name]}g;
	s{(\\/Users\\/)(?!Shared\b)$json_name}{$1\[name]}g;
	s{(/var/folders/)[^/\s]+/[^/\s"']+}{$1\[temporary]}g;
	s{[\w.%+-]+\@[\w-]+(?:\.[\w-]+)+}{[email]}g;

	# Serial numbers, in the forms that are known: the driver's file, names in /dev, lsusb's list, after a word for it with a
	# sign, and after such a word alone if a digit is in it.
	s{(psvr2-calibration-).+?(\.bin)}{$1\[serial number]$2}g;
	# The driver's list of what it uses: "head: PS VR2 HMD (the serial number), view count: 2".
	s{(\bPS ?VR2\b[^()]*\()(?!PS ?VR2\b)[^()\s][^()]*(?=\))}{$1\[serial number]}g;
	s{(usb-\S*?VR2_|usb-\S+_)[^\s/]+?(?=-(?:if\d|event|video)|["'\s:]|$)}{$1\[serial number]}g;
	s{(\biSerial\s+\d+\s+)(\S.*?)\s*$}{$1\[serial number]\n};
	s{((?:serial[\w .\#/-]{0,20}|(?<![A-Za-z0-9])S/?N|pcb_id)$sign)$serial}{$1\[serial number]}gi;
	s{((?:\bserial(?:s|[ _-]?(?:numbers?|no\.?))?(?:\s+is)?|(?<![A-Za-z0-9])S/N|\bpcb_id)(?:\s+|\s*[\#\[(]\s*)["']?)(?=[\w-]*\d)[\w-]{4,}$more}{$1\[serial number]}gi;

	s{\b(?:[0-9a-f]{2}[:-]){5}[0-9a-f]{2}\b}{[address]}gi;
	s{\b[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}\b}{[id]}gi;
	# Whole words only, or a user called "max" would spoil every "maximum".
	s{(?<![A-Za-z0-9])(?:$words)(?:'s)?(?![A-Za-z0-9])}{[name]}gi if $words ne '';
	print;
}
