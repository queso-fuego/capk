#!/bin/sh
# Measure capk's builds and print bench/RESULTS.md:  bench/run.sh > bench/RESULTS.md
# Works on a copy of the sources in a temporary directory, uncommitted changes included, so this
# checkout's builds are left alone. RUNS=N sets the runs per row (default 9).
set -e
top=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' HUP INT TERM
runs=${RUNS:-9}
jobs=$(nproc)
abi=$(uname -m | sed s/aarch64/arm64-v8a/)      # the one ABI GCC can build here
unset MAKEFLAGS MFLAGS ABIS TOOLCHAIN OUT
cc -O2 -o "$tmp/measure" "$top/bench/measure.c"
cd "$top"
commit="commit $(git rev-parse --short HEAD)"
[ -z "$(git status --porcelain -- . ':!bench')" ] || commit="$commit plus uncommitted changes"
mkdir "$tmp/capk"
git ls-files -co --exclude-standard | tar -cf - -T - | tar -xf - -C "$tmp/capk"
cd "$tmp/capk"

row() {     # LABEL PREPARE COMMAND
    r=$("$tmp/measure" "$runs" "$2" "{ $3; } >/dev/null")
    echo "| $1 | $r |"
}
size() { wc -c < "$1" | awk '{ printf "%.1f KB", $1 / 1000 }'; }
total() { find "$@" -type f -exec cat {} + | wc -c | awk '{ printf "%.0f KB", $1 / 1000 }'; }

hello="make -s -C apps/hello"
clean="rm -rf apps/hello/build"         # keeps the runtime in bin/obj, as make clean does
all="$clean bin/obj"
apps=$(ls -d apps/*/ | wc -l)

cat <<EOF
# Build measurements

Made by \`bench/run.sh\` on $(date +%Y-%m-%d), at $commit.

- Machine: $(sed -n 's/^model name[^:]*: \(.*\)/\1, /p' /proc/cpuinfo | head -1)$jobs threads, $(awk '/^MemTotal/ { printf "%.0f", $2 / 1048576 }' /proc/meminfo) GiB RAM, $(uname -m), $(. /etc/os-release; echo "$PRETTY_NAME")
- Compilers: $(clang --version | head -1); $(gcc --version | head -1)

Time is the median wall clock of $runs runs, with the files already in the disk cache. Builds run
$jobs jobs at once, the default here, except where \`-j1\` is given. "From scratch" compiles the
runtime too, which is then kept for every app.

Peak memory is given twice. "Private, largest process" is what the largest process, usually a
compiler, allocates for itself: about the most that one more parallel job adds (most files need
less). "All processes" is the whole build at its peak, with the compiler's program and library
files too (over 200 MiB for clang, mapped from disk). It splits each shared page between the
processes that map it (PSS), and programs outside the build take a share: a desktop's graphics
drivers often use the same libLLVM.

| build | time | private memory, largest process | memory, all processes |
|---|---|---|---|
EOF
row "from a fresh clone to \`hello.apk\`: tools, signing key, stubs, app" \
    "$all bin keys" "$hello"
row "\`apps/hello\` from scratch, both ABIs, clang" "$all" "$hello"
row "the same, \`-j1\`" "$all" "$hello -j1"
row "the same, \`-j1\`, $abi only, clang" "$all" "$hello -j1 ABIS=$abi"
row "the same, \`-j1\`, $abi only, GCC" "$all" "$hello -j1 ABIS=$abi TOOLCHAIN=gcc"
$all; $hello >/dev/null
row "\`apps/hello\` after \`make clean\`, both ABIs" "$clean" "$hello"
row "\`apps/hello\` after a change to \`main.c\`, both ABIs" "touch apps/hello/main.c" "$hello"
row "all $apps apps from scratch, both ABIs: \`make apps\`" "rm -rf apps/*/build bin/obj" "make -s apps"
row "\`make apps\` after a change to \`capk.h\`" "touch runtime/capk.h" "make -s apps"
row "\`make apps\` with nothing to do" "" "make -s apps"

b=apps/hello/build
cat <<EOF

| size | |
|---|---|
| \`hello.apk\`, both ABIs | $(size $b/hello.apk) |
| its \`libmain.so\`, arm64-v8a | $(size $b/arm64-v8a/libmain.so) |
| its \`libmain.so\`, x86_64 | $(size $b/x86_64/libmain.so) |
| Android headers and symbol lists (\`platform/\`, in the repo) | $(total platform) |
| built tools, stub libraries and compiled runtime (\`bin/\`) | $(total bin) |

Nothing is downloaded beyond the compiler, \`make\` and \`adb\`.
EOF
