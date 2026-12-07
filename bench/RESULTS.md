# Build resource measurements

Machine: Android Linux Terminal VM (Debian 13, aarch64, 9 vCPU, ~1 GB RAM).
Toolchain: host GCC 14.2 + GNU ld, or clang/lld 19; capk's own headers (`platform/include`) and
stub libraries (`tools/stubgen` from `platform/lib/*.syms`), capk C tools. No NDK or SDK.

| Metric | capk (pure C, hello app) | Typical empty Kotlin/Gradle app (reference figures, not measured here) |
|---|---|---|
| Clean build, wall | **0.58 s** (GCC), 0.80 s (clang) | ~30-90 s (first build, warm daemon less) |
| Incremental build | **0.41 s** | ~2-10 s |
| Peak RAM (largest process) | **~30 MiB** (measured with the earlier NDK-sysroot setup) | Gradle daemon + Kotlin daemon commonly 1.5-3 GB |
| Downloaded to set up | **nothing** beyond the distro's compiler, make and adb | SDK + build-tools + platform + Gradle + deps: ~1-2 GB+ |
| Disk for toolchain extras | **136 KiB** platform headers + symbol lists in the repo; 116 KiB tools + 104 KiB generated stubs | several GB incl. ~/.gradle caches |
| APK size | **30.3 KB** (12.2 KB .so + 16 KB alignment padding) | ~1-5 MB with AndroidX; ~10s of KB minimal Java |
| Runs on aarch64 Linux host | yes | AGP's aapt2 has no official linux-arm64 build |

Times: wall clock around `make -s` in `apps/hello` (stub libraries already generated).
The earlier NDK-sysroot setup measured 0.64 s clean, 36.6 KB APK, and needed a 12 MiB download.
