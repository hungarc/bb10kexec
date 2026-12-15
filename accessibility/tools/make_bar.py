#!/usr/bin/env python3
"""Fallback unsigned .bar packager (same layout as the TouchB10 reference bar).
Usage: make_bar.py OUT.bar   (run in project dir; needs AccessibilityBubble + icons/)"""
import base64, hashlib, sys, zipfile, datetime

def dig(b): return base64.urlsafe_b64encode(hashlib.sha512(b).digest()).decode().rstrip("=")
def ident(s): return base64.urlsafe_b64encode(hashlib.sha256(s.encode()).digest())[:27].decode()

out = sys.argv[1]
ver = "1.0.0.1"
files = {"native/bar-descriptor.xml": open("bar-descriptor.xml", "rb").read(),
         "native/AccessibilityBubble": open("AccessibilityBubble", "rb").read()}
for s in (90, 96, 110, 114, 144):
    files["native/icon_%d.png" % s] = open("icons/icon_%d.png" % s, "rb").read()
icons = ":".join("{%dx%d}native/icon_%d.png" % (s, s, s) for s in (90, 96, 110, 114, 144))
perms = "run_when_backgrounded,record_audio,access_shared"
m = ["Archive-Manifest-Version: 1.5", "Archive-Created-By: BlackBerry BAR Packager (fallback)", "",
     "Package-Type: application", "Package-Author: Accessibility",
     "Package-Name: com.custom.bb10.accessibility", "Package-Id: " + ident("pkg-com.custom.bb10.accessibility"),
     "Package-Version: " + ver, "Package-Version-Id: " + ident("ver-" + ver),
     "Package-Architecture: armle-v7",
     "Package-Issue-Date: " + datetime.datetime.utcnow().strftime("%Y-%m-%dT%H:%M:%SZ"), "",
     "Application-Name: Accessibility", "Application-Id: " + ident("app-com.custom.bb10.accessibility"),
     "Application-Description: Floating bubble: volume and brightness control",
     "Application-Version: " + ver, "Application-Version-Id: " + ident("appver-" + ver),
     "Application-Requires-System: BlackBerry 10/10.3.1.0", "Application-Development-Mode: false", "",
     "Entry-Point-Name: Accessibility", "Entry-Point-Key: e1", "Entry-Point: app/native/AccessibilityBubble",
     "Entry-Point-Type: Qnx/Elf", "Entry-Point-Icon: " + icons, "Entry-Point-Orientation: auto",
     "Entry-Point-User-Actions: " + perms, "Entry-Point-System-Actions: run_native", ""]
for name, data in files.items():
    m += ["Archive-Asset-Name: " + name, "Archive-Asset-SHA-512-Digest: " + dig(data)]
    if name.endswith("AccessibilityBubble"): m.append("Archive-Asset-Type: Qnx/Elf")
    m.append("")
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("META-INF/MANIFEST.MF", "\n".join(m))
    for name, data in files.items():
        zi = zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0)); zi.compress_type = zipfile.ZIP_DEFLATED
        zi.external_attr = (0o755 if name.endswith("Bubble") else 0o644) << 16
        z.writestr(zi, data)
print("wrote", out)
