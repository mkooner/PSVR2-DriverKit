#!/bin/bash
# All tests of the gating check: strip_macos.pl on single texts, then check-gating.sh on
# small scratch repositories.
set -u
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P) || exit 2
tools=$(cd "$here/../.." && pwd -P) || exit 2
rc=0 bad=0 n=0
/usr/bin/perl "$here/strip_cases.pl" "$tools/strip_macos.pl" || rc=1

unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE
tmp=$(cd "$(mktemp -d "${TMPDIR:-/tmp}/gating-repo.XXXXXX")" && pwd -P) || exit 2
trap 'rm -rf "$tmp"' EXIT
q() { git -c user.name=test -c user.email=test@example.invalid -c commit.gpgsign=false "$@" >/dev/null 2>&1; }
fresh() {
	cd "$tmp" && rm -rf r && mkdir -p r/src r/macos/tools && cd r && q init || exit 2
	printf 'int a;\n#ifdef __APPLE__\nint m;\n#endif\nint b;\n' >src/a.c
	echo 'project(x)' >CMakeLists.txt; echo text >README.md
	q add . && q commit -m base && q tag upstream-base || exit 2
	cp "$tools/check-gating.sh" "$tools/strip_macos.pl" macos/tools/
}
expect() { # <name> <exit code> <text that must be printed> [arguments]
	local name=$1 want=$2 text=$3 out got; shift 3
	out=$("$tmp/r/macos/tools/check-gating.sh" "$@" 2>&1); got=$?
	n=$((n + 1))
	if [ $got -eq "$want" ] && [[ $out == *"$text"* ]]; then echo "ok    $name"
	else bad=$((bad + 1)); echo "FAIL  $name: want exit $want with '$text', got $got"; echo "$out" | sed 's/^/      /'; fi
}

fresh; expect 'unchanged tree' 0 'PASS for 0 checked files. 0 files NOT CHECKED'
printf '#ifdef XRT_OS_OSX\nint new;\n#endif\n' >>src/a.c; expect 'macOS block' 0 'ok   src/a.c'
echo 'int leak;' >>src/a.c; expect 'uncommitted leak' 1 '+int leak;'
q add -A; q commit -m y; expect 'committed leak' 1 '+int leak;'
expect 'other base' 0 'PASS' HEAD
cd /; expect 'from another folder' 1 '+int leak;'
fresh; printf '#if defined(__APPLE__) && F(1)\n#endif\n' >>src/a.c; expect 'undecided is a failure' 1 'UNDECIDED'
fresh; rm README.md; expect 'deleted file' 1 'README.md: shared file deleted'
fresh; q mv src/a.c src/z.c; expect 'renamed file' 1 'src/a.c: shared file deleted or renamed'
fresh; echo '#' >>CMakeLists.txt; echo 'int n;' >src/n.c; echo x >CLAUDE.md
expect 'CMake is listed' 0 'changed  CMakeLists.txt'; expect 'new file is listed' 0 'new      src/n.c'
expect 'ours is not shared' 0 '2 files NOT CHECKED'
fresh; printf '#define XRT_OS_OSX\n' >src/n.h; expect 'macOS macro defined for all' 1 'src/n.h: UNDECIDED'
fresh; printf '#define XRT_MACOS_METAL_HANDLES\n' >src/n.h; expect 'metal handles macro defined for all' 1 'src/n.h: UNDECIDED'
fresh; printf '#ifdef XRT_MACOS_METAL_HANDLES\nint m;\n#endif\n' >>src/a.c; expect 'metal handles block' 0 'ok   src/a.c'
fresh; mkdir -p monado/src/xrt/drivers/psvr2; printf '#ifdef XRT_OS_OSX\nint m;\n#endif\n' >monado/src/xrt/drivers/psvr2/psvr2_macos.m; expect 'new macos file under monado listed' 0 'new      monado/src/xrt/drivers/psvr2/psvr2_macos.m'
fresh; expect 'unknown base' 2 'NOTHING WAS PROVEN' nonsense
echo 'die "boom";' >macos/tools/strip_macos.pl; echo 'int q;' >>src/a.c; expect 'broken stripper' 2 'NOTHING WAS PROVEN'
fresh; q add -A; q commit -m tools; q worktree add "$tmp/wt" -b other; echo 'int leak;' >>"$tmp/wt/src/a.c"
cd "$tmp/wt"; expect 'script of another worktree' 2 'Say which one with --tree'
expect 'named worktree' 1 '+int leak;' --tree .

echo "repository cases: $n run, $bad failed"
[ $bad -eq 0 ] && [ $rc -eq 0 ] && { echo "ALL PASSED"; exit 0; }
echo "SOME FAILED"; exit 1
