#!/usr/bin/env python3
"""pack_sd_boot.py - build output/boot_android/ for the Passport SD dual-boot.

 1. unpack rom_input/boot.img -> zImage, passport.dtb, ramdisk.img
 2. patch the ramdisk: add /sbin/mount_loop_boot, call it from `on fs`,
    disable fstab entries for /system /data /cache (we loop-mount them)
 3. create userdata.img (ext4) and cache.img (ext4) if missing
 4. collect the 7 files in output/boot_android/
"""
import argparse, gzip, os, shutil, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FDT_MAGIC = b"\xd0\x0d\xfe\xed"
MARK = "# bb10-kexec-patched"


def log(*a): print("[pack]", *a)
def die(msg, code=2): print("[pack] ERROR:", msg, file=sys.stderr); sys.exit(code)


# ------------------------------------------------------------ boot.img ----
def unpack_bootimg(path):
    d = open(path, "rb").read()
    if d[:8] != b"ANDROID!":
        die("%s is not an Android boot image (no ANDROID! magic)" % path)
    f = struct.unpack_from("<9I", d, 8)
    ver = f[8] if f[8] <= 4 else 0              # header_version (old QCOM: dt_size here)
    if ver >= 3:                                # v3/v4: fixed 4096 page, no second/dtb
        ks, rs = struct.unpack_from("<II", d, 8)
        page = 4096
        al = lambda n: (n + page - 1) // page * page
        kernel = d[page:page + ks]; ramdisk = d[page + al(ks):page + al(ks) + rs]
        cmdline = d[44:44 + 1536].split(b"\0")[0].decode("latin1")
        log("boot.img v%d: kernel=%d ramdisk=%d" % (ver, ks, rs))
        return kernel, ramdisk, b""
    ks, ka, rs, ra, ss, sa, ta, page, f40 = f
    dt_size = f40 if f40 > 4 else 0
    cmdline = d[64:64 + 512].split(b"\0")[0].decode("latin1")
    al = lambda n: (n + page - 1) // page * page
    off = page
    kernel = d[off:off + ks]; off += al(ks)
    ramdisk = d[off:off + rs]; off += al(rs)
    second = d[off:off + ss]; off += al(ss)
    dtbo = 0
    if ver >= 1:
        dtbo = struct.unpack_from("<I", d, 1632)[0]; off += al(dtbo)
    if ver >= 2:
        dt_size = struct.unpack_from("<I", d, 1648)[0]
    dt = d[off:off + dt_size] if dt_size else b""
    log("boot.img v%d: kernel=%d ramdisk=%d second=%d recovery_dtbo=%d dtb=%d page=%d"
        % (ver, ks, rs, ss, dtbo, dt_size, page))
    log("cmdline (informational; put bootargs in the DTB /chosen): %s" % cmdline)
    return kernel, ramdisk, dt


def fdt_blobs(buf, start=0):
    """Yield (offset, bytes) for every plausible FDT in buf."""
    i = buf.find(FDT_MAGIC, start)
    while i != -1:
        if i + 8 <= len(buf):
            tot = struct.unpack_from(">I", buf, i + 4)[0]
            if 64 < tot <= len(buf) - i:
                yield i, buf[i:i + tot]
        i = buf.find(FDT_MAGIC, i + 1)


def pick(blobs, index):
    if not blobs: return None
    if index is not None: return blobs[index]
    for b in blobs:
        low = b.lower()
        if b"passport" in low or b"wseries" in low or b"blackberry" in low:
            return b
    if len(blobs) > 1:
        log("WARNING: %d DTBs, none mentions Passport/wseries - using #0. Use --dtb-index N." % len(blobs))
    return blobs[0]


def qcdt_blobs(dt):
    ver, n = struct.unpack_from("<II", dt, 4)
    esz = {1: 20, 2: 24, 3: 40}.get(ver)
    if not esz: die("unsupported QCDT version %d" % ver)
    out, seen = [], set()
    for k in range(n):
        o = 12 + k * esz
        off, size = struct.unpack_from("<II", dt, o + esz - 8)
        if (off, size) not in seen:
            seen.add((off, size)); out.append(dt[off:off + size])
    return out


def extract_dtb(kernel, dt, index):
    if dt[:4] == b"QCDT":
        blobs = qcdt_blobs(dt); log("QCDT with %d unique DTBs" % len(blobs))
        return kernel, pick(blobs, index)
    if dt[:4] == FDT_MAGIC:                       # v2 dtb section: one or more FDTs
        blobs = [x for _, x in fdt_blobs(dt)]
        log("%d DTB(s) in dtb section" % len(blobs))
        return kernel, pick(blobs, index)
    found = list(fdt_blobs(kernel))
    if not found: die("no DTB in boot.img (neither dt section nor appended to zImage)")
    cut = found[0][0]
    log("DTB appended to zImage (%d found): stripping so /chosen patching takes effect" % len(found))
    return kernel[:cut], pick([b for _, b in found], index)


# --------------------------------------------------------------- cpio ----
def read_cpio(buf):
    ents, p = [], 0
    while True:
        h = buf[p:p + 110]
        if h[:6] != b"070701": die("ramdisk is not a newc cpio archive")
        f = [int(h[6 + 8 * i:14 + 8 * i], 16) for i in range(13)]
        ino, mode, uid, gid, nlink, mtime, fsz, dmaj, dmin, rmaj, rmin, nsz, _ = f
        name = buf[p + 110:p + 110 + nsz - 1].decode("utf8", "surrogateescape")
        p = (p + 110 + nsz + 3) & ~3
        data = buf[p:p + fsz]; p = (p + fsz + 3) & ~3
        if name == "TRAILER!!!": return ents
        ents.append(dict(ino=ino, mode=mode, uid=uid, gid=gid, nlink=nlink, mtime=mtime,
                         dmaj=dmaj, dmin=dmin, rmaj=rmaj, rmin=rmin, name=name, data=data))


def write_cpio(ents):
    out = bytearray()
    def emit(e):
        nm = e["name"].encode("utf8", "surrogateescape") + b"\0"
        out.extend(b"070701" + b"".join(b"%08X" % v for v in (
            e["ino"], e["mode"], e["uid"], e["gid"], e["nlink"], e["mtime"], len(e["data"]),
            e["dmaj"], e["dmin"], e["rmaj"], e["rmin"], len(nm), 0)))
        out.extend(nm); out.extend(b"\0" * ((-(110 + len(nm))) % 4))
        out.extend(e["data"]); out.extend(b"\0" * ((-len(e["data"])) % 4))
    for e in ents: emit(e)
    emit(dict(ino=0, mode=0, uid=0, gid=0, nlink=1, mtime=0, dmaj=0, dmin=0, rmaj=0, rmin=0,
              name="TRAILER!!!", data=b""))
    out.extend(b"\0" * ((-len(out)) % 512))
    return bytes(out)


def decompress(rd):
    if rd[:2] == b"\x1f\x8b": return gzip.decompress(rd)
    if rd[:4] in (b"\x02\x21\x4c\x18", b"\x04\x22\x4d\x18"):
        if not shutil.which("lz4"): die("ramdisk is LZ4 - install the `lz4` tool")
        return subprocess.run(["lz4", "-dc"], input=rd, capture_output=True, check=True).stdout
    if rd[:6] == b"070701": return rd
    die("unknown ramdisk compression (magic %r)" % rd[:4])


def patch_ramdisk(rd, loader):
    ents = read_cpio(decompress(rd))
    nxt = max(e["ino"] for e in ents) + 1
    byname = {e["name"]: e for e in ents}
    now = max(e["mtime"] for e in ents)

    if "sbin" not in byname:
        ents.append(dict(ino=nxt, mode=0o040755, uid=0, gid=0, nlink=2, mtime=now, dmaj=0, dmin=0,
                         rmaj=0, rmin=0, name="sbin", data=b"")); nxt += 1
    new = dict(ino=nxt, mode=0o100755, uid=0, gid=0, nlink=1, mtime=now, dmaj=0, dmin=0, rmaj=0,
               rmin=0, name="sbin/mount_loop_boot", data=open(loader, "rb").read())
    ents = [e for e in ents if e["name"] != new["name"]] + [new]
    log("added /sbin/mount_loop_boot (%d bytes)" % len(new["data"]))

    hook = "    exec - root root -- /sbin/mount_loop_boot\n"
    n_rc = n_fstab = 0
    for e in ents:
        base = os.path.basename(e["name"])
        if (e["mode"] & 0o170000) != 0o100000: continue
        if base == "init.rc":
            t = e["data"].decode("utf8", "replace")
            if MARK in t: continue
            lines, out, done = t.splitlines(True), [], False
            for ln in lines:
                out.append(ln)
                if not done and ln.split("#")[0].strip() == "on fs":
                    out.append(MARK + "\n"); out.append(hook); done = True
            if not done:
                out.append("\n%s\non fs\n%s" % (MARK, hook))
            e["data"] = "".join(out).encode("utf8"); n_rc += 1
        elif base.startswith("fstab.") and not base.endswith(".bak"):
            t = e["data"].decode("utf8", "replace")
            if MARK in t: continue
            out = []
            for ln in t.splitlines(True):
                f = ln.split()
                if f and not f[0].startswith("#") and len(f) > 1 and f[1] in ("/system", "/data", "/cache"):
                    out.append("# disabled by pack_sd_boot (loop-mounted): " + ln)
                else:
                    out.append(ln)
            e["data"] = (MARK + "\n" + "".join(out)).encode("utf8"); n_fstab += 1
    log("patched init.rc x%d, fstab x%d" % (n_rc, n_fstab))
    if not n_rc:
        log("WARNING: no init.rc inside the ramdisk (system-as-root?). "
            "mount_loop_boot is installed but NOT called - hook it from the init that ships in your ramdisk.")
    return gzip.compress(write_cpio(ents), 9)


# ------------------------------------------------------------- images ----
def ensure_raw(src, dst):
    with open(src, "rb") as f: magic = f.read(4)
    if magic == b"\x3a\xff\x26\xed":
        if not shutil.which("simg2img"):
            die("%s is an Android *sparse* image; loop mounting needs raw ext4. Install simg2img "
                "(android-sdk-libsparse-utils) and re-run." % src)
        log("converting sparse -> raw: %s" % os.path.basename(src))
        subprocess.run(["simg2img", src, dst], check=True)
    else:
        log("copying %s (%.1f MB)" % (os.path.basename(src), os.path.getsize(src) / 1e6))
        shutil.copyfile(src, dst)


def make_ext4(path, size_mb, label):
    if os.path.exists(path):
        log("%s already exists - keeping" % os.path.basename(path)); return
    mk = shutil.which("mke2fs") or shutil.which("mkfs.ext4") or "/usr/sbin/mke2fs"
    log("creating %s (%d MB ext4, sparse file)" % (os.path.basename(path), size_mb))
    with open(path, "wb") as f: f.truncate(size_mb * 1024 * 1024)
    cmd = [mk, "-t", "ext4", "-F", "-q", "-L", label, path]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode: die("mke2fs failed: " + r.stderr)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rom", default=os.path.join(ROOT, "rom_input"))
    ap.add_argument("--out", default=os.path.join(ROOT, "output", "boot_android"))
    ap.add_argument("--userdata-gb", type=float, default=8)
    ap.add_argument("--cache-mb", type=int, default=512)
    ap.add_argument("--dtb-index", type=int, default=None)
    ap.add_argument("--dry-run", action="store_true", help="check inputs + parse boot.img, write nothing")
    a = ap.parse_args()

    bootimg = os.path.join(a.rom, "boot.img")
    sysimg = os.path.join(a.rom, "system.img")
    loader = os.path.join(ROOT, "build", "mount_loop_boot")
    kx = os.path.join(ROOT, "build", "bb10_kexec")
    problems = []
    for label, pth in (("rom_input/boot.img", bootimg), ("rom_input/system.img", sysimg),
                       ("build/mount_loop_boot", loader)):
        ok = os.path.isfile(pth) and os.path.getsize(pth) > 0
        log("%-24s %s" % (label, "OK (%.1f MB)" % (os.path.getsize(pth) / 1e6) if ok else "MISSING"))
        if not ok: problems.append(label)
    log("%-24s %s" % ("build/bb10_kexec", "OK" if os.path.isfile(kx) else "MISSING (build with BB10 NDK: make kexec)"))
    if a.dry_run:
        if os.path.isfile(bootimg):
            k, r, dt = unpack_bootimg(bootimg)
            k, dtb = extract_dtb(k, dt, a.dtb_index)
            log("dry-run: zImage=%d dtb=%s ramdisk(compressed)=%d" % (len(k), len(dtb) if dtb else None, len(r)))
        log("dry-run done; missing inputs: %s" % (", ".join(problems) or "none"))
        return 1 if problems else 0
    if problems: die("missing required input(s): " + ", ".join(problems))
    os.makedirs(a.out, exist_ok=True)

    kernel, ramdisk, dt = unpack_bootimg(bootimg)
    kernel, dtb = extract_dtb(kernel, dt, a.dtb_index)
    if dtb is None: die("could not pick a DTB")
    open(os.path.join(a.out, "zImage"), "wb").write(kernel)
    open(os.path.join(a.out, "passport.dtb"), "wb").write(dtb)
    log("zImage %d bytes, passport.dtb %d bytes" % (len(kernel), len(dtb)))
    open(os.path.join(a.out, "ramdisk.img"), "wb").write(patch_ramdisk(ramdisk, loader))

    ensure_raw(sysimg, os.path.join(a.out, "system.img"))
    make_ext4(os.path.join(a.out, "userdata.img"), int(a.userdata_gb * 1024), "userdata")
    make_ext4(os.path.join(a.out, "cache.img"), a.cache_mb, "cache")
    if a.userdata_gb > 3.9:
        log("NOTE: a FAT32 SD card cannot hold a file > 4 GB. Use exFAT/ext4 or run with --userdata-gb 3.9")

    if os.path.exists(kx): shutil.copy2(kx, os.path.join(a.out, "bb10_kexec"))
    else: log("WARNING: build/bb10_kexec missing - build it with the BB10 NDK: make kexec")

    want = "bb10_kexec zImage passport.dtb ramdisk.img system.img userdata.img cache.img".split()
    miss = [w for w in want if not os.path.exists(os.path.join(a.out, w))]
    log("output:", a.out)
    log("missing: %s" % (", ".join(miss) if miss else "none - all 7 files present"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
