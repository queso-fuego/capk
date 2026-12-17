# Build measurements

Made by `bench/run.sh` on 2026-12-17, at commit 31b6d4e plus uncommitted changes.

- Machine: AMD Ryzen 9 5950X 16-Core Processor, 32 threads, 31 GiB RAM, x86_64, Alpine Linux v3.25
- Compilers: Alpine clang version 23.1.7; gcc (Alpine 15.2.0) 15.2.0

Time is the median wall clock of 9 runs, with the files already in the disk cache. Memory is the
resident size of the largest single process, not the sum over parallel ones. Builds run 32 jobs
at once, the default here, except where `-j1` is given. "From scratch" compiles the runtime too,
which is then kept for every app.

| build | time | peak memory |
|---|---|---|
| from a fresh clone to `hello.apk`: tools, signing key, stubs, app | 0.89 s | 225 MiB |
| `apps/hello` from scratch, both ABIs, clang | 0.48 s | 225 MiB |
| the same, `-j1` | 4.17 s | 225 MiB |
| the same, `-j1`, x86_64 only, clang | 2.34 s | 223 MiB |
| the same, `-j1`, x86_64 only, GCC | 3.30 s | 61 MiB |
| `apps/hello` after `make clean`, both ABIs | 0.16 s | 221 MiB |
| `apps/hello` after a change to `main.c`, both ABIs | 0.12 s | 221 MiB |
| all 18 apps from scratch, both ABIs, one after another | 4.67 s | 225 MiB |

| size | |
|---|---|
| `hello.apk`, both ABIs | 95.9 KB |
| its `libmain.so`, arm64-v8a | 32.7 KB |
| its `libmain.so`, x86_64 | 31.9 KB |
| Android headers and symbol lists (`platform/`, in the repo) | 173 KB |
| built tools, stub libraries and compiled runtime (`bin/`) | 1312 KB |

Nothing is downloaded beyond the compiler, `make` and `adb`.
