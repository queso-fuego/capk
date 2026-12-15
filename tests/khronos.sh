#!/bin/sh
# Check capk's EGL and GLES headers against Khronos's own, where the host has them:
#   khronos.sh WORKDIR PLATFORM_INCLUDE 'KHRONOS_DIRS' CC [FLAGS...]
# KHRONOS_DIRS: directories holding EGL/, KHR/ and GLES3/ (the first that has each is used).
# FLAGS: the target's compile flags. For each header found:
# - one file includes both Khronos's header and capk's under -std=c11 -Werror: a function
#   declared with other types, a typedef of another type, or a macro with another value is
#   an error
# - the names of the EGL_/GL_ macros and egl/gl functions must be the same in both
set -e
work=$1 plat=$2 dirs=$3
shift 3
rm -rf "$work"
mkdir -p "$work/khr"
for d in EGL KHR GLES3; do
    for k in $dirs; do
        if [ -d "$k/$d" ]; then ln -s "$k/$d" "$work/khr/$d"; break; fi
    done
done
fail=0
for h in EGL/egl.h GLES3/gl3.h; do
    if [ ! -f "$work/khr/$h" ] || [ ! -f "$work/khr/KHR/khrplatform.h" ]; then
        echo "skip khronos: no Khronos $h on this host"
        continue
    fi
    case $h in EGL/*) p=EGL m='EGL_[A-Za-z0-9_]*' f='egl[A-Z][A-Za-z0-9_]*';;
               *) p=GL m='GL_[A-Za-z0-9_]*' f='gl[A-Z][A-Za-z0-9_]*';; esac
    t=$work/$p bad=0
    printf '#include <%s>\n' "$h" > "$t.khr.c"
    { cat "$t.khr.c"; [ $p = EGL ] && printf '#include "%s/EGL/eglplatform.h"\n' "$plat"
      printf '#include "%s/%s"\n' "$plat" "$h"; } > "$t.both.c"
    "$@" -std=c11 -Werror -I "$work/khr" -c -o "$t.o" "$t.both.c" || { fail=1; continue; }
    # macros: name and value, spaces squeezed; both sides through the same preprocessor
    "$@" -I "$work/khr" -E -dM "$t.khr.c" > "$t.khr.dm"
    printf '#include <%s>\n' "$h" | "$@" -E -dM -x c - > "$t.capk.dm"
    for s in khr capk; do
        sed -n "s/^#define \($m\) \(.*\)/\1 \2/p" "$t.$s.dm" | tr -s ' \t' '  ' \
            | grep -v '^[A-Z_]*PROTOTYPES \|^GL_API\(CALL\|ENTRYP*\) ' | sort > "$t.$s.m"
    done
    if ! cmp -s "$t.khr.m" "$t.capk.m"; then
        echo "FAIL khronos: $h macros differ (< Khronos, > capk):"
        comm -3 "$t.khr.m" "$t.capk.m" | sed "s/^\t/> /; /^>/!s/^/< /" | head -20
        bad=1
    fi
    # functions: every one Khronos declares, and no other
    grep -o "API[A-Z]* *$f *(" "$work/khr/$h" | grep -o "$f" | sort -u > "$t.khr.f"
    grep -o "[ *]$f(" "$plat/$h" | grep -o "$f" | sort -u > "$t.capk.f"
    if ! cmp -s "$t.khr.f" "$t.capk.f"; then
        echo "FAIL khronos: $h functions differ (< Khronos, > capk):"
        comm -3 "$t.khr.f" "$t.capk.f" | sed "s/^\t/> /; /^>/!s/^/< /" | head -20
        bad=1
    fi
    [ $bad = 0 ] && echo "ok   khronos: $h matches Khronos's: $(wc -l < "$t.capk.m") macros, $(wc -l < "$t.capk.f") functions"
    [ $bad = 0 ] || fail=1
done
exit $fail
