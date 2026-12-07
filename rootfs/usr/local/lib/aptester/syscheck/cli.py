"""Polecenia aptester-system-check:
  scan DYSK [--level=quick|full]
      kontrola tylko do odczytu: tablica partycji, sektory rozruchowe, systemy plikow, Windows / Debian / Ubuntu
      (pliki systemowe, rejestr, jadro, GRUB, BCD, ESP)
  repair DYSK [--mode=auto|plan] [--media=auto|none|ID] [--scope=all|boot|files|fs] [--level=quick|full]
              [--unverified=no|yes] [--hiberfile=keep|remove] [--file=SCIEZKA ...]
      ta sama kontrola, plan naprawy i (w trybie auto) jej wykonanie, potem ponowna kontrola
  media [--json]
      nosniki instalacyjne Windows, Debiana i Ubuntu na innych dyskach (takze pliki ISO)
"""
import argparse
import json
import os
import shutil
import sys
import tempfile

from . import disk as dk
from . import linux as lx
from . import media as md
from . import windows as win
from .util import Report, Mounts, WORK, run, have, human, die, safe_parent, blkid_all
from .util import stamp as make_stamp

PHASES = {10: "tablica partycji", 20: "systemy plików", 30: "sektory rozruchowe", 40: "pliki systemowe",
          50: "pliki rozruchowe", 60: "program rozruchowy", 70: "konfiguracja rozruchu"}
SCOPE_NAMES = {"all": "wszystko", "boot": "rozruch", "files": "pliki systemowe", "fs": "systemy plików"}
SCOPES = {"all": set(PHASES), "boot": {10, 30, 50, 60, 70}, "files": {40}, "fs": {20}}


class Action:
    def __init__(self, phase, area, desc, fn):
        self.phase, self.area, self.desc, self.fn = phase, area, desc, fn


class Ctx:
    def __init__(self, report, mounts, disk, level, repairing=False, scope="all", allow_unverified=False,
                 remove_hiberfile=False, media=None, only_files=None, stamp=None):
        self.report = report
        self.mounts = mounts
        self.disk = disk
        self.level = level
        self.repairing = repairing
        self.scope = scope
        self.allow_unverified = allow_unverified
        self.remove_hiberfile = remove_hiberfile
        self.media = media or []
        self.only_files = only_files
        self.layout = {}
        self.actions = []
        self.data_os = []
        self.data_files = {}
        self.stamp = stamp or make_stamp()
        self.part_mounts = {}       # dev -> (punkt, rw)
        self.extra_parts = []       # woluminy LVM i odblokowane LUKS
        self.windows = []
        self.linuxes = []
        self._block_ids = None
        self._wim = None
        self._wim_done = {}
        self._debs = None
        self._squash = None
        self._tmp = []

    # --- naprawy ---
    def action(self, phase, area, desc, fn):
        if phase not in SCOPES[self.scope]:
            return
        if self.only_files is not None and phase == 40 and not any(f.lower() in desc.lower() for f in self.only_files):
            return
        self.actions.append(Action(phase, area, desc, fn))

    def nofix(self, area, message):
        if self.repairing:
            self.report.add("nofix", area, message)
        else:
            self.report.info(area, f"naprawa automatyczna niemożliwa: {message}")

    # --- montowanie ---
    def mount_part(self, part, rw=False, at=None, remove_hiberfile=False):
        dev = part.dev
        if not dev:
            return None
        cur = self.part_mounts.get(dev)
        if cur and (cur[1] or not rw) and (at is None or cur[0] == at):
            return cur[0]
        if cur:
            self.unmount_part(part)
        fstype = part.fstype
        if fstype == "ntfs":
            driver, opts = "ntfs-3g", ("rw" + (",remove_hiberfile" if remove_hiberfile else "")) if rw else "ro"
        elif fstype in ("ext2", "ext3", "ext4"):
            driver, opts = fstype, "rw" if rw else "ro,noload"
        elif fstype == "xfs":
            driver, opts = "xfs", "rw" if rw else "ro,norecovery"
        else:
            driver, opts = fstype, "rw" if rw else "ro"
        try:
            if at:
                code, out = run(["mount", "-t", driver, "-o", opts, dev, at])
                if code != 0:
                    raise OSError(out.strip())
                self.mounts.active.append(at)
                point = at
            else:
                point = self.mounts.mount(dev, driver, opts)
            if rw and os.statvfs(point).f_flag & os.ST_RDONLY:
                # ntfs-3g przy hibernacji Windows montuje "rw" po cichu tylko do odczytu.
                self.mounts.umount(point)
                raise OSError("hibernation: zamontowano tylko do odczytu")
        except OSError as exc:
            msg = str(exc)
            if rw and fstype == "ntfs" and "hibernat" in msg.lower():
                raise OSError("Windows jest w stanie hibernacji / szybkiego uruchamiania: zapis wymaga zgody na usunięcie "
                              "stanu hibernacji (ustawienie naprawy) albo pełnego wyłączenia Windows (shutdown /s /t 0)")
            if rw:
                raise OSError(f"nie da się zamontować {dev} do zapisu: {msg}")
            self.report.warn("Montowanie", f"{dev} ({fstype}): {msg}")
            return None
        self.part_mounts[dev] = (point, rw)
        return point

    def unmount_part(self, part):
        cur = self.part_mounts.pop(part.dev, None)
        if not cur:
            return
        # Najpierw zamontowane wewnatrz (np. /boot w systemie).
        for dev, (point, _) in sorted(self.part_mounts.items(), key=lambda x: -len(x[1][0])):
            if point.startswith(cur[0] + "/"):
                self.part_mounts.pop(dev)
                self.mounts.umount(point)
        self.mounts.umount(cur[0])

    def has_file(self, part, rel):
        root = self.mount_part(part)
        return bool(root and win.ci(root, rel))

    def partition_by_dev(self, dev):
        real = os.path.realpath(dev)
        for p in self.layout.get("partitions", []) + self.extra_parts:
            if p.dev and os.path.realpath(p.dev) == real:
                return p
        return None

    def block_ids(self):
        if self._block_ids is None:
            ids = {}
            for dev, fields in blkid_all().items():
                for key in ("UUID", "PARTUUID", "LABEL", "PARTLABEL"):
                    if dev and fields.get(key):
                        ids[f"{key}={fields[key]}"] = dev
                        ids[f"{key}={fields[key].lower()}"] = dev
            self._block_ids = ids
        return self._block_ids

    def tempdir(self, prefix):
        os.makedirs(WORK, exist_ok=True)
        d = tempfile.mkdtemp(prefix=prefix, dir=WORK)
        self._tmp.append(d)
        return d

    # --- zrodla plikow ---
    @property
    def wim(self):
        return self._wim

    def wim_files(self, w):
        """Pliki z install.wim/esd dla uszkodzonych plikow danej instalacji Windows (wypakowane naraz)."""
        if w.part.dev in self._wim_done:
            return self._wim_done[w.part.dev]
        found = {}
        wins = [m for m in self.media if m.medium["kind"] == "windows"]
        if wins and have("wimlib-imagex"):
            # Nosnik z ta sama kompilacja co system ma pierwszenstwo.
            best = None
            for m in wins:
                src = md.WimSource(m.path(m.medium["image"]), w.info)
                if best is None or src.build()[0] == str(w.info.get("build")):
                    best = src
            self._wim = best
            print(f"    nośnik Windows: {best.describe()}", flush=True)
            paths = [b.path for b in w.bad]
            found = {k.lower(): v for k, v in best.extract(paths).items()}
        elif wins:
            self.report.warn("Nośnik", "brak programu wimlib-imagex: plików z install.wim nie da się odczytać")
        self._wim_done[w.part.dev] = found
        return found

    def media_file(self, rel):
        for m in self.media:
            if m.medium["kind"] == "windows":
                p = win.ci(m.root, rel)
                if p:
                    return p
        return None

    def deb_index(self, lin):
        if self._debs is None:
            self._debs = md.DebIndex()
            for m in self.media:
                if m.medium["kind"] in ("debian", "ubuntu") and m.medium.get("pool"):
                    n = self._debs.add_dir(m.path(m.medium["pool"]))
                    print(f"    nośnik {m.medium['description']}: pakietów .deb {n}", flush=True)
        cache = os.path.join(lin.root, "var/cache/apt/archives")
        if cache not in self._debs.dirs:
            n = self._debs.add_dir(cache)
            if n:
                print(f"    pamięć podręczna apt systemu: pakietów .deb {n}", flush=True)
        return self._debs

    def squashfs_file(self, rel, md5):
        if self._squash is None:
            self._squash = []
            for m in self.media:
                for sq in m.medium.get("squashfs", []):
                    try:
                        self._squash.append(self.mounts.mount(m.path(sq), "squashfs", "ro", loop=True))
                    except OSError:
                        continue
        for root in self._squash:
            try:
                path = safe_parent(root, rel)
                if not os.path.lexists(path):
                    continue
                if md5 is None or (os.path.isfile(path) and lx.md5_of(path) == md5):
                    return path
            except OSError:
                continue
        return None

    def ntfs_code_donor(self, exclude):
        """Kod rozruchowy BOOTMGR (sektory 0-15) z innego woluminu NTFS w komputerze."""
        code, out = run(["lsblk", "-rpno", "NAME,FSTYPE"])
        for line in out.splitlines():
            parts = line.split()
            if len(parts) != 2 or parts[1] != "ntfs" or parts[0] == exclude.dev:
                continue
            try:
                with open(parts[0], "rb") as f:
                    data = f.read(16 * 512)
            except OSError:
                continue
            if dk.ntfs_code_kind(data)[0] == "bootmgr":
                return parts[0], data
        return None

    def write_ntfs_code(self, part, donor):
        size = 16 * 512
        with open(part.dev, "r+b") as f:
            own = bytearray(f.read(size))
            new = bytearray(donor[:size])
            new[3:0x54] = own[3:0x54]          # identyfikator i parametry woluminu (BPB) zostaja wlasne
            f.seek(0)
            f.write(new)
            total = int.from_bytes(own[0x28:0x30], "little")
            bps = int.from_bytes(own[0x0B:0x0D], "little") or 512
            f.seek(total * bps)               # kopia sektora 0 na koncu woluminu
            f.write(new[:512])
            f.flush()
            os.fsync(f.fileno())
        return "zapisano 16 sektorów kodu rozruchowego i kopię sektora 0"

    def cleanup(self):
        for d in self._tmp:
            shutil.rmtree(d, ignore_errors=True)
        if self._wim:
            self._wim.cleanup()


# --- kontrola ---

def check_partition(ctx, p):
    r = ctx.report
    disk = ctx.disk
    info = dk.blkid(p.dev) if p.dev else {}
    try:
        head = disk.read_bytes(p.start * disk.sector, 128 * 1024) if p.scheme in ("gpt", "mbr") else open(p.dev, "rb").read(131072)
    except OSError as exc:
        r.fail("Partycje", f"{p.label_text()}: odczyt początku partycji nieudany: {exc}")
        return
    p.fstype = info.get("TYPE") or dk.detect_fs(head)
    if not p.fstype and p.scheme in ("gpt", "mbr") and p.size > 16:
        # Zniszczony sektor 0: system plikow rozpoznajemy po kopii sektora rozruchowego.
        if disk.read(p.start + p.size - 1)[3:11] == b"NTFS    ":
            p.fstype = "ntfs"
            p.notes.append("rozpoznany po kopii sektora rozruchowego na końcu partycji")
        elif disk.read(p.start + 6)[82:90] == b"FAT32   ":
            p.fstype = "vfat"
            p.notes.append("rozpoznany po kopii sektora rozruchowego (sektor 6)")
    p.uuid = info.get("UUID")
    p.label = info.get("LABEL")
    size = human(p.size * disk.sector) if p.size else ""
    area = f"Partycja {p.dev or p.index}"
    r.info(area, f"{p.type_name() if p.scheme in ('gpt', 'mbr') else 'wolumin'} {size}, system plików: {p.fstype or 'nieznany'}"
                 f"{' (' + p.notes[0] + ')' if p.notes else ''}"
                 f"{', etykieta ' + p.label if p.label else ''}{', aktywna' if p.bootable else ''}")
    if not p.fstype and (p.is_esp() or p.type in (dk.MS_BASIC_GUID, 0x07)):
        r.fail(area, "nie rozpoznano systemu plików, a typ partycji wskazuje partycję Windows lub EFI: sektor "
                     "rozruchowy i jego kopia są zniszczone")
        ctx.nofix(area, "odzyskaj wolumin programem testdisk (Analyse → Advanced → Rebuild BS) albo photorec")
    if not p.dev:
        r.fail(area, "jądro nie widzi tej partycji (brak urządzenia /dev): tablica partycji zmieniona albo uszkodzona. "
                     "Po odtworzeniu tablicy partycji naprawa sprawdzi partycję ponownie")
        # Sektory rozruchowe da sie sprawdzic przez dysk (odczyt pod przesunieciem partycji), zapis dopiero po naprawie
        # tablicy, w drugim przebiegu.
        if p.fstype == "ntfs" and p.scheme in ("gpt", "mbr"):
            check_ntfs_vbr(ctx, p, head)
        elif p.fstype == "vfat" and p.scheme in ("gpt", "mbr"):
            check_fat_vbr(ctx, p, head)
        p.unreadable = True
        return
    vbr_ok = True
    if p.fstype == "ntfs" and p.scheme in ("gpt", "mbr"):
        vbr_ok = check_ntfs_vbr(ctx, p, head)
    elif p.fstype == "vfat" and p.scheme in ("gpt", "mbr"):
        vbr_ok = check_fat_vbr(ctx, p, head)
    if not vbr_ok:
        # Bez sektora rozruchowego wolumin sie nie zamontuje: kontrola systemu plikow dopiero po jego odtworzeniu.
        p.unreadable = True
        return
    elif p.fstype == "bitlocker" or info.get("TYPE") == "BitLocker":
        r.warn(area, "wolumin zaszyfrowany BitLockerem: plików Windows nie da się sprawdzić ani naprawić z tego systemu. "
                     "Odblokuj go w WinRE (manage-bde -unlock C: -RecoveryPassword …) i tam uruchom sfc/DISM")
        return
    elif p.fstype == "crypto_LUKS":
        r.warn(area, "wolumin zaszyfrowany LUKS: odblokuj go w terminalu (cryptsetup open "
                     f"{p.dev} sys) i uruchom test ponownie")
        return
    if p.fstype in dk.FSCK and not (p.is_esp() and p.fstype != "vfat"):
        status, msg, lines = dk.fs_check(p.dev, p.fstype, ctx.level == "full")
        r.add(status, area, msg, lines=lines if status != "ok" else [])
        if status in ("fail", "warn") and dk.FSCK[p.fstype][1]:
            ctx.action(20, area, f"naprawa systemu plików {p.fstype} ({' '.join(dk.FSCK[p.fstype][1])})",
                       lambda p=p: repair_fs(ctx, p))
        elif status == "fail":
            ctx.nofix(area, f"system plików {p.fstype}: automatyczna naprawa niedostępna; ręcznie: btrfs check --repair "
                            "(ryzykowne, najpierw kopia danych)")


def repair_fs(ctx, p):
    ctx.unmount_part(p)
    ok, msg, lines = dk.fs_repair(p.dev, p.fstype)
    for l in lines[-6:]:
        print(f"    {l}", flush=True)
    if not ok:
        raise OSError(msg)
    return msg


def check_ntfs_vbr(ctx, p, head):
    r = ctx.report
    disk = ctx.disk
    area = f"Partycja {p.dev}"
    sec0 = head[:512]
    prob = dk.ntfs_vbr_problems(sec0, p.size, p.start, disk.sector)
    total = int.from_bytes(sec0[0x28:0x30], "little") if not prob or sec0[3:11] == b"NTFS    " else 0
    bps = int.from_bytes(sec0[0x0B:0x0D], "little") or disk.sector
    backup_off = None
    if total and total * bps < p.size * disk.sector:
        backup_off = p.start * disk.sector + total * bps
    elif p.size:
        backup_off = (p.start + p.size - 1) * disk.sector
    backup = disk.read_bytes(backup_off, 512) if backup_off else b""
    bprob = dk.ntfs_vbr_problems(backup, p.size, p.start, disk.sector) if backup else ["brak"]
    p.code_kind = dk.ntfs_code_kind(head[:8192])
    if prob:
        r.fail(area, f"sektor rozruchowy NTFS uszkodzony: {'; '.join(prob)}")
        if not bprob:
            ctx.action(30, area, "odtworzenie sektora rozruchowego NTFS z kopii na końcu woluminu",
                       lambda: write_bytes(p.dev, 0, backup, ctx))
        else:
            ctx.nofix(area, "kopia sektora rozruchowego też jest uszkodzona: użyj testdisk (Advanced → Rebuild BS)")
        return False
    if bprob:
        r.warn(area, f"kopia sektora rozruchowego NTFS (koniec woluminu) uszkodzona: {'; '.join(bprob)}")
        ctx.action(30, area, "odtworzenie kopii sektora rozruchowego NTFS",
                   lambda: write_bytes(p.dev, backup_off - p.start * disk.sector, sec0, ctx))
    elif backup[:0x54] != sec0[:0x54]:
        r.warn(area, "kopia sektora rozruchowego NTFS różni się od sektora głównego")
    else:
        r.ok(area, "sektor rozruchowy NTFS i jego kopia poprawne")
    if bps != disk.sector:
        r.warn(area, f"rozmiar sektora woluminu ({bps} B) inny niż dysku ({disk.sector} B): wolumin z innej obudowy/kontrolera")
    hidden = dk.vbr_hidden_sectors(sec0)
    # Pole czyta tylko kod rozruchowy BIOS, czyli na dysku MBR (rozruch UEFI go nie uzywa).
    if p.scheme == "mbr" and p.start < 1 << 32 and p.index <= 4 and hidden != p.start:
        status = r.fail if p.bootable else r.warn
        status(area, f"pole „hidden sectors” = {hidden}, a partycja zaczyna się od {p.start} (po przeniesieniu lub "
                     "klonowaniu): kod rozruchowy przeczyta zły obszar („A disk read error occurred”)")
        ctx.action(30, area, f"poprawienie pola hidden sectors na {p.start} (sektor główny i kopia)",
                   lambda: fix_hidden(ctx, p, backup_off))
    r.info(area, f"kod rozruchowy woluminu: {p.code_kind[1]}")
    return True


def check_fat_vbr(ctx, p, head):
    r = ctx.report
    area = f"Partycja {p.dev}"
    sec0 = head[:512]
    prob = dk.fat_vbr_problems(sec0)
    fat32 = (sec0[82:90] == b"FAT32   " or head[6 * 512 + 82:6 * 512 + 90] == b"FAT32   "
             or (not prob and int.from_bytes(sec0[0x16:0x18], "little") == 0))
    if fat32:
        bk = int.from_bytes(sec0[0x32:0x34], "little") if not prob else 6
        bk = bk if 0 < bk < 32 else 6
        bps = 512 if prob else int.from_bytes(sec0[0x0B:0x0D], "little")
        backup = head[bk * bps:(bk + 3) * bps]
        bprob = dk.fat_vbr_problems(backup[:512])
        if prob and not bprob:
            r.fail(area, f"sektor rozruchowy FAT32 uszkodzony: {'; '.join(prob)}")
            # FSInfo (sektor 1) w kopii pochodzi z formatowania i ma nieaktualny licznik wolnych klastrow:
            # jesli biezacy jest poprawny, odtwarzamy tylko sektor 0 i 2.
            fsinfo = head[bps:2 * bps]
            if fsinfo[0:4] == b"RRaA" and fsinfo[484:488] == b"rrAa":
                ctx.action(30, area, f"odtworzenie sektora rozruchowego FAT32 z kopii (sektor {bk})",
                           lambda: (write_bytes(p.dev, 0, backup[:bps], ctx),
                                    write_bytes(p.dev, 2 * bps, backup[2 * bps:3 * bps], ctx))[0])
            else:
                ctx.action(30, area, f"odtworzenie sektora rozruchowego FAT32 z kopii (sektory {bk}–{bk + 2})",
                           lambda: write_bytes(p.dev, 0, backup, ctx))
            return False
        if prob:
            r.fail(area, f"sektor rozruchowy FAT32 i jego kopia uszkodzone: {'; '.join(prob)}")
            ctx.nofix(area, "użyj testdisk albo utwórz partycję EFI od nowa (mkfs.fat -F32) i odtwórz pliki rozruchowe")
            return False
        if bprob:
            r.warn(area, f"kopia sektora rozruchowego FAT32 (sektor {bk}) uszkodzona: {'; '.join(bprob)}")
            ctx.action(30, area, "odtworzenie kopii sektora rozruchowego FAT32",
                       lambda: write_bytes(p.dev, bk * bps, head[:3 * bps], ctx))
        else:
            r.ok(area, "sektor rozruchowy FAT32 i jego kopia poprawne")
    elif prob:
        r.fail(area, f"sektor rozruchowy FAT uszkodzony: {'; '.join(prob)} (FAT12/16 nie mają kopii)")
        ctx.nofix(area, "sformatuj partycję ponownie albo użyj testdisk")
        return False
    else:
        r.ok(area, "sektor rozruchowy FAT poprawny")
    return True


def write_bytes(dev, offset, data, ctx):
    part = ctx.partition_by_dev(dev)
    if part:
        ctx.unmount_part(part)
    with open(dev, "r+b") as f:
        f.seek(offset)
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    return f"zapisano {len(data)} B pod przesunięciem {offset}"


def fix_hidden(ctx, p, backup_off):
    ctx.unmount_part(p)
    with open(p.dev, "r+b") as f:
        for off in (0, (backup_off - p.start * ctx.disk.sector) if backup_off else None):
            if off is None:
                continue
            f.seek(off)
            sec = bytearray(f.read(512))
            if sec[3:11] != b"NTFS    ":
                continue
            sec[0x1C:0x20] = p.start.to_bytes(4, "little")
            f.seek(off)
            f.write(sec)
        f.flush()
        os.fsync(f.fileno())
    return "poprawiono"


def plan_table_repairs(ctx, layout):
    disk = ctx.disk
    for kind, desc in layout.get("repairs", []):
        area = "Tablica partycji"
        if kind == "gpt_primary":
            ctx.action(10, area, desc, lambda: (dk.rebuild_gpt(disk, layout, "primary"), disk.reread())[0])
        elif kind == "gpt_backup":
            ctx.action(10, area, desc, lambda: (dk.rebuild_gpt(disk, layout, "backup"), disk.reread())[0])
        elif kind == "protective_mbr":
            ctx.action(10, area, desc, lambda: (dk.write_protective_mbr(disk), disk.reread(), "zapisano")[2])
        elif kind == "mbr_flags":
            ctx.action(10, area, desc, lambda: fix_flags(disk))


def fix_flags(disk):
    sec = bytearray(disk.read(0))
    for i in range(4):
        if sec[446 + 16 * i] not in (0, 0x80):
            sec[446 + 16 * i] = 0
    disk.write(0, bytes(sec))
    return "poprawiono"


def lvm_and_crypt(ctx, parts):
    """Woluminy LVM (aktywowane) i odblokowane wczesniej LUKS na partycjach dysku."""
    if any(p.fstype == "LVM2_member" for p in parts) and have("vgchange"):
        run(["vgchange", "-ay"], timeout=120)
        run(["udevadm", "settle"], timeout=60)
    out_parts = []
    for p in parts:
        if not p.dev or p.fstype not in ("LVM2_member", "crypto_LUKS"):
            continue
        code, out = run(["lsblk", "-J", "-p", "-o", "NAME,TYPE,FSTYPE", p.dev])
        try:
            tree = json.loads(out)["blockdevices"][0].get("children", [])
        except (ValueError, KeyError, IndexError):
            continue
        stack = list(tree)
        while stack:
            n = stack.pop()
            stack += n.get("children", [])
            fstype = n.get("fstype") or blkid_all().get(n["name"], {}).get("TYPE")
            if n.get("type") in ("lvm", "crypt") and fstype not in (None, "LVM2_member", "swap", "crypto_LUKS"):
                v = dk.Partition(0, 0, 0, None, "lvm" if n["type"] == "lvm" else "crypt")
                v.dev = n["name"]
                v.type_name = lambda n=n: f"wolumin {n['type'].upper()}"
                out_parts.append(v)
    return out_parts


def scan(ctx):
    r = ctx.report
    disk = ctx.disk
    r.section(f"Dysk {disk.path}")
    r.info("Dysk", f"{disk.model or 'dysk'} {human(disk.size)}, sektor {disk.sector} B, komputer uruchomiony w trybie "
                   f"{'UEFI' if os.path.isdir('/sys/firmware/efi') else 'BIOS'}")
    layout = dk.read_layout(disk, r)
    ctx.layout = layout
    plan_table_repairs(ctx, layout)
    devs = disk.partition_devices()
    parts = layout.get("partitions", [])
    for p in parts:
        p.dev = devs.get(p.start)
    if layout.get("mbr_code"):
        r.info("Tablica partycji", f"kod rozruchowy w MBR: {layout['mbr_code'][1]}")
    r.section("Partycje i systemy plików")
    for p in parts:
        check_partition(ctx, p)
    ctx.extra_parts = lvm_and_crypt(ctx, parts)
    for v in ctx.extra_parts:
        check_partition(ctx, v)
    r.section("Systemy operacyjne")
    for p in parts + ctx.extra_parts:
        if p.fstype not in ("ntfs", "ext2", "ext3", "ext4", "xfs", "btrfs") or p.is_esp() or getattr(p, "unreadable", False):
            continue
        root = ctx.mount_part(p)
        if not root:
            continue
        if win.is_windows(root):
            w = win.Windows(ctx, p, root)
            ctx.windows.append(w)
            w.check()
        elif lx.is_debian_like(root):
            l = lx.Linux(ctx, p, root)
            ctx.linuxes.append(l)
            l.check()
        else:
            ctx.unmount_part(p)
    if not ctx.windows and not ctx.linuxes:
        r.warn("Systemy", "nie znaleziono Windows 10/11, Ubuntu ani Debiana na tym dysku")
    r.section("Rozruch")
    esps = []
    for p in parts:
        if p.fstype == "vfat" and not getattr(p, "unreadable", False) and (p.is_esp() or ctx.has_file(p, "EFI")):
            root = ctx.mount_part(p)
            if root:
                esps.append((p, root))
    unreadable = [p for p in parts if p.is_esp() and (p, ctx.part_mounts.get(p.dev, (None,))[0]) not in esps]
    for p in unreadable:
        r.fail("Rozruch", f"partycja EFI {p.dev or p.index} jest nieczytelna (system plików {p.fstype or 'nierozpoznany'}): "
                          "firmware nie znajdzie programów rozruchowych")
    if layout.get("scheme") == "gpt" and not esps and not unreadable:
        r.warn("Rozruch", "brak partycji systemowej EFI: system na tym dysku uruchomi się tylko w trybie BIOS (jeśli w ogóle)")
    for w in ctx.windows:
        w.check_boot(layout, esps)
    uefi_now = os.path.isdir("/sys/firmware/efi")
    if layout.get("scheme") == "gpt" and not uefi_now and ctx.windows:
        r.warn("Rozruch", "Windows na dysku GPT uruchamia się tylko w trybie UEFI, a komputer jest teraz w trybie BIOS "
                          "(Legacy/CSM): przełącz tryb w ustawieniach płyty głównej")
    if layout.get("scheme") == "mbr" and uefi_now and ctx.windows and not esps:
        r.warn("Rozruch", "Windows na dysku MBR uruchamia się tylko w trybie BIOS (Legacy/CSM), a komputer jest teraz w "
                          "trybie UEFI: włącz CSM w ustawieniach płyty głównej")
    ctx.report.data["os"] = ctx.data_os
    ctx.report.data["files"] = ctx.data_files
    ctx.report.data["partitions"] = [{"index": p.index, "dev": p.dev, "start": p.start, "size": p.size,
                                      "type": p.type_name(), "fstype": p.fstype, "uuid": p.uuid, "label": p.label}
                                     for p in parts + ctx.extra_parts]


def run_actions(ctx, phases=None):
    r = ctx.report
    done = failed = 0
    for a in sorted(ctx.actions, key=lambda a: a.phase):
        if phases is not None and a.phase not in phases:
            continue
        print(f"... {PHASES[a.phase]}: {a.desc}", flush=True)
        try:
            msg = a.fn()
            r.add("fix", a.area, f"{a.desc}: {msg}")
            done += 1
        except Exception as exc:   # kazda naprawa niezaleznie: blad jednej nie zatrzymuje pozostalych
            r.fail(a.area, f"{a.desc}: NIEUDANE: {exc}")
            failed += 1
    return done, failed


def open_media(mounts, selection, target_disk):
    if selection == "none":
        return []
    exclude = {target_disk}
    live = md.live_medium_disk()
    if live:
        exclude.add(live)
    found = md.scan_media(mounts, sorted(exclude), use_cache=False)
    if selection != "auto":
        found = [m for m in found if m["id"] == selection]
        if not found:
            dev = selection.split(":", 1)[0]
            if os.path.basename(os.path.realpath(dev)).startswith(target_disk):
                die("nośnik leży na naprawianym dysku: skopiuj ISO na inny dysk lub pendrive")
            die(f"nie znaleziono nośnika {selection}; lista: aptester-system-check media")
    opened = []
    for m in found:
        try:
            opened.append(md.OpenMedium(mounts, m))
            print(f"INFO: [Nośnik] {m['description']} ({m['id']})", flush=True)
        except OSError as exc:
            print(f"UWAGA: [Nośnik] {m['id']}: nie da się zamontować: {exc}", flush=True)
    if not opened:
        print("INFO: [Nośnik] nie znaleziono nośnika instalacyjnego: naprawa użyje tylko kopii z dysku (WinSxS, pamięć apt)",
              flush=True)
    return opened


def target_disk(path):
    if not path.startswith("/dev/") or not os.path.exists(path):
        die(f"nie ma takiego dysku: {path}")
    name = os.path.basename(os.path.realpath(path))
    if not os.path.isdir(f"/sys/block/{name}"):
        die(f"{path} nie jest całym dyskiem (podaj np. /dev/sda, nie /dev/sda1)")
    return name


def cmd_scan(args):
    name = target_disk(args.disk)
    report = Report("scan", args.disk)
    mounts = Mounts()
    ctx = Ctx(report, mounts, dk.Disk(args.disk), args.level)
    try:
        scan(ctx)
        if ctx.actions:
            report.section("Możliwe naprawy (test „System: napraw”)")
            for a in sorted(ctx.actions, key=lambda a: a.phase):
                print(f"  - [{a.area}] {a.desc}", flush=True)
            report.data["possible_repairs"] = [{"area": a.area, "action": a.desc} for a in ctx.actions]
    finally:
        mounts.cleanup()
        ctx.cleanup()
    finish(report, f"system-{name}-{ctx.stamp}.json")


def cmd_repair(args):
    name = target_disk(args.disk)
    if name == md.live_medium_disk():
        die("to dysk, z którego uruchomiono APTester: naprawa niedozwolona")
    report = Report("repair", args.disk)
    mounts = Mounts()
    media = open_media(mounts, args.media, name) if args.scope in ("all", "files", "boot") else []
    ctx = Ctx(report, mounts, dk.Disk(args.disk), args.level, repairing=True, scope=args.scope,
              allow_unverified=args.unverified == "yes", remove_hiberfile=args.hiberfile == "remove",
              media=media, only_files=args.file)
    try:
        scan(ctx)
        report.section("Plan naprawy")
        if not ctx.actions:
            print("Brak napraw do wykonania.", flush=True)
        for a in sorted(ctx.actions, key=lambda a: a.phase):
            print(f"  {a.phase // 10}. [{PHASES[a.phase]}] [{a.area}] {a.desc}", flush=True)
        report.data["plan"] = [{"phase": PHASES[a.phase], "area": a.area, "action": a.desc} for a in ctx.actions]
        if args.mode == "plan":
            print("\nTryb planu: na dysku nic nie zapisano.", flush=True)
            mounts.cleanup()
            ctx.cleanup()
            finish(report, f"repair-plan-{name}-{ctx.stamp}.json")
            return
        table_fix = any(a.phase == 10 for a in ctx.actions)
        if table_fix:
            # Najpierw tablica partycji: dopoki jest uszkodzona, jadro nie widzi partycji, a pozostale naprawy
            # (sektory rozruchowe, pliki) potrzebuja ich urzadzen. Potem ponowna kontrola i drugi przebieg.
            report.section("Wykonanie naprawy: tablica partycji")
            done, failed = run_actions(ctx, phases={10})
            mounts.cleanup()
            ctx.cleanup()
            ctx.disk.reread()
            report.section("Ponowna kontrola po naprawie tablicy partycji")
            mounts = Mounts()
            ctx = Ctx(report, mounts, dk.Disk(args.disk), args.level, repairing=True, scope=args.scope,
                      allow_unverified=args.unverified == "yes", remove_hiberfile=args.hiberfile == "remove",
                      media=open_media(mounts, args.media, name) if args.scope in ("all", "files", "boot") else [],
                      only_files=args.file, stamp=ctx.stamp)
            scan(ctx)
            ctx.actions = [a for a in ctx.actions if a.phase != 10]
            if ctx.actions:
                report.section("Plan naprawy (drugi przebieg)")
                for a in sorted(ctx.actions, key=lambda a: a.phase):
                    print(f"  {a.phase // 10}. [{PHASES[a.phase]}] [{a.area}] {a.desc}", flush=True)
        else:
            done = failed = 0
        if ctx.actions:
            report.section("Wykonanie naprawy")
            d2, f2 = run_actions(ctx)
            done, failed = done + d2, failed + f2
        report.data["executed"] = {"done": done, "failed": failed}
    finally:
        mounts.cleanup()
        ctx.cleanup()
    ctx.disk.reread()
    report.section("Kontrola po naprawie")
    after = Report("scan", args.disk)
    mounts2 = Mounts()
    ctx2 = Ctx(after, mounts2, dk.Disk(args.disk), "quick" if args.level == "quick" else args.level)
    try:
        scan(ctx2)
    finally:
        mounts2.cleanup()
        ctx2.cleanup()
    report.data["after"] = {"result": after.worst(), "items": after.items}
    remaining = [i for i in after.items if i["status"] == "fail"]
    report.section("Podsumowanie")
    if remaining:
        limited = f" Naprawa obejmowała tylko: {SCOPE_NAMES[args.scope]}." if args.scope != "all" else ""
        report.fail("Wynik", f"po naprawie zostały problemy ({len(remaining)}).{limited}",
                    lines=[f"[{i['area']}] {i['message']}" for i in remaining])
        nofix = [i for i in report.items if i["status"] == "nofix"]
        if nofix:
            print("Co dalej (komunikaty wyżej, „BRAK NAPRAWY”):", flush=True)
            for i in nofix:
                print(f"  - [{i['area']}] {i['message']}", flush=True)
    else:
        report.ok("Wynik", "kontrola po naprawie nie znalazła błędów: system powinien się uruchomić")
    finish(report, f"repair-{name}-{ctx.stamp}.json", after=after)


def finish(report, filename, after=None):
    path = report.save(filename)
    print(f"\nPlik JSON z wynikami: {path}", flush=True)
    result = after.worst() if after else report.worst()
    print(f"WYNIK: {result}", flush=True)
    sys.exit(1 if result == "BLAD" else 0)


def cmd_media(args):
    mounts = Mounts()
    exclude = []
    live = md.live_medium_disk()
    if live:
        exclude.append(live)
    try:
        found = md.scan_media(mounts, exclude, use_cache=not args.fresh)
    finally:
        mounts.cleanup()
    if args.json:
        print(json.dumps(found, ensure_ascii=False))
        return
    if not found:
        print("Nie znaleziono nośników instalacyjnych Windows, Debiana ani Ubuntu.")
        print("Podłącz pendrive lub płytę instalacyjną albo dysk z plikiem ISO (w katalogu głównym lub do dwóch poziomów niżej).")
        return
    for m in found:
        print(f"{m['id']}\t{m['kind']}\t{m['description']}")


def main(argv=None):
    ap = argparse.ArgumentParser(prog="aptester-system-check", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("scan")
    s.add_argument("disk")
    s.add_argument("--level", choices=["quick", "full"], default="quick")
    rp = sub.add_parser("repair")
    rp.add_argument("disk")
    rp.add_argument("--mode", choices=["auto", "plan"], default="plan")
    rp.add_argument("--media", default="auto")
    rp.add_argument("--scope", choices=list(SCOPES), default="all")
    rp.add_argument("--level", choices=["quick", "full"], default="quick")
    rp.add_argument("--unverified", choices=["no", "yes"], default="no")
    rp.add_argument("--hiberfile", choices=["keep", "remove"], default="keep")
    rp.add_argument("--file", action="append", help="napraw tylko te pliki (fragment ścieżki), można powtarzać")
    m = sub.add_parser("media")
    m.add_argument("--json", action="store_true")
    m.add_argument("--fresh", action="store_true")
    args = ap.parse_args(argv)
    if os.geteuid() != 0:
        die("wymagane uprawnienia root")
    {"scan": cmd_scan, "repair": cmd_repair, "media": cmd_media}[args.cmd](args)


if __name__ == "__main__":
    main()
