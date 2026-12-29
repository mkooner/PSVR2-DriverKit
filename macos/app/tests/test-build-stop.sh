#!/bin/bash
# build.sh stopped by its process group, as an app stops a compile. The real build-macos.sh and build lock, in a git folder of
# the test's own (so also a lock of its own), with stand-ins for cmake and the compiler.
. "$(dirname "$0")/lib.sh"
have_packages
cp "$real_root/macos/tools/with-build-lock.sh" "$repo/macos/tools/"
cp "$real_root/macos/build-macos.sh" "$repo/macos/"
cp "$real_root/macos/tools/driver-version.sh" "$repo/macos/tools/"
git init -q "$repo" || exit 1
for t in ninja glslangValidator pkg-config; do printf '#!/bin/sh\nexit 0\n' >"$brew/bin/$t"; done
printf '#!/bin/sh\nexec sleep 60\n' >"$bin/fake-compiler"
# Configures at once. Builds three files; the second takes a minute while $SLOW is there. Like ninja, it gives a compiler a
# process group of its own and ends it when it is told to end itself.
cat >"$brew/bin/cmake" <<'EOF'
#!/bin/bash
set -m
if [ "$1" != --build ]; then
	while [ "$1" != -B ]; do shift; done
	mkdir -p "$2/CMakeFiles"; [ ! -e "$T/slow configure" ] || "$bin/fake-compiler"
	: >"$2/CMakeCache.txt"; exit 0
fi
for n in 1 2 3; do
	[ ! -e "$2/$n.o" ] || { echo "have $n"; continue; }
	echo "compiling $n"
	if [ "$n" = 2 ] && [ -e "$T/slow" ]; then "$bin/fake-compiler" & c=$!; trap 'kill -TERM -- -$c; exit 130' TERM INT; wait "$c"; fi
	: >"$2/$n.o"
done
EOF
chmod +x "$brew/bin"/* "$bin/fake-compiler"
extra_env=("T=$T" "bin=$bin")
lock="$repo/.git/macos-build.lock"
lock_free() { /usr/bin/lockf -k -t 0 "$lock" true 2>/dev/null; }

# Starts build.sh in a group of its own, sends the signal when $2 is in its output, waits for its end
stop_build() { # <signal> <text> [arguments]
	local signal=$1 text=$2; shift 2
	: >"$T/out"
	perl -e '$SIG{INT} = "DEFAULT"; setpgrp 0, 0; exec @ARGV' env -i HOME="$home" PATH="$bin:/usr/bin:/bin:/usr/sbin:/sbin" HOMEBREW_PREFIX="$brew" "${extra_env[@]}" \
		/bin/bash "$app/build.sh" "$@" >"$T/out" 2>&1 </dev/null &
	local p=$!; started+=("$p")
	for _ in {1..100}; do grep -q "$text" "$T/out" && pgrep -f "$bin/fake-compiler|sleep 60" >/dev/null && break; sleep 0.1; done
	sleep 0.3
	if lock_free; then bad "the lock is held while it builds" "$(cat "$T/out")"; else ok; fi
	kill "-$signal" -- "-$p"
	rc=0; wait "$p" 2>/dev/null || rc=$?
	out=$(cat "$T/out")
	for _ in {1..30}; do lock_free && [ -z "$(pgrep -g "$p")" ] && break; sleep 0.1; done
	check "SIG$signal: the lock is free" lock_free
	check "SIG$signal: nothing of its group is left" [ -z "$(pgrep -g "$p")" ]
}

for s in TERM INT; do
	: >"$T/slow"; rm -rf "$build"
	stop_build $s "compiling 2"; check "SIG$s: it doesn't end well" [ "$rc" != 0 ]; says_not "Built." "SIG$s"
	check "SIG$s: the compiler is gone" [ -z "$(pgrep -f "$T.*fake-compiler")" ]
	rm "$T/slow"
	run build.sh; is_code 0 "SIG$s: the next build"; says "have 1" "SIG$s: it goes on where it was"; says "compiling 2" "SIG$s: the file it was at"; says "Built." "SIG$s"
done

# By force: a compiler can be left, but the lock is free and the next build works
: >"$T/slow"; rm -rf "$build"; stop_build KILL "compiling 2"; rm "$T/slow"
run build.sh; is_code 0 "SIGKILL: the next build"; says "have 1" "SIGKILL: it goes on where it was"

# Stopped before cmake wrote its cache: the next one works, with --clean too
for a in "" --clean; do
	: >"$T/slow configure"; rm -rf "$build"; stop_build TERM "Building into"; rm "$T/slow configure"
	check "there is a folder without a cache" [ -d "$build/CMakeFiles" -a ! -e "$build/CMakeCache.txt" ]
	run build.sh $a; is_code 0 "stopped while configuring, then build.sh $a"
done
# Never into, or away with, a folder that has somebody's own files or another source's build in it
mkdir -p "$T/mine/CMakeFiles" "$T/other/monado"; : >"$T/mine/a file"
for cache in "" "CMAKE_HOME_DIRECTORY:INTERNAL=$T/other/monado"; do
	[ -z "$cache" ] || echo "$cache" >"$T/mine/CMakeCache.txt"
	before=$(ls -A "$T/mine")
	for a in "" --clean; do
		run build.sh $a --build-dir "$T/mine"; is_code 5 "somebody's folder $a"; says "other files" "somebody's folder $a"
		check "nothing changed in it" [ "$(ls -A "$T/mine")" = "$before" ]
	done
done
# One from before the marker, known by its cache; and an empty one
rm -rf "$build"; mkdir -p "$build"; echo "CMAKE_HOME_DIRECTORY:INTERNAL=$repo/monado" >"$build/CMakeCache.txt"; : >"$build/old.o"
run build.sh --clean; is_code 0 "a build from before"; check "it was cleaned" [ ! -e "$build/old.o" ]
# The source is never a build folder, also after somebody built in it
echo "CMAKE_HOME_DIRECTORY:INTERNAL=$repo/monado" >"$repo/monado/CMakeCache.txt"; ln -s "$repo/monado" "$T/link"
before=$(ls -A "$repo" "$repo/monado")
for d in "$repo/monado" "$repo/monado/new/build" "$repo" "$T/link"; do
	run build.sh --clean --build-dir "$d"; is_code 5 "the source as build folder"; says "is the source" "the source as build folder"
	check "the source is still there" [ "$(ls -A "$repo" "$repo/monado")" = "$before" ]
done
rm "$repo/monado/CMakeCache.txt" "$T/link"
mkdir "$T/empty"; : >"$T/empty/.DS_Store"; run build.sh --build-dir "$T/empty"; is_code 0 "an empty folder"
done_testing
