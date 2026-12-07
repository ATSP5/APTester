"""Nosniki instalacyjne: Windows 10/11 (install.wim/esd/swm), Debian i Ubuntu (pool z pakietami .deb i obrazy
squashfs). Nosnik moze byc pendrive'em, plyta albo plikiem ISO na dowolnej partycji innego dysku."""
import glob
import json
import os
import re
import shutil
import subprocess
import tarfile
import tempfile
import time
import urllib.parse

from .util import WORK, run, have, blkid_all

MEDIA_FS = {"iso9660", "udf", "vfat", "exfat", "ntfs", "ext4", "ext3", "ext2", "xfs", "btrfs"}
CACHE = os.path.join(WORK, "media.json")
ISO_MIN = 256 << 10
# Tylko dla testow: wyrazenie regularne nazw urzadzen, ktore wolno przeszukac (np. ^/dev/loop).
DEVICE_FILTER = os.environ.get("APTESTER_MEDIA_DEVICES")


def live_medium_disk():
    """Dysk, z ktorego uruchomiono APTester: nie jest ani celem naprawy, ani nosnikiem."""
    code, out = run(["findmnt", "-rno", "SOURCE", "/run/live/medium"])
    src = out.strip().splitlines()[0] if code == 0 and out.strip() else ""
    if not src.startswith("/dev/"):
        return None
    code, out = run(["lsblk", "-no", "PKNAME", src])
    parent = out.strip().splitlines()[0] if code == 0 and out.strip() else ""
    return parent or os.path.basename(src)


def block_candidates(exclude_disks):
    code, out = run(["lsblk", "-J", "-p", "-o", "NAME,TYPE,FSTYPE,SIZE,LABEL,PKNAME,MOUNTPOINT"])
    try:
        data = json.loads(out)
    except ValueError:
        return []
    found = []
    probed = blkid_all()   # lsblk zna system plikow tylko z bazy udev, blkid czyta go z dysku

    def walk(nodes, disk):
        for n in nodes:
            name = n.get("name", "")
            d = disk or (os.path.basename(name) if n.get("type") in ("disk", "rom", "loop") else None)
            fields = probed.get(name, {})
            fstype = n.get("fstype") or fields.get("TYPE")
            allowed = not DEVICE_FILTER or re.search(DEVICE_FILTER, name)
            if allowed and d not in exclude_disks and fstype in MEDIA_FS and n.get("type") in ("part", "disk", "rom", "loop"):
                found.append({"dev": name, "fstype": fstype, "label": n.get("label") or fields.get("LABEL", ""),
                              "mountpoint": n.get("mountpoint")})
            walk(n.get("children", []), d)
    walk(data.get("blockdevices", []), None)
    return found


def identify(root):
    """Rodzaj nosnika w zamontowanym katalogu albo None."""
    def p(*parts):
        return os.path.join(root, *parts)
    info = ""
    for name in (".disk/info", "README.diskdefines"):
        try:
            with open(p(name), errors="replace") as f:
                info = f.read(400).strip().splitlines()[0]
                break
        except (OSError, IndexError):
            continue
    for name in ("install.wim", "install.esd", "install.swm"):
        found = find_ci(root, "sources", name)
        if found:
            return {"kind": "windows", "image": os.path.relpath(found, root), "description": wim_description(found)}
    low = info.lower()
    # Sciezki wzgledem korzenia nosnika: przy naprawie nosnik jest montowany ponownie, gdzie indziej.
    squash = sorted(os.path.relpath(x, root) for x in glob.glob(p("casper", "*.squashfs")) + glob.glob(p("live", "*.squashfs")))
    pool = "pool" if os.path.isdir(p("pool")) else None
    if "ubuntu" in low or os.path.isdir(p("casper")):
        return {"kind": "ubuntu", "description": info or "Ubuntu", "pool": pool, "squashfs": squash}
    if "debian" in low or (pool and os.path.isdir(p("dists"))) or (os.path.isdir(p("live")) and squash):
        return {"kind": "debian", "description": info or "Debian", "pool": pool, "squashfs": squash}
    return None


def find_ci(root, *parts):
    """Sciezka bez rozrozniania wielkosci liter (FAT/ISO z nosnika Windows)."""
    cur = root
    for part in parts:
        try:
            names = os.listdir(cur)
        except OSError:
            return None
        match = next((n for n in names if n.lower() == part.lower()), None)
        if match is None:
            return None
        cur = os.path.join(cur, match)
    return cur


def wim_images(path):
    """Lista obrazow w pliku WIM/ESD: [{index, name, edition, build, arch}]."""
    if not have("wimlib-imagex"):
        return []
    cmd = ["wimlib-imagex", "info", path]
    if path.lower().endswith(".swm"):
        cmd += [f"--ref={os.path.join(os.path.dirname(path), 'install*.swm')}"]
    code, out = run(cmd, timeout=300)
    images = []
    cur = None
    for line in out.splitlines():
        if ":" not in line:
            continue
        key, value = [x.strip() for x in line.split(":", 1)]
        if key == "Index":
            cur = {"index": int(value)}
            images.append(cur)
        elif cur is not None:
            mapping = {"Name": "name", "Edition ID": "edition", "Build": "build", "Architecture": "arch",
                       "Service Pack Build": "spbuild", "Major Version": "major"}
            if key in mapping:
                cur[mapping[key]] = value
    return images


def wim_description(path):
    images = wim_images(path)
    if not images:
        return "Windows (install.wim/esd)"
    builds = sorted({f"{i.get('build', '?')}.{i.get('spbuild', '0')}" for i in images})
    names = ", ".join(i.get("name", "?") for i in images[:4]) + (" …" if len(images) > 4 else "")
    return f"{names} (kompilacja {', '.join(builds)})"


def scan_media(mounts, exclude_disks, use_cache=True, report_progress=False):
    """Lista nosnikow. Wynik zapisywany w pamieci podrecznej (panel pyta o liste przy kazdym otwarciu testow)."""
    if use_cache:
        try:
            with open(CACHE) as f:
                cached = json.load(f)
            if time.time() - cached["time"] < 60 and cached.get("exclude") == sorted(exclude_disks):
                return cached["media"]
        except (OSError, ValueError, KeyError):
            pass
    media = []
    for cand in block_candidates(exclude_disks):
        try:
            root = cand["mountpoint"] or mounts.mount(cand["dev"], fs_driver(cand["fstype"]), ro_options(cand["fstype"]))
        except OSError:
            continue
        try:
            kind = identify(root)
            if kind:
                media.append({"id": cand["dev"], "dev": cand["dev"], "fstype": cand["fstype"], "iso": None,
                              "label": cand["label"], **kind})
            for iso in find_isos(root):
                rel = os.path.relpath(iso, root)
                iroot = mount_iso(mounts, iso)
                if iroot is None:
                    continue
                try:
                    ikind = identify(iroot)
                    if ikind:
                        media.append({"id": f"{cand['dev']}:{rel}", "dev": cand["dev"], "fstype": cand["fstype"],
                                      "iso": rel, "label": os.path.basename(iso), **ikind})
                finally:
                    mounts.umount(iroot)
        finally:
            if not cand["mountpoint"]:
                mounts.umount(root)
    try:
        os.makedirs(WORK, exist_ok=True)
        with open(CACHE, "w") as f:
            json.dump({"time": time.time(), "exclude": sorted(exclude_disks), "media": media}, f)
    except OSError:
        pass
    return media


def fs_driver(fstype):
    """NTFS przez ntfs-3g: odczyt dziala takze po szybkim uruchamianiu (hibernacji) Windows."""
    return "ntfs-3g" if fstype == "ntfs" else fstype


def ro_options(fstype):
    """Montowanie bez zadnego zapisu: ext3/4 i XFS przy "ro" i tak odtwarzaja dziennik, jesli jest niezakonczony."""
    if fstype in ("ext3", "ext4"):
        return "ro,noload"
    if fstype == "xfs":
        return "ro,norecovery"
    return "ro"


def mount_iso(mounts, path):
    """Najpierw UDF: ISO Windows od Microsoft maja pliki (install.wim ponad 4 GB) tylko w czesci UDF,
    a w ISO9660 jest sam plik README. ISO Linuksa maja tylko ISO9660."""
    for fstype in ("udf", "iso9660"):
        try:
            root = mounts.mount(path, fstype, "ro", loop=True)
        except OSError:
            continue
        if identify(root) or fstype == "iso9660":
            return root
        mounts.umount(root)
    return None


SKIP_DIRS = {"system volume information", "windows", "program files", "program files (x86)", "programdata",
             "proc", "sys", "dev", "run", "usr", "var", "lib", "etc", "snap"}


def find_isos(root, depth=2):
    out = []
    for dirpath, dirnames, filenames in os.walk(root):
        level = os.path.relpath(dirpath, root).count(os.sep) + (0 if dirpath == root else 1)
        if level >= depth:
            dirnames[:] = []
        # Katalogi systemowe pomijamy po pelnej nazwie: folder "Windows ISO" z obrazami ma byc przeszukany.
        dirnames[:] = [d for d in dirnames if not d.startswith("$") and d.lower() not in SKIP_DIRS]
        for name in filenames:
            if name.lower().endswith(".iso"):
                full = os.path.join(dirpath, name)
                try:
                    if os.path.getsize(full) >= ISO_MIN:
                        out.append(full)
                except OSError:
                    pass
        if len(out) > 20:
            break
    return out


class OpenMedium:
    """Zamontowany nosnik (urzadzenie, opcjonalnie plik ISO na nim)."""

    def __init__(self, mounts, medium):
        self.mounts = mounts
        self.medium = medium
        self.dev_root = mounts.mount(medium["dev"], fs_driver(medium.get("fstype")), ro_options(medium.get("fstype")))
        self.root = self.dev_root
        if medium.get("iso"):
            self.root = mount_iso(mounts, os.path.join(self.dev_root, medium["iso"]))
            if self.root is None:
                raise OSError(f"nie da się zamontować {medium['iso']}")

    def path(self, rel):
        return os.path.join(self.root, rel) if rel else None


# --- Windows: pliki z install.wim/esd ---

class WimSource:
    def __init__(self, image_path, target_info):
        self.path = image_path
        self.images = wim_images(image_path)
        self.index = choose_image(self.images, target_info)
        self.tmp = tempfile.mkdtemp(prefix="wim-", dir=WORK)

    def describe(self):
        img = next((i for i in self.images if i["index"] == self.index), {})
        return f"{os.path.basename(self.path)} obraz {self.index}: {img.get('name', '?')} ({img.get('build', '?')}.{img.get('spbuild', '0')})"

    def build(self):
        img = next((i for i in self.images if i["index"] == self.index), {})
        return img.get("build"), img.get("spbuild")

    def extract(self, paths):
        """{sciezka windows (np. Windows/System32/x.dll): plik lokalny} dla znalezionych na nosniku."""
        if not self.index or not paths:
            return {}
        listfile = os.path.join(self.tmp, "list.txt")
        with open(listfile, "w") as f:
            for p in paths:
                f.write("/" + p.replace("\\", "/").lstrip("/") + "\n")
        dest = os.path.join(self.tmp, "out")
        os.makedirs(dest, exist_ok=True)
        cmd = ["wimlib-imagex", "extract", self.path, str(self.index), f"@{listfile}", f"--dest-dir={dest}",
               "--no-acls", "--nullglob", "--preserve-dir-structure", "--no-attributes"]
        if self.path.lower().endswith(".swm"):
            cmd.append(f"--ref={os.path.join(os.path.dirname(self.path), 'install*.swm')}")
        run(cmd, timeout=3600, env={"WIMLIB_IMAGEX_IGNORE_CASE": "1"})
        found = {}
        for p in paths:
            local = case_insensitive(dest, p.replace("\\", "/"))
            if local and os.path.isfile(local):
                found[p] = local
        return found

    def listing(self, prefix):
        """Pliki obrazu pod sciezka (np. /Windows/System32), sciezki bez wiodacego /."""
        cmd = ["wimlib-imagex", "dir", self.path, str(self.index), f"--path={prefix}"]
        if self.path.lower().endswith(".swm"):
            cmd.append(f"--ref={os.path.join(os.path.dirname(self.path), 'install*.swm')}")
        code, out = run(cmd, timeout=1800, env={"WIMLIB_IMAGEX_IGNORE_CASE": "1"})
        return [l.strip().lstrip("/") for l in out.splitlines() if l.startswith("/")] if code == 0 else []

    def cleanup(self):
        shutil.rmtree(self.tmp, ignore_errors=True)


def choose_image(images, target):
    if not images:
        return None
    edition = (target.get("edition") or "").lower()
    build = str(target.get("build") or "")
    for img in images:
        if img.get("edition", "").lower() == edition and img.get("build") == build:
            return img["index"]
    for img in images:
        if img.get("edition", "").lower() == edition:
            return img["index"]
    for img in images:
        if img.get("build") == build:
            return img["index"]
    return images[0]["index"]


def case_insensitive(root, rel):
    cur = root
    for part in [p for p in rel.split("/") if p]:
        try:
            names = os.listdir(cur)
        except OSError:
            return None
        match = part if part in names else next((n for n in names if n.lower() == part.lower()), None)
        if match is None:
            return None
        cur = os.path.join(cur, match)
    return cur


# --- Debian/Ubuntu: pakiety .deb i obrazy squashfs ---

DEB_RE = re.compile(r"^([^_]+)_([^_]+)_([^_.]+)\.deb$")


def strip_epoch(version):
    return version.split(":", 1)[1] if ":" in version else version


class DebIndex:
    """Pakiety .deb z katalogow pool nosnika i z pamieci podrecznej apt systemu."""

    def __init__(self):
        self.debs = {}  # (nazwa, wersja bez epoki, arch) -> sciezka
        self.dirs = []

    def add_dir(self, path):
        if not path or not os.path.isdir(path):
            return 0
        n = 0
        for dirpath, _, names in os.walk(path):
            for name in names:
                m = DEB_RE.match(name)
                if m:
                    pkg, ver, arch = m.groups()
                    ver = strip_epoch(urllib.parse.unquote(ver))
                    self.debs.setdefault((pkg, ver, arch), os.path.join(dirpath, name))
                    n += 1
        self.dirs.append(path)
        return n

    def find(self, pkg, version, arch):
        ver = strip_epoch(version)
        for a in (arch, "all"):
            hit = self.debs.get((pkg, ver, a))
            if hit:
                return hit
        return None

    def versions(self, pkg):
        return sorted({v for (p, v, _) in self.debs if p == pkg})


def deb_extract(deb, members, dest):
    """Wypakowuje z pakietu tylko podane sciezki (bez ./ na poczatku). Zwraca {sciezka: TarInfo} wypakowanych."""
    wanted = {m.lstrip("/") for m in members}
    got = {}
    links = {}
    proc = subprocess.Popen(["dpkg-deb", "--fsys-tarfile", deb], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    try:
        with tarfile.open(fileobj=proc.stdout, mode="r|") as tar:
            for ti in tar:
                name = ti.name[2:] if ti.name.startswith("./") else ti.name.lstrip("/")
                if name not in wanted:
                    continue
                out = os.path.join(dest, name)
                os.makedirs(os.path.dirname(out), exist_ok=True)
                if ti.isfile():
                    with tar.extractfile(ti) as src, open(out, "wb") as dst:
                        shutil.copyfileobj(src, dst)
                    got[name] = ti
                elif ti.issym() or ti.isdir():
                    got[name] = ti
                elif ti.islnk():
                    links[name] = ti
    finally:
        proc.stdout.close()
        proc.wait()
    if links:
        targets = {ti.linkname[2:] if ti.linkname.startswith("./") else ti.linkname.lstrip("/"): name
                   for name, ti in links.items()}
        sub = deb_extract(deb, list(targets), os.path.join(dest, ".links"))
        for tname, info in sub.items():
            name = targets[tname]
            os.makedirs(os.path.dirname(os.path.join(dest, name)), exist_ok=True)
            shutil.move(os.path.join(dest, ".links", tname), os.path.join(dest, name))
            got[name] = info
    return got
