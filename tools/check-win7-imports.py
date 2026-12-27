#!/usr/bin/env python3
"""Fails when a program or DLL needs something Windows 7 doesn't have.

Windows refuses to start a program when a single function it links to is missing, and
newer Windows (and Wine) never show it. So every import is looked up in the lists of
what Windows 7's own DLLs export, from www.win7dll.info.

Usage: tools/check-win7-imports.py <folder with .exe/.dll files> [cache folder]
"""
import html, pathlib, re, subprocess, sys, urllib.request

folder = pathlib.Path(sys.argv[1])
cache = pathlib.Path(sys.argv[2] if len(sys.argv) > 2 else "build/win7-exports")
cache.mkdir(parents=True, exist_ok=True)


def win7_exports(dll):
    f = cache / (dll + ".html")
    if not f.exists():
        url = "http://www.win7dll.info/%s.html" % dll.replace(".", "_")
        f.write_bytes(urllib.request.urlopen(url, timeout=60).read())
    text = html.unescape(re.sub(r"<[^>]*>", "\n", f.read_text("latin-1")))
    names = set(re.findall(r"^\s*([A-Za-z_?@$][\w?@$]*)\s*$", text, re.M))
    if len(names) < 30:
        raise SystemExit("the list for %s can't be read" % dll)
    return names


def imports(f):
    out = subprocess.run(["x86_64-w64-mingw32-objdump", "-p", str(f)], capture_output=True, text=True, check=True).stdout
    dll, found = None, []
    for line in out.splitlines():
        if m := re.match(r"\s*DLL Name: (\S+)", line):
            dll = m[1].lower()
        elif line.startswith("The Export Tables") or line.startswith("There is an export table"):
            dll = None
        elif dll and (m := re.match(r"\s+[0-9a-f]+\s+(?:<none>|\d+|[0-9a-f]+)\s+(?:[0-9a-f]+\s+)?([A-Za-z_?@$][\w?@$]*)\s*$", line)):
            found.append((dll, m[1]))
    if not found:
        raise SystemExit("no imports found in %s: this check doesn't work with this objdump" % f.name)
    return found


# In every 64-bit Windows since XP. The lists are of the 32-bit DLLs, which handle exceptions differently.
ONLY_64BIT = {"RtlLookupFunctionEntry", "RtlUnwindEx", "RtlVirtualUnwind", "__C_specific_handler"}

files = sorted(p for p in folder.iterdir() if p.suffix.lower() in (".exe", ".dll"))
ours = {p.name.lower() for p in files}
known, bad, seen = {}, 0, 0
for f in files:
    for dll, name in imports(f):
        if dll in ours:
            continue
        seen += 1
        if dll not in known:
            known[dll] = win7_exports(dll)
        if name not in known[dll] and name not in ONLY_64BIT:
            print("%s needs %s from %s, which Windows 7 doesn't have" % (f.name, name, dll))
            bad += 1
print("%d files, %d imports from Windows, %d missing on Windows 7" % (len(files), seen, bad))
sys.exit(1 if bad or not files else 0)
