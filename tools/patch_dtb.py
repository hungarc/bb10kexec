#!/usr/bin/env python3
"""patch_dtb.py - prepare passport.dtb for the BB10 -> Linux kexec boot.

 1. Disable the internal eMMC controller (status = "disabled") so Linux can
    never touch BB10's storage. The SD-card controller is never modified.
 2. Keep the display alive: append `clk_ignore_unused` (and friends) to
    /chosen/bootargs so Linux does not gate the MDSS / multimedia bus clocks
    that QNX left running, and report the MDSS nodes (never disabled).

Pure Python 3, no dtc needed. Reads and re-serialises the whole tree, so the
output is a clean v17 FDT whose strings block is last (what fdt_min.h needs
to grow /chosen later in bb10_kexec.c).

  patch_dtb.py passport.dtb --list                    # show what it found
  patch_dtb.py passport.dtb -o passport_patched.dtb   # auto-detect eMMC
  patch_dtb.py passport.dtb --emmc-node /soc/sdhci@f9824900 -o out.dtb
"""
import argparse, struct, sys, shutil, os

MAGIC = 0xD00DFEED
BEGIN, END_NODE, PROP, NOP, END = 1, 2, 3, 4, 9
SDHC_COMPAT = ("sdhci", "sdcc", "sdhc", "mmc")
MDSS_COMPAT = ("mdss", "mdp", "dsi", "mdss-dsi")


class Node:
    def __init__(self, name):
        self.name, self.props, self.children = name, [], []   # props: [name, bytes]

    def get(self, k):
        for n, v in self.props:
            if n == k:
                return v
        return None

    def has(self, k):
        return self.get(k) is not None

    def set(self, k, v):
        for p in self.props:
            if p[0] == k:
                p[1] = v
                return
        self.props.append([k, v])

    def strs(self, k):
        v = self.get(k)
        return [] if v is None else [s.decode("latin1") for s in v.split(b"\0") if s]

    def child(self, name):
        for c in self.children:
            if c.name == name or c.name.split("@")[0] == name:
                return c
        return None


def parse(blob):
    if len(blob) < 40 or struct.unpack(">I", blob[:4])[0] != MAGIC:
        raise ValueError("not a flattened device tree (bad magic)")
    (_, total, off_st, off_str, off_rsv, ver, lastc, bootcpu, sz_str, sz_st) = struct.unpack(">10I", blob[:40])
    if ver < 17:
        raise ValueError("FDT version %d < 17 not supported" % ver)
    rsv, p = [], off_rsv
    while True:
        a, s = struct.unpack(">QQ", blob[p:p + 16]); p += 16
        if a == 0 and s == 0:
            break
        rsv.append((a, s))
    strings = blob[off_str:off_str + sz_str]
    p, end, stack, root = off_st, off_st + sz_st, [], None
    while p < end:
        tok = struct.unpack(">I", blob[p:p + 4])[0]; p += 4
        if tok == BEGIN:
            z = blob.index(b"\0", p)
            n = Node(blob[p:z].decode("latin1")); p = (z + 4) & ~3
            if stack:
                stack[-1].children.append(n)
            else:
                root = n
            stack.append(n)
        elif tok == END_NODE:
            stack.pop()
        elif tok == PROP:
            ln, no = struct.unpack(">II", blob[p:p + 8]); p += 8
            nm = strings[no:strings.index(b"\0", no)].decode("latin1")
            stack[-1].props.append([nm, bytes(blob[p:p + ln])]); p = (p + ln + 3) & ~3
        elif tok == NOP:
            pass
        elif tok == END:
            break
        else:
            raise ValueError("bad token %#x at %#x" % (tok, p - 4))
    return root, rsv, bootcpu


def serialise(root, rsv, bootcpu):
    st, strs, offs = bytearray(), bytearray(), {}

    def s_off(n):
        if n not in offs:
            offs[n] = len(strs); strs.extend(n.encode("latin1") + b"\0")
        return offs[n]

    def emit(n):
        nm = n.name.encode("latin1") + b"\0"
        st.extend(struct.pack(">I", BEGIN) + nm + b"\0" * (-len(nm) % 4))
        for k, v in n.props:
            st.extend(struct.pack(">III", PROP, len(v), s_off(k)) + v + b"\0" * (-len(v) % 4))
        for c in n.children:
            emit(c)
        st.extend(struct.pack(">I", END_NODE))

    emit(root)
    st.extend(struct.pack(">I", END))
    rs = b"".join(struct.pack(">QQ", a, s) for a, s in rsv) + b"\0" * 16
    off_rsv = 40
    off_st = off_rsv + len(rs)
    off_str = off_st + len(st)
    total = off_str + len(strs)                     # strings block is LAST, no padding
    hdr = struct.pack(">10I", MAGIC, total, off_st, off_str, off_rsv, 17, 16, bootcpu, len(strs), len(st))
    return hdr + rs + bytes(st) + bytes(strs)


def walk(n, path=""):
    p = path + "/" + n.name if n.name else path
    yield p or "/", n
    for c in n.children:
        yield from walk(c, p)


def reg_base(n):
    v = n.get("reg")
    if v and len(v) >= 4:
        return struct.unpack(">I", v[:4])[0] if len(v) < 16 or True else 0
    return None


def classify(n):
    """-> ('emmc'|'sd'|None, reason)"""
    comp = " ".join(n.strs("compatible")).lower()
    if not any(k in comp for k in SDHC_COMPAT) or "pwrseq" in comp:
        return None, ""
    base = (n.name.split("@")[1] if "@" in n.name else "").lower()
    why = []
    for k in ("non-removable", "qcom,nonremovable", "mmc-hs200-1_8v", "mmc-hs400-1_8v", "cap-mmc-highspeed"):
        if n.has(k):
            why.append(k)
    bw = n.get("bus-width") or n.get("qcom,bus-width")
    if bw and len(bw) == 4 and struct.unpack(">I", bw)[0] == 8:
        why.append("bus-width=8")
    if base in ("f9824900", "f9824000", "7824900"):           # MSM8974 SDC1 = eMMC slot
        why.append("addr " + base + " (SDC1)")
    sd = [k for k in ("cd-gpios", "cd-gpio", "qcom,cd-gpio", "broken-cd") if n.has(k)]
    if sd and not why:
        return "sd", ",".join(sd)
    if base in ("f98a4900", "f98a4000") and not why:
        return "sd", "addr %s (SDC2)" % base
    if why:
        return "emmc", ", ".join(why)
    return None, "undecided (no emmc/sd markers)"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("dtb")
    ap.add_argument("-o", "--output")
    ap.add_argument("--list", action="store_true", help="only list MMC / MDSS nodes")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--emmc-node", action="append", default=[], help="explicit node path to disable (repeatable)")
    ap.add_argument("--bootarg", action="append", default=None,
                    help="word to append to bootargs if missing (default: clk_ignore_unused pd_ignore_unused maxcpus=1)")
    ap.add_argument("--no-bootargs", action="store_true")
    a = ap.parse_args()

    blob = open(a.dtb, "rb").read()
    root, rsv, bootcpu = parse(blob)
    nodes = dict(walk(root))

    print("== MMC/SDHCI nodes ==")
    emmc = []
    for path, n in nodes.items():
        kind, why = classify(n)
        if kind:
            print("  %-5s %-40s %s  status=%s" % (kind.upper(), path, why, (n.strs("status") or ["(none)"])[0]))
            if kind == "emmc":
                emmc.append(path)
    print("== MDSS / display nodes ==")
    for path, n in nodes.items():
        comp = " ".join(n.strs("compatible")).lower()
        if any(k in comp for k in MDSS_COMPAT) or "mdss" in n.name:
            print("  %-48s status=%s" % (path, (n.strs("status") or ["okay(default)"])[0]))
    if a.list:
        return 0

    targets = a.emmc_node or emmc
    for t in targets:
        if t not in nodes:
            sys.exit("ERROR: node %s not in DTB (use --list)" % t)
    if not targets:
        sys.exit("ERROR: no eMMC controller auto-detected; refusing to guess. Re-run with --list, then --emmc-node <path>.")
    sd_hit = [t for t in targets if classify(nodes[t])[0] == "sd"]
    if sd_hit:
        sys.exit("ERROR: %s looks like the SD slot - refusing to disable it" % sd_hit)

    for t in targets:
        nodes[t].set("status", b"disabled\0")
        print("PATCH: %s status = \"disabled\"" % t)

    if not a.no_bootargs:
        words = a.bootarg or ["clk_ignore_unused", "pd_ignore_unused", "maxcpus=1"]
        ch = root.child("chosen")
        if ch is None:
            ch = Node("chosen"); root.children.append(ch)
        cur = (ch.get("bootargs") or b"").rstrip(b"\0").decode("latin1")
        have = cur.split()
        add = [w for w in words if w not in have]
        if add:
            ch.set("bootargs", (" ".join([cur] * bool(cur) + add)).encode("latin1") + b"\0")
        print("PATCH: /chosen/bootargs = %r" % ch.strs("bootargs")[0])

    out = serialise(root, rsv, bootcpu)
    parse(out)  # self-check: must re-parse
    print("size %d -> %d bytes" % (len(blob), len(out)))
    if a.dry_run:
        print("(dry-run: nothing written)"); return 0
    dst = a.output or a.dtb
    if dst == a.dtb and not os.path.exists(a.dtb + ".orig"):
        shutil.copy2(a.dtb, a.dtb + ".orig")
    open(dst, "wb").write(out)
    print("wrote", dst)
    return 0


if __name__ == "__main__":
    sys.exit(main())
