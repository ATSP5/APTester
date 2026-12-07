"""Debian i Ubuntu: pliki pakietow (sumy MD5 z dpkg), jadro i initramfs, GRUB (BIOS i UEFI), fstab.
Naprawa: pliki z pakietow .deb nosnika lub pamieci apt systemu albo z obrazu squashfs nosnika, zawsze z suma MD5
zgodna z ta, ktora zapisal dpkg naprawianego systemu. Potem w chroot: update-initramfs, update-grub, grub-install.
"""
import fnmatch
import hashlib
import os
import re
import shutil
import stat
import struct

from . import disk as dk
from .media import deb_extract
from .util import run, have, safe_join, safe_parent, human, plural

BOOT_PACKAGES = re.compile(r"^(linux-image-|linux-modules-|grub|shim|initramfs-tools|dracut|systemd|udev|libc6|libc-bin|"
                           r"base-files|base-passwd|bash|coreutils|dpkg|e2fsprogs|kmod|mount|util-linux|login|passwd|"
                           r"libpam|libsystemd|libudev|libblkid|libmount|libuuid|libselinux|libcrypt|libcap|libacl|libattr|"
                           r"libaudit|libzstd|liblzma|liblz4|zlib1g|libgcc|libstdc\+\+|libssl|libkmod|busybox|klibc|"
                           r"libklibc|cryptsetup|lvm2|libdevmapper|dbus|libdbus|libseccomp|libapparmor|apparmor|"
                           r"libgcrypt|libgpg-error|libpcre2|libtinfo|ncurses-base|sed|grep|gzip|zstd|cpio|findutils|"
                           r"debianutils|sysvinit-utils|init-system-helpers|procps|ifupdown|netplan)")
INITRD_MAGIC = (b"\x1f\x8b", b"\x28\xb5\x2f\xfd", b"\x02\x21\x4c\x18", b"\xfd7zXZ", b"070701", b"BZh", b"\x89LZO",
                b"\x5d\x00\x00")


def is_debian_like(root):
    info = os_release(root)
    ids = {info.get("ID", "")} | set(info.get("ID_LIKE", "").split())
    return bool(ids & {"debian", "ubuntu"}) and os.path.isdir(safe_join(root, "/var/lib/dpkg"))


def os_release(root):
    out = {}
    for rel in ("/etc/os-release", "/usr/lib/os-release"):
        try:
            with open(safe_join(root, rel), errors="replace") as f:
                for line in f:
                    if "=" in line:
                        k, v = line.rstrip("\n").split("=", 1)
                        out[k] = v.strip().strip('"')
            break
        except OSError:
            continue
    return out


def parse_status(root):
    """{nazwa[:arch]: pola} zainstalowanych pakietow z /var/lib/dpkg/status."""
    pkgs = {}
    with open(safe_join(root, "/var/lib/dpkg/status"), errors="replace") as f:
        text = f.read()
    for block in text.split("\n\n"):
        fields = {}
        key = None
        for line in block.splitlines():
            if line.startswith((" ", "\t")) and key:
                fields[key] += "\n" + line.strip()
            elif ":" in line:
                key, value = line.split(":", 1)
                fields[key] = value.strip()
        if fields.get("Package") and fields.get("Status", "").endswith(" installed"):
            pkgs[f"{fields['Package']}:{fields.get('Architecture', '')}"] = fields
    return pkgs


def info_file(root, pkg, arch, ext):
    for name in (f"{pkg}:{arch}.{ext}", f"{pkg}.{ext}"):
        path = safe_join(root, f"/var/lib/dpkg/info/{name}")
        if os.path.isfile(path):
            return path
    return None


def diversions(root):
    """{sciezka oryginalna: (sciezka po przeniesieniu, pakiet przenoszacy)}."""
    out = {}
    try:
        with open(safe_join(root, "/var/lib/dpkg/diversions"), errors="replace") as f:
            lines = f.read().splitlines()
    except OSError:
        return out
    for i in range(0, len(lines) - 2, 3):
        out[lines[i]] = (lines[i + 1], lines[i + 2])
    return out


PROGRAM_DIRS = ("/bin", "/sbin", "/lib", "/usr/bin", "/usr/sbin", "/usr/lib", "/usr/libexec", "/boot")
IGNORED_DIRS = ("/usr/share/doc/", "/usr/share/man/", "/usr/share/info/", "/usr/share/locale/", "/usr/share/lintian/",
                "/usr/share/doc-base/", "/usr/share/help/")


def dpkg_filters(root):
    """Reguly path-exclude/path-include dpkg (obrazy minimalne Ubuntu, kontenery): tych plikow dpkg nie instaluje."""
    rules = []
    paths = [safe_join(root, "/etc/dpkg/dpkg.cfg")]
    d = safe_join(root, "/etc/dpkg/dpkg.cfg.d")
    if os.path.isdir(d):
        paths += [os.path.join(d, n) for n in sorted(os.listdir(d))]
    for path in paths:
        try:
            with open(path, errors="replace") as f:
                for line in f:
                    m = re.match(r"^\s*(path-exclude|path-include)\s*[= ]\s*(\S+)", line)
                    if m:
                        rules.append((m.group(1) == "path-exclude", m.group(2)))
        except OSError:
            continue
    return rules


def excluded(rules, path):
    result = False
    for exclude, pattern in rules:
        if fnmatch.fnmatchcase(path, pattern):
            result = exclude
    return result


def md5_of(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


class Linux:
    def __init__(self, ctx, part, root):
        self.ctx = ctx
        self.part = part
        self.root = root
        self.release = os_release(root)
        self.distro = self.release.get("ID", "debian")
        self.area = f"{self.release.get('NAME', 'Linux')} {self.release.get('VERSION_ID', '')} ({part.dev})".replace("  ", " ")
        self.bad = []            # (pakiet, arch, wersja, sciezka, md5, powod)
        self.extra_mounts = []   # (punkt w systemie, partycja)
        self.pkgs = {}

    def check(self):
        r = self.ctx.report
        rel = self.release
        r.info(self.area, f"{rel.get('PRETTY_NAME', rel.get('NAME', 'Linux'))}")
        self.ctx.data_os.append({"os": self.distro, "partition": self.part.dev, "name": rel.get("PRETTY_NAME"),
                                 "version": rel.get("VERSION_ID")})
        self.check_fstab()
        try:
            self.pkgs = parse_status(self.root)
        except OSError as exc:
            r.fail(self.area, f"nie odczytano bazy pakietów dpkg (/var/lib/dpkg/status): {exc}")
            self.ctx.nofix(self.area, "baza dpkg jest uszkodzona: przywróć /var/lib/dpkg/status z /var/backups/dpkg.status.0 "
                                      "(ręcznie, w konsoli)")
            return
        r.ok(self.area, f"zainstalowane pakiety: {len(self.pkgs)}")
        self.check_packages()
        self.check_kernels()
        self.check_grub()

    # --- fstab i dodatkowe partycje ---
    def check_fstab(self):
        r = self.ctx.report
        path = safe_join(self.root, "/etc/fstab")
        if not os.path.isfile(path):
            r.fail(self.area, "brak /etc/fstab")
            return
        entries = []
        with open(path, errors="replace") as f:
            for line in f:
                fields = line.split("#", 1)[0].split()
                if len(fields) >= 3:
                    entries.append(fields)
        known = self.ctx.block_ids()
        for spec, point, fstype, *rest in entries:
            opts = rest[0] if rest else ""
            if fstype in ("proc", "sysfs", "tmpfs", "devpts", "none", "nfs", "cifs", "nfs4") or spec in ("proc", "tmpfs"):
                continue
            dev = known.get(spec) if "=" in spec else (spec if os.path.exists(spec) else None)
            essential = point in ("/", "/boot", "/boot/efi", "/usr", "/var")
            if dev is None and "=" in spec:
                if "nofail" in opts or "noauto" in opts:
                    r.info(self.area, f"fstab: {spec} ({point}) nie istnieje, ale ma nofail/noauto")
                else:
                    (r.fail if essential else r.warn)(self.area, f"fstab: urządzenie {spec} dla {point} nie istnieje: "
                                                                 "start zatrzyma się w trybie awaryjnym")
                    self.ctx.nofix(self.area, f"popraw wpis {point} w /etc/fstab (aktualne UUID: polecenie blkid)")
                continue
            if point in ("/boot", "/boot/efi", "/usr") and dev and dev != self.part.dev:
                part = self.ctx.partition_by_dev(dev)
                if part:
                    try:
                        mp = self.ctx.mount_part(part, at=safe_join(self.root, point))
                        if mp:
                            self.extra_mounts.append((point, part))
                    except OSError as exc:
                        r.fail(self.area, f"nie da się zamontować {point} ({dev}): {exc}")
        r.ok(self.area, f"fstab: wpisów {len(entries)}, dodatkowe partycje systemu: "
                        f"{', '.join(f'{p} ({part.dev})' for p, part in self.extra_mounts) or 'brak'}")

    # --- pliki pakietow ---
    def check_packages(self):
        r = self.ctx.report
        full = self.ctx.level == "full"
        div = diversions(self.root)
        filters = dpkg_filters(self.root)
        minor = 0
        selected = [k for k, f in self.pkgs.items() if full or f.get("Priority") in ("required", "important")
                    or BOOT_PACKAGES.match(f["Package"])]
        checked = files = 0
        no_md5 = []
        lines = []
        for key in sorted(selected):
            f = self.pkgs[key]
            pkg, arch, version = f["Package"], f.get("Architecture", ""), f.get("Version", "")
            md5file = info_file(self.root, pkg, arch, "md5sums")
            listfile = info_file(self.root, pkg, arch, "list")
            if not md5file:
                if listfile:
                    no_md5.append(pkg)
                continue
            checked += 1
            listed = set()
            with open(md5file, errors="replace") as fh:
                for line in fh:
                    m = re.match(r"^([0-9a-f]{32})\s+(.+)$", line.rstrip("\n"))
                    if not m:
                        continue
                    md5, rel = m.group(1), "/" + m.group(2)
                    listed.add(rel)
                    if filters and excluded(filters, rel):
                        continue
                    files += 1
                    path_rel = rel
                    if rel in div and div[rel][1] != pkg:
                        path_rel = div[rel][0]
                    try:
                        path = safe_join(self.root, path_rel)
                        if not os.path.lexists(path):
                            reason = "brak pliku"
                        elif md5_of(path) != md5:
                            reason = "suma MD5 niezgodna z pakietem"
                        else:
                            continue
                    except OSError as exc:
                        reason = f"błąd odczytu: {exc.strerror or exc}"
                    if rel.startswith(IGNORED_DIRS):
                        minor += 1     # dokumentacja i tlumaczenia: bez wplywu na dzialanie systemu
                        continue
                    self.bad.append((pkg, arch, version, path_rel, md5, reason, "file"))
                    lines.append(f"{path_rel}: {reason} (pakiet {pkg} {version})")
            if listfile:
                self.check_links(pkg, arch, version, listfile, div, lines, listed)
        self.ctx.data_files.setdefault(self.part.dev, {})["linux"] = {
            "packages_checked": checked, "files_checked": files, "packages_without_md5sums": no_md5,
            "bad": [{"package": b[0], "version": b[2], "path": b[3], "reason": b[5]} for b in self.bad]}
        scope = "wszystkie pakiety" if full else "pakiety podstawowe i rozruchowe"
        summary = f"sprawdzono {files} plików z {checked} pakietów ({scope}): uszkodzone lub brakujące {len(self.bad)}"
        if self.bad:
            r.fail(self.area, summary, lines=lines)
        else:
            r.ok(self.area, summary)
        if minor:
            r.info(self.area, f"brakujące lub zmienione pliki dokumentacji i tłumaczeń (bez wpływu na działanie): {minor}")
        if no_md5:
            r.info(self.area, f"pakiety bez sum kontrolnych (nie da się ich sprawdzić): {len(no_md5)}",
                   lines=no_md5[:10])
        if self.ctx.repairing and self.bad:
            self.plan_files()

    def check_links(self, pkg, arch, version, listfile, div, lines, listed):
        """Dowiazania symboliczne z listy pakietu (np. /lib64/ld-linux-x86-64.so.2): bez nich system nie wstanie."""
        filters = dpkg_filters(self.root)
        with open(listfile, errors="replace") as fh:
            for line in fh:
                rel = line.rstrip("\n")
                if not rel or rel == "/." or rel in div or rel in listed or not rel.startswith(PROGRAM_DIRS):
                    continue
                if rel.startswith(IGNORED_DIRS) or (filters and excluded(filters, rel)):
                    continue
                try:
                    parent = safe_parent(self.root, rel)
                except OSError:
                    continue
                if os.path.lexists(parent):
                    continue
                self.bad.append((pkg, arch, version, rel, None, "brak dowiązania lub katalogu", "link"))
                lines.append(f"{rel}: brak (pakiet {pkg} {version})")

    def plan_files(self):
        """Grupuje brakujace pliki po pakietach i szuka zrodla: .deb (nosnik, /var/cache/apt) albo squashfs nosnika."""
        r = self.ctx.report
        by_pkg = {}
        for item in self.bad:
            by_pkg.setdefault((item[0], item[1], item[2]), []).append(item)
        debs = self.ctx.deb_index(self)
        for (pkg, arch, version), items in sorted(by_pkg.items()):
            deb = debs.find(pkg, version, arch) if debs else None
            fixes = []
            missing_src = []
            if deb:
                fixes.append(("deb", deb, items))
            else:
                for item in items:
                    src = self.ctx.squashfs_file(item[3], item[4])
                    if src:
                        fixes.append(("squashfs", src, [item]))
                    else:
                        missing_src.append(item)
            for kind, src, its in fixes:
                desc = (f"pakiet {pkg} {version}: {plural(len(its), 'plik', 'pliki', 'plików')} z {os.path.basename(src)}"
                        if kind == "deb"
                        else f"{its[0][3]}: kopia z obrazu squashfs nośnika (MD5 zgodne)")
                self.ctx.action(40, self.area, desc, lambda k=kind, s=src, i=its: self.restore(k, s, i))
            if missing_src:
                other = debs.versions(pkg) if debs else []
                hint = f" (na nośniku jest wersja {', '.join(other)})" if other else ""
                self.ctx.nofix(self.area, f"pakiet {pkg} {version}: brak źródła dla {len(missing_src)} plików{hint}. "
                                          f"Użyj nośnika z tą wersją albo po uruchomieniu systemu: apt install --reinstall {pkg} "
                                          f"(z sieci). Pliki: {', '.join(i[3] for i in missing_src[:5])}")

    def restore(self, kind, src, items):
        root = self.ctx.mount_part(self.part, rw=True)
        for point, part in self.extra_mounts:
            self.ctx.mount_part(part, rw=True, at=safe_join(root, point))
        backup = os.path.join(root, "var/backups", f"aptester-{self.ctx.stamp}")
        done = []
        if kind == "deb":
            tmp = self.ctx.tempdir("deb-")
            # Plik przeniesiony przez dpkg-divert lezy gdzie indziej, ale w pakiecie ma oryginalna sciezke.
            originals = {d: o for o, (d, _) in diversions(root).items()}
            names = {i[3]: originals.get(i[3], i[3]) for i in items}
            got = deb_extract(src, list(names.values()), tmp)
            for item in items:
                rel = item[3]
                ti = got.get(names[rel].lstrip("/"))
                if ti is None:
                    raise OSError(f"{rel}: pliku nie ma w pakiecie {os.path.basename(src)}")
                extracted = os.path.join(tmp, names[rel].lstrip("/"))
                if ti.isdir():
                    d = safe_parent(root, rel)
                    os.makedirs(d, exist_ok=True)
                    os.chmod(d, stat.S_IMODE(ti.mode))
                    done.append(rel)
                    continue
                if ti.issym():
                    place_symlink(root, rel, ti.linkname)
                    done.append(rel)
                    continue
                if item[4] and md5_of(extracted) != item[4]:
                    raise OSError(f"{rel}: suma MD5 pliku z pakietu inna niż w bazie dpkg (inna wersja pakietu)")
                place_file(root, rel, extracted, ti.mode, ti.uid, ti.gid, ti.mtime, backup)
                done.append(rel)
            shutil.rmtree(tmp, ignore_errors=True)
        else:
            item = items[0]
            st = os.lstat(src)
            if stat.S_ISLNK(st.st_mode):
                place_symlink(root, item[3], os.readlink(src))
            else:
                place_file(root, item[3], src, st.st_mode, st.st_uid, st.st_gid, st.st_mtime, backup)
            done.append(item[3])
        os.sync()
        return f"przywrócono: {', '.join(done[:6])}{' …' if len(done) > 6 else ''}"

    # --- jadro i initramfs ---
    def kernel_versions(self):
        out = []
        for f in self.pkgs.values():
            m = re.match(r"^linux-image-(\d.+)$", f["Package"])
            if m and not m.group(1).endswith(("-unsigned",)):
                out.append(m.group(1))
        return sorted(set(out))

    def check_kernels(self):
        r = self.ctx.report
        versions = self.kernel_versions()
        if not versions:
            r.fail(self.area, "nie jest zainstalowane żadne jądro (pakiet linux-image-*)")
            self.ctx.nofix(self.area, "zainstaluj jądro z nośnika: apt install linux-image-amd64 (Debian) lub "
                                      "linux-image-generic (Ubuntu) w chroot")
            return
        good = []
        for v in versions:
            problems = []
            vmlinuz = safe_join(self.root, f"/boot/vmlinuz-{v}")
            if not os.path.isfile(vmlinuz) or os.path.getsize(vmlinuz) < 1 << 20:
                problems.append("brak jądra vmlinuz")
            initrd = safe_join(self.root, f"/boot/initrd.img-{v}")
            initrd_bad = None
            if not os.path.isfile(initrd):
                initrd_bad = "brak initrd.img"
            else:
                with open(initrd, "rb") as fh:
                    head = fh.read(8)
                if os.path.getsize(initrd) < 1 << 20 or not head.startswith(INITRD_MAGIC):
                    initrd_bad = "initrd.img uszkodzony (nieznany format albo za mały)"
            if initrd_bad:
                problems.append(initrd_bad)
            moddep = safe_join(self.root, f"/lib/modules/{v}/modules.dep")
            moddir = safe_join(self.root, f"/lib/modules/{v}")
            if os.path.isdir(moddir) and not os.path.isfile(moddep):
                problems.append("brak modules.dep")
                self.ctx.action(70, self.area, f"jądro {v}: odtworzenie modules.dep (depmod w chroot)",
                                lambda v=v: self.chroot(["depmod", v]))
            if not os.path.isdir(moddir):
                problems.append(f"brak modułów /lib/modules/{v}")
            if initrd_bad and os.path.isfile(vmlinuz) and os.path.isdir(moddir):
                # -c tworzy nowy plik; uszkodzony trzeba najpierw usunac, bo -u wymaga poprawnego.
                self.ctx.action(70, self.area, f"jądro {v}: odtworzenie initrd.img (update-initramfs w chroot)",
                                lambda v=v: self.chroot(["sh", "-c", f"rm -f /boot/initrd.img-{v} && "
                                                         f"update-initramfs -c -k {v}"], timeout=1800))
            if problems:
                r.fail(self.area, f"jądro {v}: {', '.join(problems)}")
            else:
                good.append(v)
                r.ok(self.area, f"jądro {v}: vmlinuz, initrd.img i moduły obecne")
        if not good:
            r.fail(self.area, "żadne z zainstalowanych jąder nie jest kompletne: system się nie uruchomi")

    # --- GRUB ---
    def installed(self, prefix):
        return [f["Package"] for f in self.pkgs.values() if f["Package"].startswith(prefix)]

    def check_grub(self):
        r = self.ctx.report
        cfg = safe_join(self.root, "/boot/grub/grub.cfg")
        regen = False
        if not os.path.isfile(cfg) or os.path.getsize(cfg) == 0:
            r.fail(self.area, "brak /boot/grub/grub.cfg: GRUB zatrzyma się na wierszu poleceń „grub>”")
            regen = True
        else:
            with open(cfg, errors="replace") as fh:
                text = fh.read()
            ids = self.ctx.block_ids()
            uuids = set(re.findall(r"root=UUID=([0-9A-Fa-f-]+)", text)) | set(
                re.findall(r"search [^\n]*--fs-uuid[^\n]*?\s([0-9A-Fa-f-]{8,})\s*$", text, re.M))
            missing = [u for u in uuids if f"UUID={u}" not in ids]
            kernels = set(re.findall(r"^\s*linux\s+(\S+)", text, re.M))
            boot_sep = any(p == "/boot" for p, _ in self.extra_mounts)
            absent = []
            for k in kernels:
                rel = "/boot" + k if boot_sep else k
                if not os.path.exists(safe_join(self.root, rel)):
                    absent.append(k)
            if missing or absent or not kernels:
                why = []
                if missing:
                    why.append(f"wskazuje nieistniejące UUID {', '.join(missing)}")
                if absent:
                    why.append(f"wskazuje nieistniejące jądra {', '.join(sorted(absent)[:3])}")
                if not kernels:
                    why.append("nie ma żadnego wpisu z jądrem")
                r.fail(self.area, f"grub.cfg {'; '.join(why)}")
                regen = True
            else:
                r.ok(self.area, f"grub.cfg: wpisów jądra {len(kernels)}, wskazane UUID istnieją")
        if regen:
            self.ctx.action(70, self.area, "odtworzenie /boot/grub/grub.cfg (update-grub w chroot)",
                            lambda: self.chroot(["update-grub"], timeout=900))
        efi_pkgs = self.installed("grub-efi")
        pc_pkgs = [p for p in self.installed("grub-pc") if p in ("grub-pc", "grub-pc-bin")]
        layout = self.ctx.layout
        if "grub-pc" in pc_pkgs or (not efi_pkgs and pc_pkgs):
            self.check_grub_bios(layout)
        if efi_pkgs:
            self.check_grub_efi()
        if not efi_pkgs and not pc_pkgs:
            r.warn(self.area, "nie jest zainstalowany GRUB (grub-pc ani grub-efi): system uruchamia inny program rozruchowy")

    def check_grub_bios(self, layout):
        r = self.ctx.report
        area = f"Rozruch BIOS {self.area}"
        kind, desc = layout.get("mbr_code") or ("unknown", "?")
        problems = []
        if kind != "grub":
            problems.append(f"kod MBR: {desc}, a nie GRUB")
        else:
            sec0 = layout["sec0"]
            core_lba, = struct.unpack_from("<Q", sec0, 0x5C)
            disk = self.ctx.disk
            if not 0 < core_lba < disk.lbas:
                problems.append("GRUB w MBR wskazuje core.img poza dyskiem")
            else:
                core = disk.read(core_lba)
                if core.count(0) == len(core):
                    problems.append(f"core.img pod LBA {core_lba} jest pusty (zamazany)")
                if layout["scheme"] == "gpt":
                    bios = [p for p in layout["partitions"] if p.type == dk.BIOS_BOOT_GUID]
                    if not bios:
                        problems.append("dysk GPT bez partycji BIOS boot")
                    elif not any(p.start <= core_lba <= p.end for p in bios):
                        problems.append("core.img nie leży w partycji BIOS boot")
                else:
                    first = min((p.start for p in layout["partitions"]), default=2048)
                    if core_lba >= first and not any(p.start <= core_lba <= p.end for p in layout["partitions"]):
                        problems.append("core.img poza przerwą przed pierwszą partycją")
        if layout["scheme"] == "gpt" and not [p for p in layout["partitions"] if p.type == dk.BIOS_BOOT_GUID]:
            if os.path.isdir("/sys/firmware/efi"):
                r.info(area, "grub-pc na dysku GPT bez partycji BIOS boot: rozruch BIOS niemożliwy (UEFI działa osobno)")
                return
        if problems:
            r.fail(area, "; ".join(problems))
            self.ctx.action(60, area, f"instalacja GRUB w MBR {self.ctx.disk.path} (grub-install --target=i386-pc w chroot)",
                            lambda: self.chroot(["grub-install", "--target=i386-pc", "--recheck", self.ctx.disk.path],
                                                timeout=900))
        else:
            r.ok(area, "GRUB w MBR i core.img na miejscu")

    def check_grub_efi(self):
        r = self.ctx.report
        esp_mount = next((part for p, part in self.extra_mounts if p == "/boot/efi"), None)
        area = f"Rozruch UEFI {self.area}"
        if esp_mount is None:
            r.fail(area, "GRUB EFI zainstalowany, ale partycja EFI (/boot/efi) nie jest w fstab albo nie istnieje")
            self.ctx.nofix(area, "dodaj partycję EFI do /etc/fstab jako /boot/efi i uruchom naprawę ponownie")
            return
        eroot = safe_join(self.root, "/boot/efi")
        dist = None
        for name in (self.distro, "debian", "ubuntu"):
            cand = os.path.join(eroot, "EFI", name)
            found = next((os.path.join(os.path.join(eroot, "EFI"), d) for d in os.listdir(os.path.join(eroot, "EFI"))
                          if d.lower() == name), None) if os.path.isdir(os.path.join(eroot, "EFI")) else None
            if found:
                dist = found
                break
        problems = []
        if dist is None:
            problems.append(f"brak katalogu EFI\\{self.distro} na partycji EFI")
        else:
            names = {n.lower(): n for n in os.listdir(dist)}
            secure = bool(self.installed("shim-signed"))
            needed = ["grubx64.efi"] + (["shimx64.efi"] if secure else [])
            for n in needed:
                if n not in names or os.path.getsize(os.path.join(dist, names[n])) < 10000:
                    problems.append(f"brak lub uszkodzony {n}")
            if "grub.cfg" in names:
                with open(os.path.join(dist, names["grub.cfg"]), errors="replace") as fh:
                    stub = fh.read()
                for u in re.findall(r"([0-9a-fA-F]{8}-[0-9a-fA-F-]{27,})", stub):
                    if f"UUID={u}" not in self.ctx.block_ids():
                        problems.append(f"EFI\\{self.distro}\\grub.cfg wskazuje nieistniejące UUID {u}")
            elif secure:
                problems.append("brak EFI\\…\\grub.cfg (podpisany GRUB go wymaga)")
        fallback = os.path.join(eroot, "EFI", "BOOT")
        fb_exists = os.path.isdir(fallback) and any(n.lower() == "bootx64.efi" for n in os.listdir(fallback))
        if problems:
            r.fail(area, "; ".join(problems))
            cmd = ["grub-install", "--target=x86_64-efi", "--efi-directory=/boot/efi", f"--bootloader-id={self.distro}",
                   "--recheck"]
            if self.installed("shim-signed"):
                cmd.append("--uefi-secure-boot")
            if not os.path.isdir("/sys/firmware/efi"):
                cmd.append("--no-nvram")
            if not fb_exists:
                cmd.append("--force-extra-removable")
            self.ctx.action(60, area, "instalacja GRUB na partycji EFI (grub-install w chroot)",
                            lambda: self.chroot(cmd, timeout=900))
        else:
            r.ok(area, f"pliki GRUB{' i shim' if self.installed('shim-signed') else ''} na partycji EFI obecne")
        if not fb_exists:
            r.info(area, "brak EFI\\BOOT\\BOOTX64.EFI (ścieżka zapasowa): potrzebna tylko, gdy w NVRAM nie ma wpisu")

    # --- chroot ---
    def chroot(self, cmd, timeout=600):
        root = self.ctx.mount_part(self.part, rw=True)
        for point, part in self.extra_mounts:
            self.ctx.mount_part(part, rw=True, at=safe_join(root, point))
        binds = []
        for d in ("/dev", "/dev/pts", "/proc", "/sys", "/run"):
            target = os.path.join(root, d.lstrip("/"))
            if os.path.isdir(target):
                self.ctx.mounts.bind(d, target)
                binds.append(target)
        efivars = "/sys/firmware/efi/efivars"
        if os.path.isdir(efivars):
            t = os.path.join(root, efivars.lstrip("/"))
            if os.path.isdir(t):
                run(["mount", "-t", "efivarfs", "efivarfs", t])
                binds.append(t)
        try:
            code, out = run(["chroot", root] + cmd, timeout=timeout,
                            env={"PATH": "/usr/sbin:/usr/bin:/sbin:/bin", "LANG": "C.UTF-8", "DEBIAN_FRONTEND": "noninteractive"})
        finally:
            for t in reversed(binds):
                self.ctx.mounts.umount(t)
        tail = [l for l in out.splitlines() if l.strip()][-8:]
        if code != 0:
            raise OSError(f"{' '.join(cmd)} zakończone kodem {code}: " + " | ".join(tail))
        return f"{' '.join(cmd)}: OK" + (f" ({tail[-1]})" if tail else "")


def place_file(root, rel, src, mode, uid, gid, mtime, backup):
    dst = safe_parent(root, rel)
    if os.path.lexists(dst) and not os.path.isdir(dst):
        b = os.path.join(backup, rel.lstrip("/"))
        os.makedirs(os.path.dirname(b), exist_ok=True)
        try:
            shutil.copy2(dst, b, follow_symlinks=False)
        except OSError:
            pass
        os.unlink(dst)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    tmp = dst + ".aptester-tmp"
    shutil.copyfile(src, tmp)
    os.chown(tmp, uid, gid)
    os.chmod(tmp, stat.S_IMODE(mode))
    os.utime(tmp, (mtime, mtime))
    os.replace(tmp, dst)


def place_symlink(root, rel, target):
    dst = safe_parent(root, rel)
    if os.path.lexists(dst):
        if os.path.islink(dst) and os.readlink(dst) == target:
            return
        if os.path.isdir(dst) and not os.path.islink(dst):
            raise OSError(f"{rel}: w miejscu dowiązania jest katalog")
        os.unlink(dst)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    os.symlink(target, dst)
