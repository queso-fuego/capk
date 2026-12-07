#!/usr/bin/env python3
"""check-apk: verify a capk-built APK independently of capk's own C tools.

    scripts/check-apk.py [-q] app.apk [more.apk ...]

Checks, using only Python's zipfile/hashlib/struct and the `cryptography` package:
  zip       every entry STORED, CRCs match, .so data 16 KiB aligned, others 4-byte aligned
  v2 sig    APK Signing Block found, chunked SHA-256 content digest recomputed and
            compared, signature over signed-data verified with the embedded public
            key, certificate key == signer key
  manifest  binary XML decodes; package set; hasCode=false; NativeActivity + lib_name
  elf       lib/arm64-v8a/libmain.so is AArch64 ET_DYN, PT_LOAD aligned >= 16 KiB,
            exports ANativeActivity_onCreate, DT_NEEDED only platform NDK libs

Exit status 0 if every APK passes, 1 otherwise.
"""
import hashlib
import struct
import sys
import zipfile

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, padding, rsa

NDK_LIBS = {"libandroid.so", "liblog.so", "libm.so", "libc.so", "libdl.so",
            "libEGL.so", "libGLESv2.so", "libGLESv3.so", "libvulkan.so",
            "libaaudio.so", "libOpenSLES.so", "libjnigraphics.so", "libz.so",
            "libmediandk.so", "libcamera2ndk.so", "libnativewindow.so", "libsync.so"}


class Fail(Exception):
    pass


def need(cond, msg):
    if not cond:
        raise Fail(msg)


# ------------------------------------------------------------------ zip

def check_zip(data, zf):
    infos = zf.infolist()
    need(infos, "zip has no entries")
    bad = zf.testzip()
    need(bad is None, f"CRC mismatch in {bad}")
    for i in infos:
        need(i.compress_type == zipfile.ZIP_STORED, f"{i.filename}: not STORED")
        # data offset = local header + 30 + name + extra (from the *local* header)
        lh = i.header_offset
        need(data[lh:lh + 4] == b"PK\x03\x04", f"{i.filename}: bad local header")
        nlen, xlen = struct.unpack_from("<HH", data, lh + 26)
        off = lh + 30 + nlen + xlen
        align = 16384 if i.filename.endswith(".so") else 4
        need(off % align == 0, f"{i.filename}: data at {off} not {align}-aligned")
    return f"{len(infos)} entries, aligned"


# ------------------------------------------------------------------ v2 signature

def find_eocd(data):
    i = data.rfind(b"PK\x05\x06", max(0, len(data) - 65557))
    need(i >= 0, "no end of central directory")
    return i


def chunked_digest(parts):
    chunks = []
    for p in parts:
        for o in range(0, len(p), 1 << 20):
            c = p[o:o + (1 << 20)]
            chunks.append(hashlib.sha256(b"\xa5" + struct.pack("<I", len(c)) + c).digest())
    return hashlib.sha256(b"\x5a" + struct.pack("<I", len(chunks)) + b"".join(chunks)).digest()


def lp(buf, off):
    """length-prefixed (uint32) slice -> (bytes, next offset)"""
    n, = struct.unpack_from("<I", buf, off)
    need(off + 4 + n <= len(buf), "length prefix overruns buffer")
    return buf[off + 4:off + 4 + n], off + 4 + n


def lp_seq(buf):
    out, o = [], 0
    while o < len(buf):
        item, o = lp(buf, o)
        out.append(item)
    return out


SIG_ALGOS = {  # id -> (kind, hash)
    0x0101: ("rsa-pss", hashes.SHA256()), 0x0102: ("rsa-pss", hashes.SHA512()),
    0x0103: ("rsa-pkcs1", hashes.SHA256()), 0x0104: ("rsa-pkcs1", hashes.SHA512()),
    0x0201: ("ecdsa", hashes.SHA256()), 0x0202: ("ecdsa", hashes.SHA512()),
}


def verify_sig(pub, algo, sig, msg):
    kind, h = SIG_ALGOS[algo]
    if kind == "rsa-pkcs1":
        pub.verify(sig, msg, padding.PKCS1v15(), h)
    elif kind == "rsa-pss":
        pub.verify(sig, msg, padding.PSS(padding.MGF1(h), h.digest_size), h)
    else:
        pub.verify(sig, msg, ec.ECDSA(h))


def check_v2(data):
    eocd = find_eocd(data)
    cd_size, cd_off = struct.unpack_from("<II", data, eocd + 12)
    need(cd_off + cd_size == eocd, "central directory not directly before EOCD")
    need(data[cd_off - 16:cd_off] == b"APK Sig Block 42", "no APK Signing Block")
    size2, = struct.unpack_from("<Q", data, cd_off - 24)
    blk = cd_off - size2 - 8
    need(blk >= 0, "signing block size out of range")
    size1, = struct.unpack_from("<Q", data, blk)
    need(size1 == size2, "signing block sizes disagree")

    pairs, o, v2 = {}, blk + 8, None
    while o < cd_off - 24:
        n, = struct.unpack_from("<Q", data, o)
        pid, = struct.unpack_from("<I", data, o + 8)
        pairs[pid] = data[o + 12:o + 8 + n]
        o += 8 + n
    need(o == cd_off - 24, "signing block pairs misaligned")
    v2 = pairs.get(0x7109871A)
    need(v2 is not None, "no v2 signature scheme block")

    signers = lp_seq(lp(v2, 0)[0])
    need(len(signers) == 1, f"expected 1 signer, got {len(signers)}")
    signer = signers[0]
    signed, o = lp(signer, 0)
    sigs, o = lp(signer, o)
    pubkey_der, o = lp(signer, o)

    digests_seq, so = lp(signed, 0)
    certs_seq, so = lp(signed, so)
    digests = {struct.unpack_from("<I", d)[0]: lp(d, 4)[0] for d in lp_seq(digests_seq)}
    certs = lp_seq(certs_seq)
    need(certs, "no certificates")

    pub = serialization.load_der_public_key(pubkey_der)
    cert = x509.load_der_x509_certificate(certs[0])
    need(cert.public_key().public_bytes(serialization.Encoding.DER,
         serialization.PublicFormat.SubjectPublicKeyInfo) == pubkey_der,
         "certificate public key != signer public key")

    sig_list = [(struct.unpack_from("<I", s)[0], lp(s, 4)[0]) for s in lp_seq(sigs)]
    need(sig_list, "no signatures")
    for algo, sig in sig_list:
        need(algo in SIG_ALGOS, f"unknown signature algorithm 0x{algo:04x}")
        try:
            verify_sig(pub, algo, sig, signed)
        except Exception:
            raise Fail(f"signature (algo 0x{algo:04x}) does not verify")
        need(algo in digests, f"no digest for algo 0x{algo:04x}")

    # recompute content digest; in the EOCD copy the CD offset points at the sig block
    eocd_copy = bytearray(data[eocd:])
    struct.pack_into("<I", eocd_copy, 16, blk)
    for algo, want in digests.items():
        need(SIG_ALGOS.get(algo, (0, hashes.SHA256()))[1].name == "sha256",
             f"digest algo 0x{algo:04x} not supported by checker")
        got = chunked_digest([data[:blk], data[cd_off:eocd], bytes(eocd_copy)])
        need(got == want, "content digest mismatch (APK modified after signing?)")

    kbits = pub.key_size if isinstance(pub, (rsa.RSAPublicKey, ec.EllipticCurvePublicKey)) else 0
    return f"v2 ok, {len(sig_list)} sig, key {kbits} bits, cert {cert.subject.rfc4514_string()}"


# ------------------------------------------------------------------ binary XML

ANDROID_NS = "http://schemas.android.com/apk/res/android"


def decode_axml(b):
    """-> list of (tag, {attr_name: value}) for every start element"""
    need(struct.unpack_from("<HH", b, 0) == (0x0003, 8), "not a binary XML file")
    need(struct.unpack_from("<I", b, 4)[0] == len(b), "XML chunk size != file size")
    strings, elems, o = [], [], 8
    while o < len(b):
        ctype, hsize, csize = struct.unpack_from("<HHI", b, o)
        need(csize >= 8 and o + csize <= len(b), f"bad chunk at {o}")
        if ctype == 0x0001:  # string pool
            n, _styles, flags, sstart, _ = struct.unpack_from("<IIIII", b, o + 8)
            utf8 = flags & 0x100
            for k in range(n):
                so = o + sstart + struct.unpack_from("<I", b, o + hsize + 4 * k)[0]
                if utf8:
                    so += 2 if b[so] & 0x80 else 1           # utf-16 length
                    ln = b[so]; so += 1
                    if ln & 0x80:
                        ln = ((ln & 0x7f) << 8) | b[so]; so += 1
                    strings.append(b[so:so + ln].decode("utf-8"))
                else:
                    ln, = struct.unpack_from("<H", b, so); so += 2
                    if ln & 0x8000:
                        ln = ((ln & 0x7fff) << 16) | struct.unpack_from("<H", b, so)[0]; so += 2
                    strings.append(b[so:so + 2 * ln].decode("utf-16-le"))
        elif ctype == 0x0102:  # start element
            ext = o + hsize
            _ns, name, astart, asize, acount = struct.unpack_from("<iiHHH", b, ext)
            attrs = {}
            for k in range(acount):
                ao = ext + astart + k * asize
                ans, aname, raw, _sz, _r, dtype, dval = struct.unpack_from("<iiiHBBI", b, ao)
                key = ("android:" if ans >= 0 and strings[ans] == ANDROID_NS else "") + strings[aname]
                if dtype == 0x03:
                    val = strings[dval]
                elif dtype == 0x12:
                    val = dval != 0
                elif dtype in (0x10, 0x11):
                    val = dval
                else:
                    val = strings[raw] if raw >= 0 else (dtype, dval)
                attrs[key] = val
            elems.append((strings[name], attrs))
        o += csize
    return elems


def check_manifest(zf):
    elems = decode_axml(zf.read("AndroidManifest.xml"))
    by = {}
    for tag, attrs in elems:
        by.setdefault(tag, []).append(attrs)
    need("manifest" in by, "no <manifest>")
    pkg = by["manifest"][0].get("package")
    need(isinstance(pkg, str) and "." in pkg, f"bad package {pkg!r}")
    app = by.get("application", [{}])[0]
    need(app.get("android:hasCode") is False, "application hasCode is not false")
    acts = [a for a in by.get("activity", []) if a.get("android:name") == "android.app.NativeActivity"]
    need(acts, "no android.app.NativeActivity activity")
    libs = [m.get("android:value") for m in by.get("meta-data", [])
            if m.get("android:name") == "android.app.lib_name"]
    need(libs == ["main"], f"android.app.lib_name = {libs}, want ['main']")
    need(any(a.get("android:name") == "android.intent.action.MAIN" for a in by.get("action", [])),
         "no MAIN intent action")
    sdk = by.get("uses-sdk", [{}])[0]
    return f"package {pkg}, minSdk {sdk.get('android:minSdkVersion')}, target {sdk.get('android:targetSdkVersion')}"


# ------------------------------------------------------------------ ELF

def check_elf(so):
    need(so[:4] == b"\x7fELF" and so[4] == 2 and so[5] == 1, "not a 64-bit LE ELF")
    e_type, e_machine = struct.unpack_from("<HH", so, 16)
    need(e_type == 3, "not ET_DYN")
    need(e_machine == 183, f"e_machine {e_machine}, want AArch64 (183)")
    phoff, = struct.unpack_from("<Q", so, 32)
    phentsize, phnum = struct.unpack_from("<HH", so, 54)
    loads, dyn = [], None
    for k in range(phnum):
        p_type, _f, p_off, p_vaddr, _pa, p_filesz, _m, p_align = struct.unpack_from(
            "<IIQQQQQQ", so, phoff + k * phentsize)
        if p_type == 1:
            loads.append((p_off, p_vaddr, p_filesz, p_align))
        elif p_type == 2:
            dyn = (p_off, p_filesz)
    need(loads, "no PT_LOAD")
    for _off, _va, _sz, al in loads:
        need(al >= 16384, f"PT_LOAD align {al} < 16384 (16 KiB page devices)")
    need(dyn, "no PT_DYNAMIC")

    def v2o(va):  # virtual address -> file offset
        for off, vaddr, sz, _ in loads:
            if vaddr <= va < vaddr + sz:
                return va - vaddr + off
        raise Fail(f"vaddr {va:#x} not in a PT_LOAD")

    d = {}
    needed = []
    for o in range(dyn[0], dyn[0] + dyn[1], 16):
        tag, val = struct.unpack_from("<qQ", so, o)
        if tag == 0:
            break
        if tag == 1:
            needed.append(val)
        d.setdefault(tag, val)
    strtab, symtab = v2o(d[5]), v2o(d[6])

    def cstr(o):
        return so[o:so.index(b"\0", o)].decode()

    libs = [cstr(strtab + n) for n in needed]
    extra = set(libs) - NDK_LIBS
    need(not extra, f"DT_NEEDED outside the NDK: {sorted(extra)}")

    # .dynsym extent from the section headers (kept by -s, which drops only .symtab)
    shoff, = struct.unpack_from("<Q", so, 40)
    shentsize, shnum = struct.unpack_from("<HH", so, 58)
    nsyms = 0
    for k in range(shnum):
        sh_type, = struct.unpack_from("<I", so, shoff + k * shentsize + 4)
        if sh_type == 11:  # SHT_DYNSYM
            sh_off, sh_size = struct.unpack_from("<QQ", so, shoff + k * shentsize + 24)
            need(sh_off == symtab, ".dynsym section != DT_SYMTAB")
            nsyms = sh_size // 24
    need(nsyms, "no .dynsym section")
    exported = []
    for k in range(1, nsyms):
        st_name, st_info, _o, st_shndx = struct.unpack_from("<IBBH", so, symtab + 24 * k)
        if st_shndx != 0 and st_info >> 4 in (1, 2):  # GLOBAL/WEAK, defined
            exported.append(cstr(strtab + st_name))
    need("ANativeActivity_onCreate" in exported, "ANativeActivity_onCreate not exported")
    return f"aarch64, {len(so)} bytes, needs {','.join(libs)}, exports {len(exported)}"


# ------------------------------------------------------------------ main

def check(path):
    with open(path, "rb") as f:
        data = f.read()
    results = []
    with zipfile.ZipFile(path) as zf:
        for name, fn in (("zip", lambda: check_zip(data, zf)),
                         ("v2-sig", lambda: check_v2(data)),
                         ("manifest", lambda: check_manifest(zf)),
                         ("elf", lambda: check_elf(zf.read("lib/arm64-v8a/libmain.so")))):
            try:
                results.append((name, True, fn()))
            except Fail as e:
                results.append((name, False, str(e)))
            except Exception as e:  # malformed input: report, don't crash
                results.append((name, False, f"{type(e).__name__}: {e}"))
    return results


def main(argv):
    quiet = "-q" in argv
    paths = [a for a in argv if a != "-q"]
    if not paths:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    ok_all = True
    for p in paths:
        try:
            res = check(p)
        except (OSError, zipfile.BadZipFile) as e:
            res = [("open", False, str(e))]
        ok = all(r[1] for r in res)
        ok_all &= ok
        print(f"{'PASS' if ok else 'FAIL'} {p}")
        for name, good, msg in res:
            if not good or not quiet:
                print(f"  {'ok ' if good else 'BAD'} {name:9} {msg}")
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
