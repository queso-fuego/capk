#!/usr/bin/python3 -I
"""Fetch only the arm64 sysroot pieces out of the NDK zip, using HTTP range
requests (no full ~650 MB download).

  scripts/get-sysroot.py [--api 29] [--dry-run] [DEST]   (DEST defaults to ./sysroot)

Extracts:
  sysroot/usr/include/**                (minus other-arch subdirs)
  sysroot/usr/lib/aarch64-linux-android/<api>/*   (crt*.o, libc/libandroid/... stubs)
  lib/clang/*/lib/linux/libclang_rt.builtins-aarch64-android.a -> DEST/clang-rt/
"""
import argparse, io, os, re, shutil, sys, urllib.request, zipfile

NDK = "android-ndk-r27c"
URL = f"https://dl.google.com/android/repository/{NDK}-linux.zip"
BLOCK = 1 << 20
OTHER_ARCH = ("arm-linux-androideabi", "i686-linux-android", "x86_64-linux-android",
              "riscv64-linux-android")


class RangeFile(io.RawIOBase):
    """Read-only, seekable view of a remote file, fetched in cached 1 MiB blocks."""

    def __init__(self, url):
        self.url, self.pos, self.cache, self.fetched = url, 0, {}, 0
        req = urllib.request.Request(url, method="HEAD")
        with urllib.request.urlopen(req) as r:
            self.size = int(r.headers["Content-Length"])

    def _block(self, i):
        if i not in self.cache:
            lo = i * BLOCK
            hi = min(lo + BLOCK, self.size) - 1
            req = urllib.request.Request(self.url, headers={"Range": f"bytes={lo}-{hi}"})
            with urllib.request.urlopen(req) as r:
                if r.status != 206:
                    sys.exit("server does not support range requests")
                self.cache[i] = r.read()
            self.fetched += hi - lo + 1
            print(f"\r  downloaded {self.fetched >> 20} MiB", end="", file=sys.stderr, flush=True)
        return self.cache[i]

    def readable(self): return True
    def seekable(self): return True
    def tell(self): return self.pos

    def seek(self, off, whence=0):
        self.pos = off if whence == 0 else self.pos + off if whence == 1 else self.size + off
        return self.pos

    def readinto(self, b):
        n = min(len(b), self.size - self.pos)
        if n <= 0:
            return 0
        out, p = bytearray(), self.pos
        while len(out) < n:
            blk = self._block(p // BLOCK)
            o = p % BLOCK
            chunk = blk[o:o + n - len(out)]
            out += chunk
            p += len(chunk)
        b[:n] = out
        self.pos += n
        return n


def wanted(name, api):
    m = re.match(rf"{NDK}/toolchains/llvm/prebuilt/[^/]+/(.*)$", name)
    if not m or name.endswith("/"):
        return None
    rel = m.group(1)
    if rel.startswith("sysroot/usr/include/"):
        sub = rel[len("sysroot/usr/include/"):].split("/")[0]
        return None if sub in OTHER_ARCH else rel[len("sysroot/"):]
    if rel.startswith(f"sysroot/usr/lib/aarch64-linux-android/{api}/"):
        return rel[len("sysroot/"):]
    if re.match(r"lib/clang/[^/]+/lib/linux/libclang_rt\.builtins-aarch64-android\.a$", rel):
        return "clang-rt/" + os.path.basename(rel)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dest", nargs="?", default="sysroot")
    ap.add_argument("--api", default="29")
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args()

    rf = RangeFile(URL)
    print(f"{URL}: {rf.size >> 20} MiB total", file=sys.stderr)
    z = zipfile.ZipFile(io.BufferedReader(rf, buffer_size=BLOCK))
    picks = [(i, wanted(i.filename, a.api)) for i in z.infolist()]
    picks = [(i, d) for i, d in picks if d]
    comp = sum(i.compress_size for i, _ in picks)
    full = sum(i.file_size for i, _ in picks)
    print(f"\n  {len(picks)} files, {comp >> 20} MiB compressed, {full >> 20} MiB extracted",
          file=sys.stderr)
    if a.dry_run:
        return
    for i, d in picks:
        path = os.path.join(a.dest, d)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with z.open(i) as src, open(path, "wb") as dst:
            shutil.copyfileobj(src, dst)
    print(f"\n  done: {a.dest} (downloaded {rf.fetched >> 20} MiB of {rf.size >> 20})",
          file=sys.stderr)


if __name__ == "__main__":
    main()
