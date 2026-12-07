# capk: Android apps in plain C, built on the phone itself

No Java, no Kotlin, no Gradle, no SDK. An app is a `NativeActivity` (`android:hasCode="false"`)
whose code is one C shared library. Every APK step is a small C program:

| tool | what it replaces |
|---|---|
| `tools/axml.c` | aapt2's manifest compilation (text XML -> Android binary XML) |
| `tools/apkzip.c` | zip + zipalign (stored entries, `.so` 16 KiB-aligned) |
| `tools/apksign.c` (+ `sha256.c`, `rsa.c`) | apksigner (APK Signature Scheme v2, own SHA-256 and RSA) |
| `tools/stubgen.c` | the NDK's link-time stub libraries (`libc.so`, `libandroid.so`, ...) |
| `platform/include/` | the NDK sysroot headers: a small subset of Bionic + the NDK API, written for capk |
| `runtime/` | android_native_app_glue + a software renderer and 5x7 font |

Nothing is downloaded: no NDK, no SDK. `platform/lib/*.syms` lists the symbols each system
library provides; `stubgen` turns each list into a stub `.so` that the linker resolves against,
and the phone's real libraries are used at run time. No `crtbegin`/`crtend` or compiler-rt
either: an app links only `libmain.so`'s own objects.

## Setup (one time)
    make                        # build tools
    make keys                   # keys/debug.{key,crt} (uses the openssl CLI)

Compiler: `clang` + `lld` if installed, else the **host GCC** + GNU ld (Debian's native aarch64
GCC targets the same ABI). Only the compiler's freestanding headers (`stddef.h`, `stdarg.h`, ...)
are used besides `platform/include`.

To use more of Android's C API, declare it in a `platform/include` header and add the symbol to
the matching `platform/lib/*.syms`; `make check` fails if a declaration has no stub symbol, and
`make -C tests device-syms` (phone on adb) checks every listed symbol exists on the device.

## Build / install / run
    cd apps/hello
    make                        # -> build/hello.apk
    make install run log        # needs adb paired to the phone (scripts/adb-pair.sh)

Install from the VM needs `adb` (`sudo apt install adb`). Pair once via
Settings > Developer options > Wireless debugging:
    scripts/adb-pair.sh pair HOST:PAIRPORT CODE
    scripts/adb-pair.sh connect HOST:PORT

## Test (no phone needed)
    make check                  # everything below; all C, driven by tests/Makefile

- `tests/checkapk.c` verifies each APK: zip alignment and CRCs, the v2 signature (content digest
  recomputed, RSA signature checked, certificate key == signer key), the decoded binary manifest,
  and the ELF (AArch64, 16 KiB `PT_LOAD`s, exports `ANativeActivity_onCreate`, system-only deps).
  Its parsers are separate from `tools/`; the SHA-256/RSA it shares are pinned by known-answer
  tests (`checkapk -k`, vectors from openssl).
- clean rebuilds must be byte-identical; GCC also builds valid APKs when clang is the default
- `tests/gfx_test.c` runs `runtime/gfx.c` on the host under ASan/UBSan (off-canvas drawing)
- `checkapk -t` corrupts hello.apk in memory 8 ways; each must be rejected for the right reason
- every `platform/include` header compiles standalone (`-pedantic -Werror`, clang and GCC), and
  every function they declare links against the stubs

## New app
Create `apps/NAME/{Makefile,AndroidManifest.xml,main.c}` (copy hello), implement
`app_init`, `app_draw`, `app_input` (see `runtime/capk.h`). Drawing is on demand
(`capk_redraw`); for animation call `capk_animate(a, 1)` and `app_draw` runs every vsync
(AChoreographer), with `a->dt` = seconds since the last frame. `apps/bounce` is an example.

See `bench/RESULTS.md` for resource measurements.
