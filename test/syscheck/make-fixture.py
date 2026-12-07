"""Zbiera z Windowsa, na ktorym uruchamiany jest test, prawdziwe pliki systemowe do obrazu testowego:
pliki krytyczne i sterowniki z listy aptester-system-check, pliki rozruchowe (Boot\\EFI, Boot\\PCAT, Fonts)
oraz tylko te katalogi podpisow (.cat), ktore zawieraja ich skroty. Tylko odczyt systemu.

  py make-fixture.py KATALOG_WYJSCIOWY
Wynik zostaje lokalnie (dist\\ jest w .gitignore): to pliki Microsoft, nie do rozpowszechniania.
"""
import os
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "rootfs", "usr", "local", "lib", "aptester"))
from syscheck import pe, windows  # noqa: E402

WIN = os.environ.get("SystemRoot", r"C:\Windows")
out = sys.argv[1]
dest = os.path.join(out, "Windows")
if os.path.isdir(out):
    shutil.rmtree(out)

files = [rel for rel in windows.CRITICAL]
files += ["Windows/System32/drivers/ntfs.sys", "Windows/System32/drivers/disk.sys", "Windows/System32/drivers/partmgr.sys",
          "Windows/System32/spoolsv.exe"]
for sub in ("Boot/EFI", "Boot/PCAT", "Boot/Fonts"):
    base = os.path.join(WIN, sub)
    for dirpath, _, names in os.walk(base):
        for n in names:
            rel = os.path.relpath(os.path.join(dirpath, n), WIN).replace(os.sep, "/")
            files.append("Windows/" + rel)

needed = set()
copied = 0
for rel in sorted(set(files)):
    src = os.path.join(WIN, *rel.split("/")[1:])
    if not os.path.isfile(src):
        continue
    dst = os.path.join(out, *rel.split("/"))
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    try:
        shutil.copyfile(src, dst)
    except OSError:
        continue
    copied += 1
    sha1, sha256, _ = pe.digests_of(dst)
    needed.update((sha1, sha256))

cats = 0
catroot = os.path.join(dest, "System32", "CatRoot", "{F750E6C3-38EE-11D1-85E5-00C04FC295EE}")
os.makedirs(catroot, exist_ok=True)
for rel in windows.CATALOG_DIRS:
    base = os.path.join(WIN, *rel.split("/")[1:])
    if not os.path.isdir(base):
        continue
    for name in os.listdir(base):
        if not name.lower().endswith(".cat"):
            continue
        path = os.path.join(base, name)
        with open(path, "rb") as f:
            data = f.read()
        if pe.octet_hashes(data) & needed:
            shutil.copyfile(path, os.path.join(catroot, name))
            cats += 1
# Pozostale wymagane przez kontrole: co najmniej 50 katalogow (mniej oznacza uszkodzony magazyn CatRoot).
for name in sorted(os.listdir(os.path.join(WIN, *windows.CATROOT.split("/")[1:])))[:60]:
    if name.lower().endswith(".cat") and not os.path.exists(os.path.join(catroot, name)):
        shutil.copyfile(os.path.join(WIN, *windows.CATROOT.split("/")[1:], name), os.path.join(catroot, name))
        cats += 1
ver = pe.digests_of(os.path.join(dest, "System32", "ntoskrnl.exe"))[2]
with open(os.path.join(out, "version.txt"), "w") as f:
    f.write(ver)
print(f"plikow: {copied}, katalogow: {cats}, wersja jadra: {ver}")
