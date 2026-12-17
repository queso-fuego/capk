# Build measurements

Made by `bench/run.sh` on 2026-12-17, at commit d060a63 plus uncommitted changes.

- Machine: AMD Ryzen 9 5950X 16-Core Processor, 32 threads, 31 GiB RAM, x86_64, Alpine Linux v3.25
- Compilers: Alpine clang version 23.1.7; gcc (Alpine 15.2.0) 15.2.0

Time is the median wall clock of 9 runs, with the files already in the disk cache. Builds run
32 jobs at once, the default here, except where `-j1` is given. "From scratch" compiles the
runtime too, which is then kept for every app.

Peak memory is given twice. "Private, largest process" is what the largest process, usually a
compiler, allocates for itself: about the most that one more parallel job adds (most files need
less). "All processes" is the whole build at its peak, with the compiler's program and library
files too (over 200 MiB for clang, mapped from disk). It splits each shared page between the
processes that map it (PSS), and programs outside the build take a share: a desktop's graphics
drivers often use the same libLLVM.

| build | time | private memory, largest process | memory, all processes |
|---|---|---|---|
| from a fresh clone to `hello.apk`: tools, signing key, stubs, app | 0.95 s | 20 MiB | 549 MiB |
| `apps/hello` from scratch, both ABIs, clang | 0.48 s | 16 MiB | 537 MiB |
| the same, `-j1` | 4.18 s | 16 MiB | 176 MiB |
| the same, `-j1`, x86_64 only, clang | 2.31 s | 13 MiB | 173 MiB |
| the same, `-j1`, x86_64 only, GCC | 3.31 s | 20 MiB | 62 MiB |
| `apps/hello` after `make clean`, both ABIs | 0.15 s | 12 MiB | 248 MiB |
| `apps/hello` after a change to `main.c`, both ABIs | 0.11 s | 9 MiB | 245 MiB |
| all 18 apps from scratch, both ABIs: `make apps` | 1.37 s | 16 MiB | 532 MiB |
| `make apps` after a change to `capk.h` | 1.35 s | 16 MiB | 545 MiB |
| `make apps` with nothing to do | 0.05 s | 1 MiB | 16 MiB |

| size | |
|---|---|
| `hello.apk`, both ABIs | 95.9 KB |
| its `libmain.so`, arm64-v8a | 32.7 KB |
| its `libmain.so`, x86_64 | 31.9 KB |
| Android headers and symbol lists (`platform/`, in the repo) | 173 KB |
| built tools, stub libraries and compiled runtime (`bin/`) | 1313 KB |

Nothing is downloaded beyond the compiler, `make` and `adb`.
