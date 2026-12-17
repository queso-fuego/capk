#!/bin/sh
# Measure capk's builds and print bench/RESULTS.md:  bench/run.sh > bench/RESULTS.md
# Works in a fresh clone of HEAD in a temporary directory, so uncommitted changes are not
# measured and this checkout's builds are left alone. RUNS=N sets the runs per row (default 9).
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
git clone -q "$top" "$tmp/capk"
cd "$tmp/capk"

row() {     # LABEL PREPARE COMMAND
    r=$("$tmp/measure" "$runs" "$2" "{ $3; } >/dev/null")
    echo "| $1 | $r |"
}
size() { wc -c < "$1" | awk '{ printf "%.1f KB", $1 / 1000 }'; }
total() { find "$@" -type f -exec cat {} + | wc -c | awk '{ printf "%.0f KB", $1 / 1000 }'; }

hello="make -s -C apps/hello"
clean="rm -rf apps/hello/build"
apps=$(ls -d apps/*/ | wc -l)

cat <<EOF
# Build measurements

Made by \`bench/run.sh\` on $(date +%Y-%m-%d), at commit $(git rev-parse --short HEAD).

- Machine: $(sed -n 's/^model name[^:]*: \(.*\)/\1, /p' /proc/cpuinfo | head -1)$jobs threads, $(awk '/^MemTotal/ { printf "%.0f", $2 / 1048576 }' /proc/meminfo) GiB RAM, $(uname -m), $(. /etc/os-release; echo "$PRETTY_NAME")
- Compilers: $(clang --version | head -1); $(gcc --version | head -1)

Time is the median wall clock of $runs runs, with the files already in the disk cache. Memory is the
resident size of the largest single process, not the sum over parallel ones.

| build | time | peak memory |
|---|---|---|
EOF
row "from a fresh clone to \`hello.apk\`: tools, signing key, stubs, app; \`-j$jobs\`" \
    "rm -rf bin keys apps/hello/build" "make -s -j$jobs tools && make -s keys && $hello -j$jobs"
row "\`apps/hello\`, clean, both ABIs, clang" "$clean" "$hello"
row "the same, \`-j$jobs\`" "$clean" "$hello -j$jobs"
row "\`apps/hello\`, clean, $abi only, clang" "$clean" "$hello ABIS=$abi"
row "\`apps/hello\`, clean, $abi only, GCC" "$clean" "$hello ABIS=$abi TOOLCHAIN=gcc"
$clean; $hello >/dev/null
row "\`apps/hello\`, both ABIs, after a change to \`main.c\`" "touch apps/hello/main.c" "$hello"
row "all $apps apps, clean, both ABIs, one after another, \`-j$jobs\` each" "rm -rf apps/*/build" \
    "for d in apps/*/; do make -s -j$jobs -C \$d || exit 1; done"

b=apps/hello/build
cat <<EOF

| size | |
|---|---|
| \`hello.apk\`, both ABIs | $(size $b/hello.apk) |
| its \`libmain.so\`, arm64-v8a | $(size $b/arm64-v8a/libmain.so) |
| its \`libmain.so\`, x86_64 | $(size $b/x86_64/libmain.so) |
| Android headers and symbol lists (\`platform/\`, in the repo) | $(total platform) |
| built tools and stub libraries (\`bin/\`) | $(total bin) |

Nothing is downloaded beyond the compiler, \`make\` and \`adb\`.
EOF
