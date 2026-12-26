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

while (<STDIN>) {
	s/\Q$home\E(?![\w.-])/~/g if $home ne '';
	s{(/Users/)(?!Shared\b)[^/\s"':,;)\]]+}{$1\[name]}g;
	s{(\\/Users\\/)(?!Shared\b)[^\\/\s"':,;)\]]+}{$1\[name]}g;
	s{(/var/folders/)[^/\s]+/[^/\s"']+}{$1\[temporary]}g;
	s{[\w.%+-]+\@[\w-]+(?:\.[\w-]+)+}{[email]}g;

	# Serial numbers: after the word "serial", with a sign between or as a word with a digit in it.
	s{(psvr2-calibration-).+?(\.bin)}{$1\[serial number]$2}g;
	s{(serial[\w ]{0,20}["']?\s*[:=]\s*["'<(]*)[^\s"'<>(),;]+}{$1\[serial number]}gi;
	s{(\bserial(?:[ _]?(?:number|no\.?))?\s+["']?)(?=[\w-]*\d)[\w-]{4,}}{$1\[serial number]}gi;

	s{\b(?:[0-9a-f]{2}[:-]){5}[0-9a-f]{2}\b}{[address]}gi;
	s{\b[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}\b}{[id]}gi;
	# Whole words only, or a user called "max" would spoil every "maximum".
	s{(?<![A-Za-z0-9])(?:$words)(?:'s)?(?![A-Za-z0-9])}{[name]}gi if $words ne '';
	print;
}
