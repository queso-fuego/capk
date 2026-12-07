# capk: Android apps in plain C, built on the phone itself

No Java, no Kotlin, no Gradle, no SDK. An app is a `NativeActivity` (`android:hasCode="false"`)
whose code is one C shared library. Every APK step is a small C program:

| tool | what it replaces |
|---|---|
| `tools/axml.c` | aapt2's manifest compilation (text XML -> Android binary XML) |
| `tools/apkzip.c` | zip + zipalign (stored entries, `.so` 16 KiB-aligned) |
| `tools/apksign.c` (+ `sha256.c`, `rsa.c`) | apksigner (APK Signature Scheme v2, own SHA-256 and RSA) |
| `runtime/` | android_native_app_glue + a software renderer and 5x7 font |

## Setup (one time)
    scripts/get-sysroot.py      # ~12 MiB download: NDK arm64 headers + API 29 stub libs
    make                        # build tools; make keys -> keys/debug.{key,crt} (openssl CLI)

Compiler: `clang` + `lld` if installed, else the **host GCC** (Debian's native aarch64 GCC works,
thanks to `runtime/gcc-bionic.h`, which hides clang-only attributes in Bionic headers).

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
  and the ELF (AArch64, 16 KiB `PT_LOAD`s, exports `ANativeActivity_onCreate`, NDK-only deps).
  Its parsers are separate from `tools/`; the SHA-256/RSA it shares are pinned by known-answer
  tests (`checkapk -k`, vectors from openssl).
- clean rebuilds must be byte-identical; GCC also builds valid APKs when clang is the default
- `tests/gfx_test.c` runs `runtime/gfx.c` on the host under ASan/UBSan (off-canvas drawing)
- `checkapk -t` corrupts hello.apk in memory 8 ways; each must be rejected for the right reason

## New app
Create `apps/NAME/{Makefile,AndroidManifest.xml,main.c}` (copy hello), implement
`app_init`, `app_draw`, `app_input` (see `runtime/capk.h`). Drawing is on demand
(`capk_redraw`); for animation call `capk_animate(a, 1)` and `app_draw` runs every vsync
(AChoreographer), with `a->dt` = seconds since the last frame. `apps/bounce` is an example.

See `bench/RESULTS.md` for resource measurements.
