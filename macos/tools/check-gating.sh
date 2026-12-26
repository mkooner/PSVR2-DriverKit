#!/bin/bash
# Gating check: do our macOS changes alter what Linux or Windows compile?
#
#   check-gating.sh [--tree <folder>] [base]      base: a commit, default the tag upstream-base
#
# Compares the base with the working tree, uncommitted and untracked files included.
# C, C++, Objective-C and shader files are compared after strip_macos.pl took the macOS
# branches out. All other changed files, and all new files, are listed and NOT checked.
#
# Exit codes: 0 no leak in the checked files; 1 a leak, or a file that can't be decided;
# 2 the check itself failed, so nothing is known.
set -u -o pipefail
export LC_ALL=C
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_PREFIX GIT_OBJECT_DIRECTORY GIT_COMMON_DIR

die() { echo "check-gating: $*" >&2; echo "check-gating: NOTHING WAS PROVEN" >&2; exit 2; }
usage() { echo "usage: check-gating.sh [--tree <folder>] [base]" >&2; exit 2; }

tree='' base=''
while [ $# -gt 0 ]; do
	case $1 in
	--tree) [ $# -ge 2 ] || usage; tree=$2; shift 2 ;;
	-*) usage ;;
	*) [ -z "$base" ] && [ -n "$1" ] || usage; base=$1; shift ;;
	esac
done
base=${base:-upstream-base}

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P) || die "can't find my own folder"
strip=$here/strip_macos.pl
[ -r "$strip" ] || die "strip_macos.pl is missing"

# Which working tree? A wrong guess would pass the wrong code, so two candidates are an error.
top_of() { (cd "$1" 2>/dev/null && git rev-parse --show-toplevel 2>/dev/null); }
common_of() { (cd "$1" && cd "$(git rev-parse --git-common-dir)" && pwd -P); }
if [ -n "$tree" ]; then
	top=$(top_of "$tree") && [ -n "$top" ] || die "'$tree' is not in a git working tree"
else
	top=$(top_of "$here") && [ -n "$top" ] || die "this script is not in a git working tree; use --tree"
	cwd=$(top_of .) || cwd=''
	if [ -n "$cwd" ] && [ "$cwd" != "$top" ] && [ "$(common_of "$cwd")" = "$(common_of "$top")" ]; then
		die "you are in worktree $cwd, but this script belongs to $top. Say which one with --tree <folder>"
	fi
fi
cd "$top" || die "can't enter $top"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/check-gating.XXXXXX") || die "no temporary folder"
trap 'rm -rf "$tmp"' EXIT
g() { git -c core.fsmonitor=false -c core.untrackedCache=false -c core.quotePath=false "$@"; }

commit=$(g rev-parse --verify --quiet "$base^{commit}") || die "'$base' is not a commit"
echo "Tree: $top"
echo "Base: $base ($(g rev-parse --short "$commit"))"

# Files that git was told not to look at would be missed.
g ls-files -v >"$tmp/flags" || die "git ls-files failed"
if grep '^[a-zS]' "$tmp/flags" >"$tmp/hidden"; then
	head -5 "$tmp/hidden" >&2; die "these files are marked assume-unchanged or skip-worktree, so git hides their changes"
fi
g diff --raw -z --no-renames --no-ext-diff --no-textconv --no-relative --ignore-submodules=none "$commit" -- >"$tmp/changed" || die "git diff failed"
g ls-files -z --others --exclude-standard >"$tmp/untracked" || die "git ls-files failed"

not_shared() { case $1 in macos/*|docs/macos-port/*|CLAUDE.md) return 0 ;; esac; return 1; }
is_code() {
	case $1 in *.[cChH]|*.cc|*.cpp|*.cxx|*.hh|*.hpp|*.hxx|*.inl|*.inc|*.ipp|*.m|*.mm|*.comp|*.vert|*.frag|*.geom|*.tesc|*.tese|*.glsl|*.hlsl) return 0 ;; esac
	return 1
}
run_strip() { # <in> <out>: 0 done, 1 undecided, reason in $tmp/why
	/usr/bin/perl "$strip" <"$1" >"$2" 2>"$tmp/why"
	case $? in
	0) [ ! -s "$tmp/why" ] || die "strip_macos.pl: $(cat "$tmp/why")" ;;
	3) return 1 ;;
	*) die "strip_macos.pl failed: $(cat "$tmp/why")" ;;
	esac
}

clean=0 bad=0
: >"$tmp/hand"; : >"$tmp/failed"
fail() { bad=$((bad + 1)); echo "$1" >>"$tmp/failed"; echo; echo "FAIL $1"; }
hand() { echo "$1" >>"$tmp/hand"; }

check_code() {
	local f=$1
	g cat-file --filters "$commit:$f" >"$tmp/old" || die "can't read $f from $base"
	cat -- "$f" >"$tmp/new" || die "can't read $f"
	run_strip "$tmp/old" "$tmp/old.out" || { fail "$f: UNDECIDED in the base, $(cat "$tmp/why")"; return; }
	run_strip "$tmp/new" "$tmp/new.out" || { fail "$f: UNDECIDED, $(cat "$tmp/why")"; return; }
	diff -a -U1 -L "$f (base)" -L "$f (now)" "$tmp/old.out" "$tmp/new.out" >"$tmp/diff"
	case $? in
	0) clean=$((clean + 1)); echo "ok   $f" ;;
	1) fail "$f: Linux or Windows would see this change"; cat "$tmp/diff" ;;
	*) die "diff failed on $f" ;;
	esac
}

while IFS= read -r -d '' meta; do
	IFS= read -r -d '' f || die "unexpected output of git diff"
	read -r oldmode newmode _ _ status <<<"${meta#:}"
	not_shared "$f" && continue
	case $status in
	A) hand "new      $f" ;;
	D) fail "$f: shared file deleted or renamed" ;;
	T) fail "$f: file type changed" ;;
	M)
		[ "$oldmode" = "$newmode" ] || hand "mode     $f ($oldmode to $newmode)"
		if is_code "$f" && [ -f "$f" ] && [ ! -L "$f" ]; then check_code "$f"; else hand "changed  $f"; fi ;;
	*) die "$f has git status $status; finish the merge first" ;;
	esac
done <"$tmp/changed"
while IFS= read -r -d '' f; do
	not_shared "$f" || hand "new      $f"
done <"$tmp/untracked"

# The stripping is only right while no shared file defines a macOS macro for other systems.
g grep -zlE --untracked '(define|undef)[[:space:]]+(XRT_OS_OSX|__APPLE__|VK_USE_PLATFORM_METAL_EXT|XRT_GRAPHICS_BUFFER_HANDLE_IS_METAL_TEXTURE|XRT_MACOS_METAL_HANDLES)' >"$tmp/defines"
[ $? -le 1 ] || die "git grep failed"
while IFS= read -r -d '' f; do
	not_shared "$f" && continue
	is_code "$f" && [ -f "$f" ] || continue
	run_strip "$f" /dev/null || fail "$f: UNDECIDED, $(cat "$tmp/why")"
done <"$tmp/defines"

echo
if [ -s "$tmp/hand" ]; then
	echo "NOT CHECKED, read these by hand (git diff $base -- <file>):"
	sort "$tmp/hand" | sed 's/^/  /'
	echo
fi
byhand=$(($(wc -l <"$tmp/hand")))
if [ $bad -gt 0 ]; then
	echo "Failed:"; sort -u "$tmp/failed" | sed 's/^/  /'
	echo "RESULT: FAIL. $bad failed, $clean clean, $byhand not checked."
	exit 1
fi
echo "RESULT: PASS for $clean checked files. $byhand files NOT CHECKED."
