# Build resource measurements

Machine: Android Linux Terminal VM (Debian 13, aarch64, 9 vCPU, ~1 GB RAM).
Toolchain: host GCC 14.2 + GNU ld against the NDK r27c arm64 sysroot (API 29), capk C tools.

| Metric | capk (pure C, hello app) | Typical empty Kotlin/Gradle app (reference figures, not measured here) |
|---|---|---|
| Clean build, wall | **0.64 s** | ~30-90 s (first build, warm daemon less) |
| Incremental build | **0.25 s** | ~2-10 s |
| Peak RAM (largest process) | **~30 MiB** | Gradle daemon + Kotlin daemon commonly 1.5-3 GB |
| Downloaded to set up | **12 MiB** (sysroot via HTTP ranges) | SDK + build-tools + platform + Gradle + deps: ~1-2 GB+ |
| Disk for toolchain extras | **~24 MiB** sysroot + 96 KiB tools (GCC already installed) | several GB incl. ~/.gradle caches |
| APK size | **36.6 KB** (18.5 KB .so + 16 KB alignment padding) | ~1-5 MB with AndroidX; ~10s of KB minimal Java |
| Runs on aarch64 Linux host | yes | AGP's aapt2 has no official linux-arm64 build |

Measured with `python3 -c resource.getrusage(RUSAGE_CHILDREN)` around `make -s apk`.
