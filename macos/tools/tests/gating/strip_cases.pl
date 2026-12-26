#!/usr/bin/perl
# Cases for strip_macos.pl. Each has an old text, a new text and the expected verdict:
#   same       the stripped texts are equal: Linux and Windows see no change
#   leak       the stripped texts differ
#   undecided  the script refuses to decide (exit 3)
# Every "same" case is also given to clang's preprocessor as a second opinion, where clang is installed.
use strict; use warnings;
use File::Temp qw(tempdir);
my $strip = shift or die "usage: strip_cases.pl <strip_macos.pl>\n";
my $dir = tempdir(CLEANUP => 1);
my ($bad, $n, $clang_checked) = (0, 0, 0);
my $have_clang = system("clang --version >/dev/null 2>&1") == 0;

sub put { my ($f, $t) = @_; open my $h, '>:raw', $f or die "$f: $!"; print $h $t; close $h or die $! }
sub get { my ($f) = @_; open my $h, '<:raw', $f or die "$f: $!"; local $/; my $t = <$h>; close $h; defined $t ? $t : '' }
sub run_strip {
	my ($text, $name) = @_;
	put("$dir/$name.in", $text);
	my $rc = system("/usr/bin/perl '$strip' < '$dir/$name.in' > '$dir/$name.out' 2> '$dir/$name.err'");
	return ($rc >> 8, get("$dir/$name.out"));
}
sub preprocess {
	my ($text, $defs) = @_;
	put("$dir/pp.cpp", $text);
	my $rc = system("clang -E -P -undef -nostdinc -w $defs '$dir/pp.cpp' > '$dir/pp.out' 2> '$dir/pp.err'");
	my $out = get("$dir/pp.out"); $out =~ s{\s+}{ }g; $out =~ s{^ | $}{}g;
	return $rc == 0 ? $out : "clang failed: " . get("$dir/pp.err");
}
sub t {
	my ($name, $want, $old, $new) = @_;
	$n++;
	my ($ro, $o) = run_strip($old, 'old');
	my ($rn, $w) = run_strip($new, 'new');
	my $got = ($ro == 3 || $rn == 3) ? 'undecided' : ($ro || $rn) ? "error $ro/$rn" : $o eq $w ? 'same' : 'leak';
	my $note = '';
	if ($got eq 'same' && $have_clang) {
		$clang_checked++;
		for my $defs ('', '-DA', '-DB', '-DA -DB') {
			next if preprocess($old, $defs) eq preprocess($new, $defs);
			$note = " (clang disagrees with '$defs')"; $got = 'same, wrongly';
			last;
		}
	}
	if ($got eq $want) { print "ok    $name\n"; return }
	$bad++; print "FAIL  $name: want $want, got $got$note\n--- old\n$o--- new\n$w", get("$dir/new.err");
}

my $L = "int linux_line;\n";
my $M = "int mac_line;\n";

# --- Lines added for macOS only
t 'unchanged',                 'same', "$L#ifdef __APPLE__\n$M#endif\n", "$L#ifdef __APPLE__\n$M#endif\n";
t 'ifdef block added',         'same', $L, "#ifdef XRT_OS_OSX\n$M#endif\n$L";
t 'every counted macro',       'same', $L, join('', map { "#ifdef $_\n$M#endif\n" } qw(XRT_OS_OSX __APPLE__ VK_USE_PLATFORM_METAL_EXT XRT_GRAPHICS_BUFFER_HANDLE_IS_METAL_TEXTURE XRT_MACOS_METAL_HANDLES)) . $L;
t 'if defined()',              'same', $L, "#if defined(XRT_OS_OSX)\n$M#endif\n$L";
t 'if defined, no parens',     'same', $L, "#if defined XRT_OS_OSX\n$M#endif\n$L";
t 'if bare macro',             'same', $L, "#if __APPLE__\n$M#endif\n$L";
t 'compare bare macro',        'same', $L, "#if __APPLE__ == 1\n$M#endif\n$L";
t 'macOS line changed',        'same', "#ifdef __APPLE__\n$M#endif\n", "#ifdef __APPLE__\nint other;\n#endif\n";
t 'macOS block removed',       'same', "$L#ifdef __APPLE__\n$M#endif\n", $L;
t 'linux line in ifndef',      'same', $L, "#ifndef XRT_OS_OSX\n$L#endif\n";
t 'linux line in !defined',    'same', $L, "#if !defined(XRT_OS_OSX)\n$L#endif\n";
t 'linux line in ! defined X', 'same', $L, "#if ! defined XRT_OS_OSX\n$L#endif\n";
t 'linux line in else',        'same', $L, "#ifdef XRT_OS_OSX\n$M#else\n$L#endif\n";
t 'else after ifndef',         'same', $L, "#ifndef XRT_OS_OSX\n$L#else\n$M#endif\n";
t 'else with !(...)',          'same', $L, "#if !(defined(XRT_OS_OSX) || defined(__APPLE__))\n$L#else\n$M#endif\n";

# --- Combined expressions
t 'or added',                  'same', "#ifdef A\n$L#endif\n", "#if defined(A) || defined(XRT_OS_OSX)\n$L#endif\n";
t 'or added in front',         'same', "#ifdef A\n$L#endif\n", "#if defined XRT_OS_OSX || defined A\n$L#endif\n";
t 'or removed',                'same', "#if defined(A) || defined(XRT_OS_OSX)\n$L#endif\n", "#if defined(A)\n$L#endif\n";
t 'or in the middle',          'same', "#if defined(A) || defined(B)\n$L#endif\n", "#if defined(A) || defined(XRT_OS_OSX) || defined(B)\n$L#endif\n";
t 'and not macOS',             'same', "#ifdef A\n$L#endif\n", "#if defined(A) && !defined(XRT_OS_OSX)\n$L#endif\n";
t 'and macOS',                 'same', $L, "#if defined(A) && defined(XRT_OS_OSX)\n$M#endif\n$L";
t 'precedence: a&&!m||b',      'same', "#if defined(A) || defined(B)\n$L#endif\n", "#if defined(A) && !defined(XRT_OS_OSX) || defined(B)\n$L#endif\n";
t 'precedence: m&&a||b',       'same', "#ifdef B\n$L#endif\n", "#if defined(XRT_OS_OSX) && defined(A) || defined(B)\n$L#endif\n";
t 'precedence: m||a&&b',       'same', "#if defined(A) && defined(B)\n$L#endif\n", "#if defined(XRT_OS_OSX) || defined(A) && defined(B)\n$L#endif\n";
t 'parens kept: (a||b)&&!m',   'same', "#if defined(A) || defined(B)\n$L#endif\n", "#if (defined(A) || defined(B)) && !defined(XRT_OS_OSX)\n$L#endif\n";
t 'or with a new linux macro', 'leak', "#ifdef A\n$L#endif\n", "#if defined(A) || defined(B) || defined(XRT_OS_OSX)\n$L#endif\n";
t 'and turned into or',        'leak', "#if defined(A) && defined(B)\n$L#endif\n", "#if defined(XRT_OS_OSX) || defined(A) || defined(B)\n$L#endif\n";
t 'lost parens matter',        'leak', "#if (defined(A) || defined(B)) && C\n$L#endif\n", "#if defined(XRT_OS_OSX) || defined(A) || defined(B) && C\n$L#endif\n";
t 'inverted guard',            'leak', $L, "#ifdef XRT_OS_OSX\n$L#endif\n";
t 'guard is not macOS only',   'leak', $L, "$L#if defined(XRT_OS_OSX) || defined(A)\n$M#endif\n";
t 'XRT_OS_UNIX is not macOS',  'leak', $L, "$L#ifdef XRT_OS_UNIX\n$M#endif\n";
t 'similar name',              'leak', $L, "$L#ifdef XRT_OS_OSX_NOT\n$M#endif\n";
t 'similar name in defined()', 'leak', $L, "$L#if defined(MY__APPLE__)\n$M#endif\n";

# --- Chains and nesting
t 'elif added to chain',       'same', "#ifdef A\nint w;\n#else\n$L#endif\n", "#ifdef A\nint w;\n#elif defined(XRT_OS_OSX)\n$M#else\n$L#endif\n";
t 'macOS first in chain',      'same', "#ifdef A\nint w;\n#else\n$L#endif\n", "#ifdef XRT_OS_OSX\n$M#elif defined(A)\nint w;\n#else\n$L#endif\n";
t 'elif at the end',           'same', "#ifdef A\nint w;\n#endif\n", "#ifdef A\nint w;\n#elif defined XRT_OS_OSX\n$M#endif\n";
t 'elif !macOS equals else',   'same', "#ifdef A\nint w;\n#else\n$L#endif\n", "#ifdef A\nint w;\n#elif !defined(XRT_OS_OSX)\n$L#else\n$M#endif\n";
t 'two macOS branches',        'same', "#ifdef A\nint w;\n#else\n$L#endif\n", "#ifdef A\nint w;\n#elif defined(XRT_OS_OSX)\n$M#elif __APPLE__\n$M#else\n$L#endif\n";
t 'after a taken branch',      'same', $L, "#ifndef XRT_OS_OSX\n$L#elif defined(A)\nint never;\n#else\n$M#endif\n";
t 'else lost to macOS',        'leak', "#ifdef A\nint w;\n#else\n$L#endif\n", "#ifdef A\nint w;\n#elif defined(XRT_OS_OSX)\n$L#endif\n";
t 'elif order changed',        'leak', "#ifdef A\nint a;\n#elif defined(B)\nint b;\n#endif\n", "#ifdef B\nint b;\n#elif defined(A)\nint a;\n#endif\n";
t 'nested, macOS outside',     'same', $L, "#ifdef XRT_OS_OSX\n#ifdef A\n$M#else\nint x;\n#endif\n#if 1\n#endif\n#endif\n$L";
t 'nested, macOS inside',      'same', "#ifdef A\n$L#endif\n", "#ifdef A\n#ifdef XRT_OS_OSX\n$M#else\n$L#endif\n#endif\n";
t 'nested three deep',         'same', "#ifdef A\n#ifdef B\n$L#endif\n#endif\n", "#ifdef A\n#ifdef B\n#ifndef __APPLE__\n$L#else\n#if A\n$M#endif\n#endif\n#endif\n#endif\n";
t 'nested else is linux',      'leak', $L, "#ifndef XRT_OS_OSX\n#ifdef A\n$L#else\n$L#endif\n#endif\n";
t 'linux line after endif',    'leak', $L, "#ifdef XRT_OS_OSX\n#ifdef A\n$M#endif\n#endif\nint escaped;\n$L";

# --- Changed Linux and Windows lines
t 'line changed',              'leak', $L, "int changed;\n";
t 'line added',                'leak', $L, "$L$L";
t 'line deleted',              'leak', "$L$L", $L;
t 'lines swapped',             'leak', "int a;\nint b;\n", "int b;\nint a;\n";
t 'line reindented',           'leak', $L, "\t$L";
t 'comment changed',           'leak', "// one\n$L", "// two\n$L";
t 'change in if 0',            'leak', "#if 0\nint a;\n#endif\n", "#if 0\nint b;\n#endif\n";
t 'include added',             'leak', $L, "#include \"x.h\"\n$L";
t 'change beside macOS block', 'leak', "$L#ifdef __APPLE__\n$M#endif\n", "int changed;\n#ifdef __APPLE__\n$M#endif\n";
t 'line in macro text only',   'leak', "#define X 1\n", "#define X defined(__APPLE__)\n";
t 'blank lines only',          'same', "$L$L", "\n$L\n  \t\n$L\n";
t 'no newline at the end',     'same', $L, "int linux_line;";

# --- Spelling of directives
t 'spaces and tabs',           'same', "#ifdef A\n$L#endif\n", "  #\tif  defined ( A )||defined( XRT_OS_OSX )\n$L # endif\n";
t 'comments on directives',    'same', "#ifdef A\n$L#endif\n", "#if defined(A) /* a */ || defined(XRT_OS_OSX) // both\n$L#endif // A || XRT_OS_OSX\n";
t 'comment names macOS',       'leak', $L, "$L#ifdef A // XRT_OS_OSX\n$M#endif\n";
t 'comment before the hash',   'same', $L, "/* x */ #ifdef XRT_OS_OSX\n$M#endif\n$L";
t 'comment after the hash',    'same', $L, "#/* x */ifdef/**/XRT_OS_OSX\n$M#endif\n$L";
t 'comment over two lines',    'same', $L, "#ifdef XRT_OS_OSX /* one\ntwo */\n$M#endif\n$L";
t 'continued expression',      'same', "#ifdef A\n$L#endif\n", "#if defined(A) || \\\n    defined(XRT_OS_OSX)\n$L#endif\n";
t 'continued, linux inside',   'leak', "#ifdef A\n$L#endif\n", "#if defined(A) || defined(XRT_OS_OSX) || \\\n    defined(B)\n$L#endif\n";
t 'macro name split',          'same', $L, "#ifdef XRT_OS_\\\nOSX\n$M#endif\n$L";
t 'directive word split',      'same', $L, "#if\\\ndef XRT_OS_OSX\n$M#endif\n$L";
t 'continued line comment',    'leak', "$L$L", "$L// note \\\n$L";
t 'CRLF directives',           'same', "int a;\r\n", "#ifdef XRT_OS_OSX\r\nint m;\r\n#endif\r\nint a;\r\n";
t 'LF turned into CRLF',       'leak', "int a;\nint b;\n", "int a;\r\nint b;\r\n";

# --- Text that only looks like a directive or a comment
t 'directive in a comment',    'leak', $L, "/*\n#ifdef XRT_OS_OSX\n*/\nint escaped;\n/*\n#endif\n*/\n$L";
t 'endif in macOS comment',    'same', $L, "#ifdef XRT_OS_OSX\n/*\n#endif\n*/\n$M#endif\n$L";
t 'comment opened in string',  'leak', $L, "const char *s = \"/*\";\n$L";
t 'string hides comment, mac', 'same', $L, "#ifdef XRT_OS_OSX\nconst char *s = \"/*\";\n#endif\n$L";
t 'escaped quote',             'same', $L, "#ifdef XRT_OS_OSX\nconst char *s = \"\\\"/*\";\nchar c = '\"';\n#endif\n$L";
t 'digit separator',           'same', $L, "#ifdef XRT_OS_OSX\nint i = 1'000; /*\n#endif\n*/\n#endif\n$L";
t 'raw string',                'same', $L, "#ifdef XRT_OS_OSX\nauto s = R\"x(\n#endif \" /* )\" \n)x\";\n#endif\n$L";
t 'blank line in raw string',  'leak', "auto s = R\"(a\nb)\";\n", "auto s = R\"(a\n\nb)\";\n";
t 'blank line in comment',     'same', "/* a\n b */\n$L", "/* a\n\n b */\n$L";
t 'blank ends a macro',        'leak', "#define X a \\\n b\n", "#define X a \\\n\n b\n";
t 'hash inside a macro',       'leak', "#define X a \\\n b\n", "#define X a \\\n#ifdef XRT_OS_OSX \\\n b\n";
t 'code before the hash',      'leak', $L, "int x; /*\n*/ #ifdef XRT_OS_OSX\n$L";

# --- Must refuse to decide
t 'macOS macro in a call',     'undecided', $L, "#if CHECK(__APPLE__)\n$M#endif\n$L";
t 'macOS macro in arithmetic', 'undecided', $L, "#if __APPLE__ + B\n$M#endif\n$L";
t 'macOS macro in ternary',    'undecided', $L, "#if defined(__APPLE__) ? 1 : 0\n$M#endif\n$L";
t 'broken expression',         'undecided', $L, "#if defined(XRT_OS_OSX) ||\n$M#endif\n$L";
t 'missing paren',             'undecided', $L, "#if (defined(XRT_OS_OSX)\n$M#endif\n$L";
t 'extra words after ifdef',   'undecided', $L, "#ifdef XRT_OS_OSX || defined(A)\n$M#endif\n$L";
# gcc before 14 stops with an error on __has_feature(x), even after "0 &&".
t 'call beside macOS macro',   'undecided', $L, "#if defined(__APPLE__) && __has_feature(objc_arc)\n$M#endif\n$L";
t '__has_include is known',    'same',      $L, "#if defined(__APPLE__) && __has_include(<a/b.h>)\n$M#endif\n$L";
t 'call that stays',           'same', "#define V(a,b) 1\n#if V(2,0) && !defined(A)\n$L#endif\n", "#define V(a,b) 1\n#if V(2,0) && !defined(A) && !(defined(__APPLE__) && T)\n$L#endif\n";
# Compilers before C23 skip an unknown #elifdef and so compile its lines.
t 'elifdef',                   'undecided', $L, "#ifdef A\n$L#elifdef XRT_OS_OSX\n$M#endif\n";
t 'macOS macro defined',       'undecided', $L, "#define XRT_OS_OSX\n#ifdef XRT_OS_OSX\n$M#endif\n$L";
t 'macOS macro undefined',     'undecided', $L, "#undef __APPLE__\n$L";
t 'defined under __APPLE__',   'same', $L, "#ifdef __APPLE__\n#define XRT_OS_OSX\n#endif\n$L";
t 'missing endif',             'undecided', $L, "#ifdef XRT_OS_OSX\n$L";
t 'extra endif',               'undecided', $L, "$L#endif\n";
t 'else twice',                'undecided', $L, "#ifdef XRT_OS_OSX\n#else\n$L#else\n#endif\n";
t 'elif after else',           'undecided', $L, "#ifdef XRT_OS_OSX\n#else\n$L#elif A\n#endif\n";
t 'open comment',              'undecided', $L, "$L/* open\n";
t 'open raw string',           'undecided', $L, "${L}auto s = R\"(open\n";
t 'space after backslash',     'undecided', $L, "#ifdef XRT_OS_OSX\n// c \\ \n#endif\n#endif\n$L";
t 'stray quote and comment',   'undecided', $L, "#ifdef XRT_OS_OSX\n#error don't /* x\n#endif\n*/\n#endif\n$L";
t 'stray quote alone',         'same',      $L, "#ifdef XRT_OS_OSX\n#error don't\n#endif\n$L";
t 'lone carriage return',      'undecided', $L, "// c \r int x;\n$L";
t 'NUL byte',                  'undecided', $L, "\0$L";
t 'digraph directive',         'undecided', $L, "%:ifdef XRT_OS_OSX\n$M%:endif\n$L";
t 'trigraph directive',        'undecided', $L, "??=ifdef XRT_OS_OSX\n$M#endif\n$L";

# --- WP-13: the full macOS macro list, and the tricky inputs from the WP-13 brief
# (nested #ifdef/#elif/#else, macro names in comments and strings, #else as the macOS
# branch, and the XRT_MACOS_METAL_HANDLES shape of xrt_handles.h:239).
t 'metal handles macro guarded',   'same', $L, "#ifdef XRT_MACOS_METAL_HANDLES\n$M#endif\n$L";
t 'xrt_handles elif shape',        'same', "#ifdef XRT_OS_LINUX\nint a;\n#elif defined(XRT_OS_OSX) && defined(XRT_MACOS_METAL_HANDLES)\nint m1;\n#else\nint l;\n#endif\n", "#ifdef XRT_OS_LINUX\nint a;\n#elif defined(XRT_OS_OSX) && defined(XRT_MACOS_METAL_HANDLES)\nint m2;\n#else\nint l;\n#endif\n";
t 'nested elif macOS inner',       'same', "#ifdef A\n#ifdef B\nint b;\n#else\nint l2;\n#endif\n#else\nint l3;\n#endif\n", "#ifdef A\n#ifdef B\nint b;\n#elif defined(XRT_OS_OSX)\nint m;\n#else\nint l2;\n#endif\n#else\nint l3;\n#endif\n";
t 'nested block in ifndef else',   'same', $L, "#ifndef XRT_OS_OSX\n$L#else\n#ifdef __APPLE__\n$M#endif\n#endif\n";
t 'linux branch after macos else', 'leak', "#ifdef XRT_OS_OSX\n$M#else\nint a;\n#endif\n", "#ifdef XRT_OS_OSX\n$M#else\nint b;\n#endif\n";
t 'string names macOS macro',      'leak', $L, "${L}const char *s = \"XRT_OS_OSX\";\n";
t 'macos string names macro',      'same', "#ifdef XRT_OS_OSX\nconst char *s = \"XRT_OS_OSX\";\n#endif\n", "#ifdef XRT_OS_OSX\nconst char *s = \"__APPLE__\";\n#endif\n";
t 'define text inside string',     'leak', $L, "${L}const char *s = \"a \\\n#define XRT_OS_OSX 1 \\\nb\";\n";
t 'macos comment names macro',     'same', "#ifdef XRT_OS_OSX\n// XRT_OS_OSX handles\n$M#endif\n$L", "#ifdef XRT_OS_OSX\n// __APPLE__ handles\nint other;\n#endif\n$L";
t 'comment names macro outside',   'leak', $L, "// XRT_OS_OSX\n$L";
t 'metal handles macro defined',   'undecided', $L, "#define XRT_MACOS_METAL_HANDLES 1\n$L";
# defined(A) || defined(XRT_OS_OSX) together with an #else the Linux side really uses
t 'or-guard with else, linux changed', 'leak', "#if defined(A) || defined(XRT_OS_OSX)\nint a;\n#else\nint linux_only;\n#endif\n", "#if defined(A) || defined(XRT_OS_OSX)\nint a;\n#else\nint linux_only2;\n#endif\n";
t 'or-guard with else, macos elif added', 'same', "#if defined(A) || defined(XRT_OS_OSX)\nint a;\n#else\nint linux_only;\n#endif\n", "#if defined(A) || defined(XRT_OS_OSX)\nint a;\n#elif defined(__APPLE__)\nint m;\n#else\nint linux_only;\n#endif\n";
# directive text inside a string literal stays ordinary code
t 'ifdef text inside string',      'leak', $L, "${L}const char *s = \"#ifdef XRT_OS_OSX\";\n";
# a trailing comment that names a macOS macro on a real code line
t 'trailing comment names macro',  'leak', $L, "${L}int x; // uses XRT_OS_OSX\n";
# #ifndef X ... #else (the macOS branch) ... #endif: changing each side
t 'ifndef else macos branch changed', 'same', "#ifndef XRT_OS_OSX\nint a;\n#else\nint m;\n#endif\n", "#ifndef XRT_OS_OSX\nint a;\n#else\nint m2;\n#endif\n";
t 'ifndef else linux branch changed', 'leak', "#ifndef XRT_OS_OSX\nint a;\n#else\nint m;\n#endif\n", "#ifndef XRT_OS_OSX\nint a2;\n#else\nint m;\n#endif\n";
# a macOS macro in a comparison: "XRT_OS_OSX != 1" is true on Linux, so the branch is Linux-visible
t 'macos macro != 1 is linux-true', 'same', $L, "#if XRT_OS_OSX != 1\nint linux_line;\n#endif\n";
# a macOS macro name split over a backslash continuation inside a combined expression
t 'split macro name in or expr',   'same', "#ifdef A\nint a;\n#endif\n", "#if defined(A) || defined(XRT_OS_\\\nOSX)\nint a;\n#endif\n";
# nested: macOS on the outside, a changed Linux line two levels down is still reported
t 'nested macos outside, linux changed inside', 'leak', "#ifdef XRT_OS_OSX\nint m;\n#else\n#ifdef A\nint a;\n#else\nint inner;\n#endif\n#endif\n", "#ifdef XRT_OS_OSX\nint m;\n#else\n#ifdef A\nint a;\n#else\nint inner2;\n#endif\n#endif\n";

# --- Random conditionals: clang must see the same in the original and in the stripped text.
if ($have_clang) {
	srand(20261225);
	my $id = 0;
	my @mac = qw(XRT_OS_OSX __APPLE__ VK_USE_PLATFORM_METAL_EXT);
	my ($expr, $block);
	$expr = sub {
		my ($d) = @_; my $r = int rand($d > 0 ? 9 : 4);
		return ($r == 0 ? "defined(" . $mac[rand 3] . ")" : $r == 1 ? "defined " . (qw(A B C))[rand 3]
			: $r == 2 ? "defined(" . (qw(A B C))[rand 3] . ")" : $mac[rand 3]) if $r < 4;
		return "!" . "(" . $expr->($d - 1) . ")" if $r == 4;
		return "(" . $expr->($d - 1) . ")" if $r == 5;
		return $expr->($d - 1) . (rand() < .5 ? " || " : " && ") . $expr->($d - 1);
	};
	$block = sub {
		my ($d) = @_; my $s = '';
		for (1 .. 1 + int rand 3) {
			if ($d == 0 || rand() < .4) { $s .= "line" . $id++ . "\n"; next }
			my $k = int rand 3;
			$s .= $k == 0 ? "#ifdef " . (@mac, qw(A B C))[rand 6] . "\n" : $k == 1 ? "#ifndef " . (@mac, qw(A B C))[rand 6] . "\n" : "#if " . $expr->(3) . "\n";
			$s .= $block->($d - 1);
			$s .= "#elif " . $expr->(2) . "\n" . $block->($d - 1) while rand() < .4;
			$s .= "#else\n" . $block->($d - 1) if rand() < .5;
			$s .= "#endif\n";
		}
		return $s;
	};
	my $text = join '', map { $block->(3) } 1 .. 1500;
	my ($rc, $out) = run_strip($text, 'fuzz');
	my $wrong = $rc ? 1 : 0;
	$wrong++ if $out =~ /XRT_OS_OSX|__APPLE__|METAL/;
	for my $m (0 .. 7) {
		my $defs = join ' ', map { "-D" . (qw(A B C))[$_] } grep { $m & (1 << $_) } 0 .. 2;
		my $a = preprocess($text, $defs);
		$wrong++ if $a =~ /^clang failed/ || $a ne preprocess($out, $defs);
	}
	$n++; $bad++ if $wrong;
	printf "%s  random conditionals against clang: %d lines, 8 macro sets\n", $wrong ? 'FAIL' : 'ok  ', $text =~ tr/\n//;
} else { print "SKIP  clang not installed: no second opinion\n" }

print "strip cases: $n run, $bad failed, $clang_checked also checked with clang\n";
exit($bad ? 1 : 0);
