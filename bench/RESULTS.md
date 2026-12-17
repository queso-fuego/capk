# Build measurements

Made by `bench/run.sh` on 2026-12-17, at commit 74d581c.

- Machine: AMD Ryzen 9 5950X 16-Core Processor, 32 threads, 31 GiB RAM, x86_64, Alpine Linux v3.25
- Compilers: Alpine clang version 23.1.7; gcc (Alpine 15.2.0) 15.2.0

Time is the median wall clock of 9 runs, with the files already in the disk cache. Memory is the
resident size of the largest single process, not the sum over parallel ones.

| build | time | peak memory |
|---|---|---|
| from a fresh clone to `hello.apk`: tools, signing key, stubs, app; `-j32` | 1.29 s | 179 MiB |
| `apps/hello`, clean, both ABIs, clang | 4.26 s | 179 MiB |
| the same, `-j32` | 0.65 s | 179 MiB |
| `apps/hello`, clean, x86_64 only, clang | 2.38 s | 177 MiB |
| `apps/hello`, clean, x86_64 only, GCC | 3.36 s | 54 MiB |
| `apps/hello`, both ABIs, after a change to `main.c` | 0.19 s | 174 MiB |
| all 18 apps, clean, both ABIs, one after another, `-j32` each | 12.26 s | 225 MiB |

| size | |
|---|---|
| `hello.apk`, both ABIs | 95.9 KB |
| its `libmain.so`, arm64-v8a | 32.7 KB |
| its `libmain.so`, x86_64 | 31.9 KB |
| Android headers and symbol lists (`platform/`, in the repo) | 173 KB |
| built tools and stub libraries (`bin/`) | 611 KB |

Nothing is downloaded beyond the compiler, `make` and `adb`.
