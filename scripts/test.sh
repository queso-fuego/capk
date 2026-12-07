#!/bin/sh
# capk test suite (no phone needed): `make check` from the top directory.
#  1. build every app under apps/ and verify each APK with scripts/check-apk.py
#  2. reproducibility: a clean rebuild must be byte-identical
#  3. runtime/gfx.c on the host under ASan+UBSan (tests/gfx_test.c), if clang exists
#  4. the GCC toolchain also builds valid APKs (when clang is the default)
#  5. negative tests: tampered APKs must be rejected by the checker
set -eu
TOP=$(cd "$(dirname "$0")/.." && pwd)
CHECK="python3 -I $TOP/scripts/check-apk.py"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/capk-test.XXXXXX")
trap 'rm -rf "$TMP"' EXIT
fails=0
pass() { echo "ok   $*"; }
fail() { echo "FAIL $*"; fails=$((fails + 1)); }

# patch FILE OFFSET: xor one byte (negative offsets count from the end)
patch() {
    python3 -I - "$1" "$2" <<'EOF'
import sys
p, o = sys.argv[1], int(sys.argv[2])
b = bytearray(open(p, "rb").read()); b[o] ^= 0x01; open(p, "wb").write(b)
EOF
}

for dir in "$TOP"/apps/*/; do
    app=$(sed -n 's/^APP *:= *//p' "$dir/Makefile")
    apk="$dir/build/$app.apk"
    make -s -C "$dir" clean >/dev/null
    if ! make -s -C "$dir" >"$TMP/build.log" 2>&1; then
        cat "$TMP/build.log"; fail "$app: build"; continue
    fi
    if $CHECK -q "$apk" >"$TMP/check.log"; then pass "$app: verify"; else cat "$TMP/check.log"; fail "$app: verify"; fi

    cp "$apk" "$TMP/first.apk"
    make -s -C "$dir" clean >/dev/null && make -s -C "$dir" >/dev/null 2>&1
    if cmp -s "$apk" "$TMP/first.apk"; then pass "$app: reproducible"; else fail "$app: rebuild differs"; fi
done

# software renderer on the host, with sanitizers (clang: the NDK headers use nullability)
if command -v clang >/dev/null; then
    if clang -std=c11 -D_GNU_SOURCE -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all \
         -I"$TOP/runtime" -idirafter "$TOP/sysroot/usr/include" -o "$TMP/gfx_test" \
         "$TOP/tests/gfx_test.c" "$TOP/runtime/gfx.c" && "$TMP/gfx_test"; then
        pass "gfx: host test under asan/ubsan"; else fail "gfx: host test"; fi
else
    echo "skip gfx host test (no clang)"
fi

# GCC path: build every app with the host GCC too, into a separate dir
if command -v clang >/dev/null && command -v gcc >/dev/null; then
    for dir in "$TOP"/apps/*/; do
        app=$(sed -n 's/^APP *:= *//p' "$dir/Makefile")
        if make -s -C "$dir" TOOLCHAIN=gcc OUT="$TMP/gcc-$app" >"$TMP/build.log" 2>&1 &&
           $CHECK -q "$TMP/gcc-$app/$app.apk" >"$TMP/check.log"; then
            pass "$app: gcc toolchain"; else cat "$TMP/build.log" "$TMP/check.log"; fail "$app: gcc toolchain"; fi
    done
fi

# negative tests on hello: each tampering must be caught by the named check
apk="$TOP/apps/hello/build/hello.apk"
so_off=$(python3 -I -c "
import struct,sys,zipfile
d=open(sys.argv[1],'rb').read(); i=zipfile.ZipFile(sys.argv[1]).getinfo('lib/arm64-v8a/libmain.so')
n,x=struct.unpack_from('<HH',d,i.header_offset+26); print(i.header_offset+30+n+x+200)" "$apk")
blk_off=$(python3 -I -c "
import sys; d=open(sys.argv[1],'rb').read(); print(d.index(b'APK Sig Block 42')-300)" "$apk")
for t in "so-byte:$so_off:v2-sig" "sigblock-byte:$blk_off:v2-sig" "eocd-byte:-10:"; do
    name=${t%%:*}; rest=${t#*:}; off=${rest%%:*}; want=${rest#*:}
    cp "$apk" "$TMP/bad.apk"; patch "$TMP/bad.apk" "$off"
    if $CHECK "$TMP/bad.apk" >"$TMP/neg.log" 2>&1; then
        fail "tamper $name: accepted"
    elif [ -n "$want" ] && ! grep -q "BAD $want" "$TMP/neg.log"; then
        cat "$TMP/neg.log"; fail "tamper $name: rejected, but not by $want"
    else
        pass "tamper $name: rejected"
    fi
done
# an unsigned APK must fail the signature check
if $CHECK "$TOP/apps/hello/build/hello.unsigned.apk" 2>&1 | grep -q "BAD v2-sig"; then
    pass "unsigned apk: rejected"; else fail "unsigned apk: accepted"; fi

[ "$fails" -eq 0 ] && echo "all tests passed" || { echo "$fails test(s) failed"; exit 1; }
