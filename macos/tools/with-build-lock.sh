#!/bin/sh
# Run a heavy job (full build, Linux VM) alone: this project's Mac has 8 GB of memory.
# Every worktree of the repository shares one lock. The exit code is the command's own.
# Usage: macos/tools/with-build-lock.sh <command> [arguments]
set -eu
[ $# -gt 0 ] || { echo "usage: $0 <command> [arguments]" >&2; exit 64; }
here=$(cd "$(dirname "$0")" && pwd)
common=$(cd "$here" && cd "$(git rev-parse --git-common-dir)" && pwd)
# -k keeps the lock file, so that waiting jobs all wait on the same one.
exec /usr/bin/lockf -k "$common/macos-build.lock" "$@"
