#!/usr/bin/perl
# Print a C, C++, Objective-C or shader file (stdin) as Linux and Windows compile it:
# every macro that exists only on macOS counts as undefined, and the branches that
# then can't be compiled are left out. check-gating.sh compares the result for the
# old and the new version of a file.
#
# Left out as well, because they change nothing that is compiled: blank lines, and
# comments on #if/#elif/#else/#endif lines. Those lines are printed in one spelling
# ("#ifdef A" as "#if defined(A)"). All other text, comments included, stays as it is.
#
# Exit codes: 0 done; 3 the text can't be decided, with "line N: reason" on stderr.
# Anything else is a fault of this script. It never guesses.
use strict; use warnings;

# XRT_GRAPHICS_BUFFER_HANDLE_IS_METAL_TEXTURE is made by !3110 in xrt_handles.h, inside a
# macOS branch only; XRT_MACOS_METAL_HANDLES is set only by the macOS-only test CMake
# (auxiliary/os/tests_macos). These are not taken on trust: a #define of any of these that
# Linux or Windows would see is refused.
my $mac = qr/(?:XRT_OS_OSX|__APPLE__|VK_USE_PLATFORM_METAL_EXT|XRT_GRAPHICS_BUFFER_HANDLE_IS_METAL_TEXTURE|XRT_MACOS_METAL_HANDLES)/;

my $line = 1;    # line on which the current logical line starts
sub undecided { print STDERR "line $line: $_[0]\n"; close STDOUT; exit 3 }

binmode STDIN; binmode STDOUT;
my $src = do { local $/; <STDIN> };
$src = '' unless defined $src;
$src =~ s/^\xEF\xBB\xBF//;
undecided('NUL byte, not a text file?') if $src =~ /\0/;
my $crlf = ($src =~ s/\r\n/\n/g) || 0;
undecided('carriage return in the middle of a line') if $src =~ /\r/;
print $crlf == ($src =~ tr/\n//) ? "[CRLF line endings]\n" : "[mixed line endings, $crlf CRLF]\n" if $crlf;
$src .= "\n" if length $src && $src !~ /\n\z/;

# --- Expressions. A node is [kind, ...]; a constant is ['n', value]. Only expressions that
# name a macOS macro are parsed; the text of all others is kept.
my @tok;
sub peek { @tok ? $tok[0] : '' }
sub want { my ($t) = @_; undecided("expected '$t' in the expression, found '" . peek() . "'") if peek() ne $t; shift @tok }

sub primary {
	my $t = @tok ? shift @tok : undecided('the expression ends too early');
	if ($t eq '(') { my $e = or_expr(); want(')'); return $e }
	if ($t eq '!') { my $e = primary(); return $e->[0] eq 'n' ? ['n', $e->[1] ? 0 : 1] : ['!', $e] }
	if ($t eq 'defined') {
		my $paren = peek() eq '(' ? shift @tok : '';
		my $id = @tok ? shift @tok : '';
		undecided("defined without a name") unless $id =~ /^[A-Za-z_]\w*\z/;
		want(')') if $paren;
		return $id =~ /^$mac\z/ ? ['n', 0] : ['t', "defined($id)"];
	}
	if ($t =~ /^[A-Za-z_]/) {
		if (peek() ne '(') { return $t =~ /^$mac\z/ ? ['n', 0] : ['t', $t] }
		undecided("$t(...) is used with a macOS macro") if $t =~ /^$mac\z/;
		my ($depth, $text) = (0, $t);
		do {
			my $a = @tok ? shift @tok : undecided("no closing parenthesis after $t(");
			undecided("macOS macro inside $t(...)") if $a =~ /^$mac\z/;
			$depth += $a eq '(' ? 1 : $a eq ')' ? -1 : 0;
			$text .= $a;
		} while $depth;
		return ['t', $text, $t eq '__has_include' ? () : $t];
	}
	return ['n', $1 + 0] if $t =~ /^(0|[1-9]\d{0,8})[uUlL]*\z/;
	return ['t', $t] if $t =~ /^(?:\d|')/;
	undecided("'$t' in an expression with a macOS macro");
}
sub compare {
	my $l = primary();
	while (peek() =~ /^(?:==|!=|<=?|>=?)\z/) {
		my $op = shift @tok; my $r = primary();
		if ($l->[0] eq 'n' && $r->[0] eq 'n') {
			my ($a, $b) = ($l->[1], $r->[1]);
			$l = ['n', ($op eq '==' ? $a == $b : $op eq '!=' ? $a != $b : $op eq '<' ? $a < $b
				: $op eq '<=' ? $a <= $b : $op eq '>' ? $a > $b : $a >= $b) ? 1 : 0];
		} elsif ($l->[0] eq 't' && $r->[0] eq 't') { $l = ['t', "$l->[1] $op $r->[1]", call_in($l), call_in($r)] }
		elsif ($l->[0] =~ /^[nt]\z/ && $r->[0] =~ /^[nt]\z/) { $l = ['t', "$l->[1] $op $r->[1]", call_in($l), call_in($r)] }
		else { undecided("'$op' on a combined expression with a macOS macro") }
	}
	return $l;
}
# Function-like macros in a node. "0 && CALL(x)" is still an error for a compiler that
# doesn't know CALL (gcc before 14 and __has_feature), so such a part can't be dropped.
sub call_in {
	my ($e) = @_;
	return () if $e->[0] eq 'n';
	return @$e[2 .. $#$e] if $e->[0] eq 't';
	return map { call_in($_) } @$e[1 .. $#$e];
}
sub combine {
	my ($op, $stop, $l, $r) = @_;    # $stop: the value that decides the whole expression
	for ([$l, $r], [$r, $l]) {
		my ($c, $other) = @$_;
		next unless $c->[0] eq 'n';
		return $other->[0] eq 'n' ? ['n', $other->[1] ? 1 : 0] : $other if !$c->[1] != !$stop;
		my @c = call_in($other);
		undecided("$c[0](...) beside a macOS macro: a compiler that doesn't know it stops here; nest the two in separate #if lines") if @c;
		return ['n', $stop];
	}
	return [$op, map { $_->[0] eq $op ? @$_[1 .. $#$_] : $_ } $l, $r];
}
sub and_expr { my $l = compare(); while (peek() eq '&&') { shift @tok; $l = combine('&&', 0, $l, compare()) } $l }
sub or_expr { my $l = and_expr(); while (peek() eq '||') { shift @tok; $l = combine('||', 1, $l, and_expr()) } $l }
sub text {
	my ($e) = @_;
	return $e->[1] if $e->[0] =~ /^[nt]\z/;
	return '!' . ($e->[1][0] eq 't' && $e->[1][1] !~ / / ? text($e->[1]) : '(' . text($e->[1]) . ')') if $e->[0] eq '!';
	return join " $e->[0] ", map { $_->[0] =~ /^(?:&&|\|\|)\z/ ? '(' . text($_) . ')' : text($_) } @$e[1 .. $#$e];
}

# The value of a condition for Linux and Windows: 0, 1, or the text that is left of it.
# 0 and 1 are only returned when a macOS macro decides, so "#if 0" stays visible.
sub condition {
	my ($kind, $c) = @_;
	if ($kind =~ /^ifn?def\z/) {
		$c =~ /^([A-Za-z_]\w*)\z/ or undecided("#$kind needs one name, found '$c'");
		return $kind eq 'ifdef' ? 0 : 1 if $c =~ /^$mac\z/;
		return $kind eq 'ifdef' ? "defined($c)" : "!defined($c)";
	}
	my @all = $c =~ /\G\s*(<[\w.\/+-]+>|"[^"]*"|'[^']*'|\.?\d[\w.]*|[A-Za-z_]\w*|&&|\|\||[=!<>]=|<<|>>|\S)/g;
	if (!grep { /^$mac\z/ } @all) {
		undecided("a macOS macro in '$c'") if $c =~ /\b$mac\b/;
		# One spelling, so that "#ifdef A" equals what is left of "#if defined(A) || defined(XRT_OS_OSX)".
		my $s = $c;
		$s =~ s/\bdefined\s*\(\s*(\w+)\s*\)/defined($1)/g; $s =~ s/\bdefined\s+(\w+)/defined($1)/g;
		$s =~ s/\s*(&&|\|\|)\s*/ $1 /g; $s =~ s/!\s+/!/g; $s =~ s/\s+/ /g;
		return "$s ";    # the space keeps "#if 0" apart from a decided 0
	}
	@tok = @all;
	my $e = or_expr();
	undecided("'$tok[0]' in an expression with a macOS macro") if @tok;
	return $e->[0] eq 'n' ? ($e->[1] ? 1 : 0) : text($e) . ' ';
}

# --- Conditional blocks. decided: a branch is certainly taken, the rest is dead.
# opened: an #if was printed for this block. live: the current branch may be compiled.
my @open;
sub live { !@open || $open[-1]{live} }
sub emit { my ($d, $c) = @_; $c =~ s/ +\z//; print $c eq '' ? "#$d\n" : "#$d $c\n" }

sub branch {
	my ($f, $r) = @_;
	if ($r eq '0') { $f->{live} = 0; return }
	$f->{live} = 1;
	if ($r eq '1') { $f->{decided} = 1; emit('else', '') if $f->{opened} }
	else { emit($f->{opened} ? 'elif' : 'if', $r); $f->{opened} = 1 }
}
sub directive {
	my ($kind, $c) = @_;
	if ($kind =~ /^if/) {
		my $f = { parent => live(), live => 0, decided => 0, opened => 0, else => 0, line => $line };
		branch($f, condition($kind, $c)) if $f->{parent};
		push @open, $f;
		return;
	}
	my $f = $open[-1] or undecided("#$kind without #if");
	if ($kind eq 'endif') { emit('endif', '') if $f->{opened}; pop @open; return }
	undecided("#$kind after #else") if $f->{else};
	$f->{else} = 1 if $kind eq 'else';
	return unless $f->{parent};
	undecided("#$kind: compilers before C23 skip this line and compile what follows") if $kind =~ /^elifn?def/;
	if ($f->{decided}) { $f->{live} = 0; return }
	branch($f, $kind eq 'else' ? 1 : condition('elif', $c));
}

# --- Logical lines: joined at backslashes, comments over several lines included.
# $raw is the text as written, $clean the text without comments and joins.
my $J = qr/(?:\\\n)*+/;
pos($src) = 0;
while (pos($src) < length $src) {
	my ($raw, $clean, $end) = ('', '', 0);
	my $first = pos $src;
	while (!$end) {
		undecided('the file ends inside a line') if pos($src) >= length $src;
		if ($src =~ /\G\n/gc) { $raw .= "\n"; $end = 1 }
		elsif ($src =~ /\G[^\S\n]+/gc) { $raw .= $&; $clean .= ' ' }
		elsif ($src =~ /\G\\\n/gc) { $raw .= $& }
		elsif ($src =~ m{\G/$J/(?:\\\n|[^\n])*+}gc) {
			$raw .= $&; $clean .= ' ';
			undecided('spaces after a backslash: gcc joins the lines, Visual C++ does not') if $& =~ /\\\s+\z/;
		}
		elsif ($src =~ m{\G/$J\*.*?\*$J/}gcs) {
			my $c = $&; $clean .= ' ';
			$c =~ s/\n\s*\n/\n/g;    # blank lines
			$raw .= $c;
		}
		elsif ($src =~ m{\G/$J\*}gc) { undecided('comment without an end') }
		elsif ($src =~ /\G(?:u8|[uUL])?R"([^()\\\s]{0,16})\(.*?\)\1"/gcs) { $raw .= $&; $clean .= '""' }
		elsif ($src =~ /\G(?:u8|[uUL])?R"/gc) { undecided('raw string that can not be read') }
		elsif ($src =~ /\G\.?\d(?:$J(?:[eEpP][+-]|'\w|[\w.]))*+/gc
			|| $src =~ /\G[A-Za-z_](?:$J\w)*+/gc
			|| $src =~ /\G"(?>\\\n|\\$J[^\n]|[^"\\\n])*+"/gc
			|| $src =~ /\G'(?>\\\n|\\$J[^\n]|[^'\\\n])*+'/gc) { my $t = $&; $raw .= $t; $t =~ s/\\\n//g; $clean .= $t }
		elsif ($src =~ /\G["'](?:\\\n|[^\n])*+/gc) {
			my $t = $&; $raw .= $t; $t =~ s/\\\n//g; $clean .= $t;
			undecided('quote without an end, before a comment sign') if $t =~ m{/\*};
			undecided('spaces after a backslash: gcc joins the lines, Visual C++ does not') if $t =~ /\\\s+\z/;
		}
		elsif ($src =~ /\G\\[^\S\n]+(?=\n)/gc) { undecided('spaces after a backslash: gcc joins the lines, Visual C++ does not') }
		else { $src =~ /\G./gcs; $raw .= $&; $clean .= $& }
	}
	undecided('digraph or trigraph') if $clean =~ /^\s*(?:%:|\?\?=)/ || $raw =~ m{\?\?/\n};
	if ($clean =~ /^\s*#\s*(ifdef|ifndef|if|elifdef|elifndef|elif|else|endif)\b\s*(.*?)\s*\z/s) {
		my ($kind, $c) = ($1, $2);
		undecided('comment sign inside <...>') if $raw =~ m{<[\w./+-]*/[*/][^>\n]*>};
		directive($kind, $c);
	} elsif (live() && $raw =~ /\S/) {
		undecided("$1 of a macOS macro that Linux or Windows would see")
			if $clean =~ /^\s*#\s*(define|undef|cmakedefine\w*)\s+$mac\b/;
		undecided('comment sign inside <...>') if $clean =~ /^\s*#\s*(?:include|import)/ && $raw =~ m{<[\w./+-]*/\*};
		print $raw;
	}
	$line += substr($src, $first, pos($src) - $first) =~ tr/\n//;
}
if (@open) { $line = $open[-1]{line}; undecided('#if without #endif') }
close STDOUT or die "can't write: $!\n";
