"""Windows 10 i 11: wersja, rejestr, pliki systemowe i sterowniki startowe, rozruch UEFI (ESP, BCD) i BIOS
(MBR, sektor rozruchowy, bootmgr). Naprawa plikow z magazynu WinSxS tego systemu albo z install.wim/esd nosnika.

Plik z nosnika trafia na dysk tylko wtedy, gdy jego skrot jest w katalogach podpisow naprawianego systemu, czyli
Windows uznaje go za swoj (ta sama wersja pliku). Inaczej komunikat, chyba ze uzytkownik zezwoli na pliki
niezweryfikowane.
"""
import os
import re
import shutil
import struct

from . import disk as dk
from . import pe
from . import regf
from .media import case_insensitive
from .util import run, have, human

CATROOT = "Windows/System32/CatRoot/{F750E6C3-38EE-11D1-85E5-00C04FC295EE}"
CATALOG_DIRS = [CATROOT, "Windows/WinSxS/Catalogs", "Windows/servicing/Packages"]
HIVES = ["SYSTEM", "SOFTWARE", "SAM", "SECURITY", "DEFAULT"]
HIVES_REQUIRED = {"SYSTEM", "SOFTWARE"}
# Pliki, bez ktorych Windows nie dojdzie do ekranu logowania.
CRITICAL = [
    "Windows/System32/winload.efi", "Windows/System32/winload.exe", "Windows/System32/winresume.efi",
    "Windows/System32/ntoskrnl.exe", "Windows/System32/hal.dll", "Windows/System32/ci.dll",
    "Windows/System32/kdcom.dll", "Windows/System32/bootvid.dll", "Windows/System32/PSHED.dll",
    "Windows/System32/drivers/clfs.sys", "Windows/System32/drivers/tm.sys", "Windows/System32/smss.exe",
    "Windows/System32/csrss.exe", "Windows/System32/csrsrv.dll", "Windows/System32/basesrv.dll",
    "Windows/System32/winsrv.dll", "Windows/System32/sxssrv.dll", "Windows/System32/wininit.exe",
    "Windows/System32/winlogon.exe", "Windows/System32/services.exe", "Windows/System32/lsass.exe",
    "Windows/System32/lsasrv.dll", "Windows/System32/svchost.exe", "Windows/System32/userinit.exe",
    "Windows/System32/LogonUI.exe", "Windows/System32/ntdll.dll", "Windows/System32/kernel32.dll",
    "Windows/System32/KernelBase.dll", "Windows/System32/advapi32.dll", "Windows/System32/sechost.dll",
    "Windows/System32/rpcrt4.dll", "Windows/System32/user32.dll", "Windows/System32/win32u.dll",
    "Windows/System32/gdi32.dll", "Windows/System32/gdi32full.dll", "Windows/System32/msvcrt.dll",
    "Windows/System32/ucrtbase.dll", "Windows/System32/combase.dll", "Windows/System32/bcrypt.dll",
    "Windows/System32/bcryptprimitives.dll", "Windows/System32/win32k.sys", "Windows/System32/win32kbase.sys",
    "Windows/System32/win32kfull.sys", "Windows/System32/cmd.exe", "Windows/explorer.exe",
    "Windows/System32/drivers/ntfs.sys", "Windows/System32/drivers/disk.sys", "Windows/System32/drivers/partmgr.sys",
    "Windows/System32/drivers/volmgr.sys", "Windows/System32/drivers/volmgrx.sys", "Windows/System32/drivers/mountmgr.sys",
    "Windows/System32/drivers/classpnp.sys", "Windows/System32/drivers/storport.sys", "Windows/System32/drivers/stornvme.sys",
    "Windows/System32/drivers/storahci.sys", "Windows/System32/drivers/pci.sys", "Windows/System32/drivers/acpi.sys",
    "Windows/System32/drivers/Wdf01000.sys", "Windows/System32/drivers/cng.sys", "Windows/System32/drivers/ksecdd.sys",
    "Windows/System32/drivers/fltMgr.sys", "Windows/System32/drivers/volsnap.sys", "Windows/System32/drivers/fvevol.sys",
    "Windows/System32/drivers/msrpc.sys", "Windows/System32/drivers/WppRecorder.sys", "Windows/System32/drivers/ACPIEx.sys",
]
FULL_DIRS = ["Windows/System32", "Windows/SysWOW64", "Windows/Boot", "Windows"]
FULL_SKIP = {"config", "logfiles", "catroot", "catroot2", "spool", "tasks", "winevt", "sru", "wdi", "driverstore",
             "microsoft", "wbem\\repository", "dism", "sleepstudy", "grouppolicy", "grouppolicyusers"}
HIBER_MAGIC = (b"hibr", b"HIBR", b"wake", b"WAKE", b"RSTR")


def ci(root, rel):
    """Sciezka bez rozrozniania wielkosci liter albo None."""
    return case_insensitive(root, rel)


def is_windows(root):
    return ci(root, "Windows/System32/config/SYSTEM") is not None


class WinInfo(dict):
    pass


def read_version(root):
    info = WinInfo(name="Windows", build=None, ubr=None, edition=None, display=None, arch=None)
    path = ci(root, "Windows/System32/config/SOFTWARE")
    try:
        hive = regf.Hive.open(path)
        cv = "Microsoft\\Windows NT\\CurrentVersion"
        info["name"] = hive.value(cv, "ProductName", "Windows")
        info["build"] = hive.value(cv, "CurrentBuildNumber") or hive.value(cv, "CurrentBuild")
        info["ubr"] = hive.value(cv, "UBR")
        info["edition"] = hive.value(cv, "EditionID")
        info["display"] = hive.value(cv, "DisplayVersion") or hive.value(cv, "ReleaseId")
    except (OSError, regf.HiveError, TypeError):
        pass
    # Windows 11 przedstawia sie w rejestrze jako "Windows 10": rozroznia go numer kompilacji.
    try:
        if info["build"] and int(info["build"]) >= 22000:
            info["name"] = info["name"].replace("Windows 10", "Windows 11")
    except ValueError:
        pass
    try:
        hive = regf.Hive.open(ci(root, "Windows/System32/config/SYSTEM"))
        cs = current_control_set(hive)
        info["arch"] = hive.value(f"{cs}\\Control\\Session Manager\\Environment", "PROCESSOR_ARCHITECTURE")
    except (OSError, regf.HiveError, TypeError):
        pass
    return info


def current_control_set(hive):
    current = hive.value("Select", "Current", 1)
    return f"ControlSet{int(current):03d}"


def boot_drivers(root):
    """[(nazwa uslugi, sciezka wzgledna, Start)] sterownikow uruchamianych przy starcie (Start 0 i 1)."""
    hive = regf.Hive.open(ci(root, "Windows/System32/config/SYSTEM"))
    cs = current_control_set(hive)
    services = hive.key(f"{cs}\\Services")
    out = []
    if services is None:
        raise regf.HiveError(f"brak klucza {cs}\\Services")
    for svc in services.subkeys():
        try:
            start = svc.value("Start")
            stype = svc.value("Type")
        except regf.HiveError:
            continue
        if start not in (0, 1) or stype not in (1, 2):
            continue
        image = svc.value("ImagePath") or f"System32\\drivers\\{svc.name}.sys"
        out.append((svc.name, normalize_image_path(image), start))
    return out


def normalize_image_path(image):
    p = image.strip().strip('"').replace("\\", "/")
    p = re.sub(r"^/\?\?/[A-Za-z]:/", "", p)
    p = re.sub(r"^[A-Za-z]:/", "", p)
    p = re.sub(r"^/?SystemRoot/", "Windows/", p, flags=re.I)
    p = re.sub(r"^%SystemRoot%/", "Windows/", p, flags=re.I)
    if p.lower().startswith("system32/"):
        p = "Windows/" + p
    return p.lstrip("/")


def load_catalogs(root):
    store = pe.CatalogStore()
    for rel in CATALOG_DIRS:
        path = ci(root, rel)
        if path:
            store.add_dir(path)
    return store


def hibernated(root):
    path = ci(root, "hiberfil.sys")
    if not path:
        return False
    try:
        with open(path, "rb") as f:
            return f.read(4) in HIBER_MAGIC
    except OSError:
        return False


class Windows:
    """Jedna instalacja Windows na partycji."""

    def __init__(self, ctx, part, root):
        self.ctx = ctx
        self.part = part
        self.root = root
        self.area = f"Windows ({part.dev})"
        self.info = read_version(root)
        self.catalogs = None
        self.bad = []          # FileCheck do naprawy
        self.sxs_index = None

    # --- kontrola ---
    def check(self):
        r = self.ctx.report
        i = self.info
        build = f"{i['build']}.{i['ubr']}" if i["ubr"] is not None else str(i["build"])
        r.info(self.area, f"{i['name']} {i['display'] or ''} (kompilacja {build}, {i['edition'] or '?'}, "
                          f"architektura {i['arch'] or '?'})".replace("  ", " "))
        self.ctx.data_os.append({"os": "windows", "partition": self.part.dev, **i})
        if hibernated(self.root):
            self.hibernated = True
            r.warn(self.area, "Windows wyłączono z szybkim uruchamianiem albo hibernacją. Odczyt jest bezpieczny, ale "
                              "zapis (naprawa) wymaga usunięcia stanu hibernacji: zaznacz to w ustawieniach naprawy")
        else:
            self.hibernated = False
        self.check_hives()
        self.catalogs = load_catalogs(self.root)
        if self.catalogs.files < 50:
            r.fail(self.area, f"katalogów podpisów jest tylko {self.catalogs.files}: magazyn CatRoot jest uszkodzony, "
                              "pliki systemowe nie dadzą się zweryfikować")
        else:
            r.ok(self.area, f"katalogi podpisów: {self.catalogs.files}, skrótów: {len(self.catalogs)}")
        self.check_files()

    def check_hives(self):
        r = self.ctx.report
        for name in HIVES:
            path = ci(self.root, f"Windows/System32/config/{name}")
            if not path:
                (r.fail if name in HIVES_REQUIRED else r.warn)(self.area, f"rejestr: brak pliku {name}")
                self.plan_hive(name, "brak pliku")
                continue
            try:
                problems = regf.Hive.open(path).problems()
            except (OSError, regf.HiveError) as exc:
                problems = [f"nieczytelny: {exc}"]
            structural = [p for p in problems if not p.startswith("niezakończony zapis")]
            if structural:
                r.fail(self.area, f"rejestr {name}: {'; '.join(structural)}")
                self.plan_hive(name, "; ".join(structural))
            elif problems:
                logs = [ci(self.root, f"Windows/System32/config/{name}.LOG{n}") for n in (1, 2)]
                if any(l and os.path.getsize(l) > 0 for l in logs):
                    r.warn(self.area, f"rejestr {name}: {problems[0]}")
                else:
                    r.fail(self.area, f"rejestr {name}: niezakończony zapis, a pliki .LOG1/.LOG2 są puste albo ich brak")
            else:
                r.ok(self.area, f"rejestr {name}: budowa poprawna")

    def plan_hive(self, name, why):
        """Kopia RegBack (Windows 10 do 1709 i systemy z wlaczonym EnableBackup) zamiast uszkodzonego pliku."""
        back = ci(self.root, f"Windows/System32/config/RegBack/{name}")
        ok_back = False
        if back and os.path.getsize(back) > 0:
            try:
                ok_back = not [p for p in regf.Hive.open(back).problems() if not p.startswith("niezakończony")]
            except (OSError, regf.HiveError):
                ok_back = False
        if ok_back:
            target = f"Windows/System32/config/{name}"
            self.ctx.action(40, self.area, f"przywrócenie rejestru {name} z kopii RegBack (stan z dnia jej utworzenia)",
                            lambda: self.copy_in(back, target, from_root=True))
        else:
            self.ctx.nofix(self.area, f"rejestr {name} ({why}): brak poprawnej kopii w RegBack, a nośnik instalacyjny "
                                      "zawiera tylko rejestr nowego systemu. Uruchom z nośnika Windows: Napraw komputer → "
                                      "Rozwiązywanie problemów → Przywracanie systemu (punkt przywracania)")

    def check_files(self):
        r = self.ctx.report
        build = self.info.get("build")
        targets = {}
        for rel in CRITICAL:
            targets[rel.lower()] = (rel, True, "plik krytyczny")
        try:
            drivers = boot_drivers(self.root)
            r.ok(self.area, f"sterowniki startowe w rejestrze: {len(drivers)}")
            for name, rel, start in drivers:
                if rel.lower().startswith("windows/"):
                    targets.setdefault(rel.lower(), (rel, start == 0, f"sterownik startowy {name}"))
        except (OSError, regf.HiveError) as exc:
            r.warn(self.area, f"nie odczytano listy sterowników startowych z rejestru SYSTEM: {exc}")
        if self.ctx.level == "full":
            for rel in self.full_listing():
                targets.setdefault(rel.lower(), (rel, False, "plik systemowy"))
        counts = {"ok": 0, "corrupt": 0, "missing": 0, "suspect": 0, "unknown": 0}
        bad_lines, unknown_lines = [], []
        total = len(targets)
        for n, (rel, critical, kind) in enumerate(sorted(targets.values())):
            if n and n % 2000 == 0:
                print(f"    sprawdzono {n} z {total} plików", flush=True)
            path = ci(self.root, rel)
            if path is None:
                res = pe.FileCheck(rel, "missing", "brak pliku")
            else:
                res = pe.check_file(path, self.catalogs, display=rel, build=build)
            counts[res.status] += 1
            if res.status in ("corrupt", "missing") or (res.status == "suspect" and critical):
                res.critical = critical
                res.kind = kind
                self.bad.append(res)
                bad_lines.append(f"{rel}: {res.reason} ({kind})")
            elif res.status in ("unknown", "suspect"):
                unknown_lines.append(f"{rel}: {res.reason}")
        self.ctx.data_files.setdefault(self.part.dev, {})["windows"] = {
            "checked": total, "counts": counts, "bad": [b.to_dict() for b in self.bad], "unverified": unknown_lines}
        summary = (f"sprawdzono {total} plików ({'pełna lista' if self.ctx.level == 'full' else 'krytyczne i sterowniki startowe'}): "
                   f"poprawne {counts['ok']}, uszkodzone {counts['corrupt']}, brakujące {counts['missing']}, "
                   f"podejrzane {counts['suspect']}, niezweryfikowane {counts['unknown']}")
        if self.bad:
            r.fail(self.area, summary, lines=bad_lines)
        else:
            r.ok(self.area, summary)
        if unknown_lines:
            r.info(self.area, f"pliki bez potwierdzenia ({len(unknown_lines)}): zwykle sterowniki i programy innych firm albo "
                              "pozostałości po aktualizacji Windows", lines=unknown_lines[:15])
        for res in self.bad:
            self.plan_file(res)

    def full_listing(self):
        out = []
        sys32 = ci(self.root, "Windows")
        for top in FULL_DIRS:
            base = ci(self.root, top)
            if not base:
                continue
            recursive = top != "Windows"
            for dirpath, dirnames, names in os.walk(base):
                rel_dir = os.path.relpath(dirpath, os.path.dirname(sys32)).replace(os.sep, "/")
                if not recursive:
                    dirnames[:] = []
                else:
                    dirnames[:] = [d for d in dirnames if d.lower() not in FULL_SKIP]
                for name in names:
                    if os.path.splitext(name)[1].lower() in pe.PE_EXTENSIONS:
                        out.append(f"{rel_dir}/{name}")
        return out

    # --- naprawa plikow ---
    def plan_file(self, res):
        rel = res.path
        if not self.ctx.repairing:
            return
        src, how = self.find_source(rel, res)
        if src:
            self.ctx.action(40, self.area, f"{rel}: zastąpienie plikiem {how}",
                            lambda s=src, t=rel: self.copy_in(s, t))
        else:
            self.ctx.nofix(self.area, f"{rel}: {how}")

    def find_source(self, rel, res):
        """(plik zrodlowy, opis) albo (None, powod braku naprawy)."""
        build = self.info.get("build")
        candidates = []
        for path in self.sxs_candidates(rel):
            try:
                sha1, sha256, version = pe.digests_of(path)
            except OSError:
                continue
            if sha1 in self.catalogs or sha256 in self.catalogs:
                candidates.append((path, version, "z magazynu WinSxS tego systemu"))
        media = self.ctx.wim_files(self)
        mfile = media.get(rel.lower())
        unverified = None
        if mfile:
            sha1, sha256, version = pe.digests_of(mfile)
            if sha1 in self.catalogs or sha256 in self.catalogs:
                candidates.append((mfile, version, f"z nośnika ({self.ctx.wim.describe()})"))
            else:
                unverified = (mfile, version)
        want = res.version
        if want:
            exact = [c for c in candidates if c[1] == want]
            if exact:
                return exact[0][0], f"{exact[0][2]}, wersja {want} zweryfikowana katalogiem podpisów"
        same_build = [c for c in candidates if not build or not c[1] or c[1].startswith(f"10.0.{build}.")
                      or not c[1].startswith("10.0.")]
        if same_build:
            best = max(same_build, key=lambda c: version_key(c[1]))
            return best[0], f"{best[2]}, wersja {best[1] or '?'} zweryfikowana katalogiem podpisów"
        if unverified and self.ctx.allow_unverified:
            return unverified[0], (f"z nośnika, wersja {unverified[1] or '?'} NIEZWERYFIKOWANA (inna kompilacja niż "
                                   "system: Windows może się nie uruchomić albo działać niestabilnie)")
        if unverified:
            return None, (f"na nośniku jest wersja {unverified[1] or '?'}, a system ma inną (kompilacja {build}.{self.info.get('ubr')}). "
                          "Użyj nośnika z tą samą wersją Windows, zezwól w ustawieniach na pliki niezweryfikowane albo "
                          "uruchom z nośnika: DISM /Image:C:\\ /Cleanup-Image /RestoreHealth /Source:wim:D:\\sources\\install.wim:1 "
                          "i sfc /scannow /offbootdir=C:\\ /offwindir=C:\\Windows")
        if self.ctx.wim is None:
            return None, ("brak poprawnej kopii w magazynie WinSxS, a nie wskazano nośnika Windows z install.wim/esd: "
                          "podłącz pendrive lub płytę instalacyjną Windows (albo ISO na innym dysku) i uruchom naprawę ponownie")
        return None, ("pliku nie ma ani w magazynie WinSxS, ani na nośniku. Uruchom z nośnika: sfc /scannow "
                      "/offbootdir=C:\\ /offwindir=C:\\Windows")

    def sxs_candidates(self, rel):
        if self.sxs_index is None:
            self.sxs_index = {}
            base = ci(self.root, "Windows/WinSxS")
            if base:
                print("    indeksowanie magazynu WinSxS…", flush=True)
                for entry in os.scandir(base):
                    if not entry.is_dir() or entry.name.lower() in ("backup", "catalogs", "manifests", "temp",
                                                                     "installtemp", "fusionresources"):
                        continue
                    try:
                        for f in os.scandir(entry.path):
                            if f.is_file():
                                self.sxs_index.setdefault(f.name.lower(), []).append(f.path)
                    except OSError:
                        continue
        name = os.path.basename(rel).lower()
        d = rel.lower()
        if "/syswow64/" in d:
            prefixes = ("wow64_", "x86_")
        elif (self.info.get("arch") or "").upper() == "X86":
            prefixes = ("x86_",)
        elif (self.info.get("arch") or "").upper() == "ARM64":
            prefixes = ("arm64_",)
        else:
            prefixes = ("amd64_",)
        return [p for p in self.sxs_index.get(name, []) if os.path.basename(os.path.dirname(p)).lower().startswith(prefixes)]

    def copy_in(self, src, rel, from_root=False):
        """Kopiuje plik na naprawiany wolumin. Uszkodzony plik trafia do APTester-backup. Istniejacy plik jest
        nadpisywany w miejscu: zostaja jego uprawnienia NTFS i twarde dowiazania (WinSxS)."""
        root = self.ctx.mount_part(self.part, rw=True, remove_hiberfile=self.ctx.remove_hiberfile)
        if from_root:
            src = os.path.join(root, os.path.relpath(src, self.root))
        target = ci(root, rel)
        backup_dir = os.path.join(root, "APTester-backup", self.ctx.stamp)
        if target and os.path.exists(target):
            dst_backup = os.path.join(backup_dir, rel)
            os.makedirs(os.path.dirname(dst_backup), exist_ok=True)
            shutil.copyfile(target, dst_backup)
            with open(src, "rb") as s, open(target, "r+b") as t:
                shutil.copyfileobj(s, t, 1 << 20)
                t.truncate()
                t.flush()
                os.fsync(t.fileno())
        else:
            parent = ci(root, os.path.dirname(rel))
            if parent is None:
                parent = os.path.join(root, os.path.dirname(rel))
                os.makedirs(parent, exist_ok=True)
            target = os.path.join(parent, os.path.basename(rel))
            shutil.copyfile(src, target)
            copy_ntfs_acl(parent, target)
        if pe.digests_of(target)[:2] != pe.digests_of(src)[:2]:
            raise OSError("po skopiowaniu skrót pliku się nie zgadza")
        return f"skopiowano {human(os.path.getsize(target))}"

    # --- rozruch ---
    def check_boot(self, layout, esps):
        r = self.ctx.report
        if layout["scheme"] == "gpt":
            if not esps:
                r.fail(self.area, "dysk GPT bez partycji systemowej EFI: Windows nie uruchomi się. Utworzenie ESP wymaga "
                                  "miejsca na dysku: z nośnika Windows wykonaj diskpart (create partition efi) i bcdboot")
                return
            for esp, root in self.windows_esps(esps):
                self.check_esp(esp, root)
        else:
            self.check_bios(layout)
            for esp, root in self.windows_esps(esps):
                if ci(root, "EFI/Microsoft"):
                    self.check_esp(esp, root)

    @staticmethod
    def windows_esps(esps):
        """Partycje EFI z menedzerem rozruchu Windows; bez takiej: pierwsza partycja EFI (tam trafia naprawa)."""
        with_ms = [(e, root) for e, root in esps if ci(root, "EFI/Microsoft")]
        return with_ms or esps[:1]

    def check_esp(self, esp, root):
        r = self.ctx.report
        area = f"Rozruch UEFI Windows ({esp.dev})"
        mboot = ci(root, "EFI/Microsoft/Boot")
        own = ci(self.root, "Windows/Boot/EFI")
        if mboot is None:
            r.fail(area, "na partycji EFI nie ma katalogu EFI\\Microsoft\\Boot: brak menedżera rozruchu Windows")
        else:
            res = pe.check_file(os.path.join(mboot, "bootmgfw.efi"), self.catalogs, "EFI/Microsoft/Boot/bootmgfw.efi")
            if res.status == "ok":
                r.ok(area, f"bootmgfw.efi poprawny ({res.reason})")
            else:
                r.fail(area, f"bootmgfw.efi: {res.reason}")
        self.plan_esp_files(esp, root, own, area)
        fallback = ci(root, "EFI/Boot/bootx64.efi")
        if fallback is None:
            r.warn(area, "brak EFI\\Boot\\bootx64.efi (ścieżka zapasowa): komputer bez wpisu rozruchowego w NVRAM nie "
                         "znajdzie Windows")
            src = ci(own, "bootmgfw.efi") if own else None
            if src:
                self.ctx.action(50, area, "utworzenie EFI\\Boot\\bootx64.efi (kopia bootmgfw.efi, jak bcdboot)",
                                lambda: self.copy_to_esp(esp, src, "EFI/Boot/bootx64.efi"))
        bcd = ci(root, "EFI/Microsoft/Boot/BCD")
        self.check_bcd(bcd, area, "winload.efi", esp)
        self.check_nvram(esp, area)

    def plan_esp_files(self, esp, root, own, area):
        """Brakujace albo uszkodzone pliki menedzera rozruchu: kopia z Windows\\Boot\\EFI tego systemu (jak bcdboot)."""
        r = self.ctx.report
        if not own:
            r.warn(area, "brak katalogu Windows\\Boot\\EFI: plików menedżera rozruchu nie da się odtworzyć z tego systemu")
            return
        needed = []
        for dirpath, _, names in os.walk(own):
            for name in names:
                src = os.path.join(dirpath, name)
                rel = os.path.relpath(src, own).replace(os.sep, "/")
                dst = ci(root, f"EFI/Microsoft/Boot/{rel}")
                if dst is None:
                    needed.append((src, rel, "brak"))
                elif name.lower().endswith(".efi"):
                    res = pe.check_file(dst, self.catalogs, rel)
                    if res.status in ("corrupt", "missing") or (res.status != "ok" and files_differ(src, dst)):
                        needed.append((src, rel, res.reason))
        fonts = ci(self.root, "Windows/Boot/Fonts")
        if fonts:
            for name in os.listdir(fonts):
                if ci(root, f"EFI/Microsoft/Boot/Fonts/{name}") is None:
                    needed.append((os.path.join(fonts, name), f"Fonts/{name}", "brak"))
        if not needed:
            return
        lines = [f"{rel}: {why}" for _, rel, why in needed]
        # Bez czcionek i tlumaczen menedzer rozruchu dziala (napisy po angielsku); bez plikow .efi nie.
        essential = [rel for _, rel, _ in needed if rel.lower().endswith(".efi")]
        (r.fail if essential else r.warn)(area, f"pliki menedżera rozruchu do odtworzenia: {len(needed)}"
                                                f"{', w tym programy .efi: ' + str(len(essential)) if essential else ' (czcionki i tłumaczenia)'}",
                                          lines=lines)
        bad_src = [rel for src, rel, _ in needed if rel.lower().endswith(".efi")
                   and pe.check_file(src, self.catalogs).status != "ok"]
        if bad_src:
            self.ctx.nofix(area, f"źródłowe pliki w Windows\\Boot\\EFI też są uszkodzone ({', '.join(bad_src)}): najpierw "
                                 "naprawa plików systemu z nośnika, potem ponowna naprawa rozruchu")
        self.ctx.action(50, area, f"skopiowanie {len(needed)} plików z Windows\\Boot\\EFI na partycję EFI (jak bcdboot, bez BCD)",
                        lambda: "; ".join(self.copy_to_esp(esp, src, f"EFI/Microsoft/Boot/{rel}") for src, rel, _ in needed))

    def copy_to_esp(self, esp, src_on_ro, rel):
        root = self.ctx.mount_part(self.part)
        src = os.path.join(root, os.path.relpath(src_on_ro, self.root)) if src_on_ro.startswith(self.root) else src_on_ro
        eroot = self.ctx.mount_part(esp, rw=True)
        parts = rel.split("/")
        cur = eroot
        for part in parts[:-1]:
            nxt = ci(cur, part)
            if nxt is None:
                nxt = os.path.join(cur, part)
                os.makedirs(nxt, exist_ok=True)
            cur = nxt
        dst = ci(cur, parts[-1]) or os.path.join(cur, parts[-1])
        if os.path.exists(dst):
            bdir = os.path.join(eroot, "APTester-backup", self.ctx.stamp, os.path.dirname(rel))
            os.makedirs(bdir, exist_ok=True)
            shutil.copyfile(dst, os.path.join(bdir, parts[-1]))
        shutil.copyfile(src, dst)
        os.sync()
        return f"{rel} ({human(os.path.getsize(dst))})"

    def check_bcd(self, bcd, area, loader, sys_part):
        r = self.ctx.report
        advice = ("Odtworzenie BCD z Linuksa nie jest możliwe. Uruchom komputer z nośnika Windows → Napraw komputer → "
                  "Rozwiązywanie problemów → Wiersz polecenia i wpisz: bcdboot C:\\Windows" +
                  (" /f UEFI" if loader.endswith("efi") else " /f BIOS") +
                  " (C: to partycja Windows; sprawdź literę poleceniem dir C:\\Windows)")
        if bcd is None:
            r.fail(area, "brak magazynu konfiguracji rozruchu (BCD): menedżer rozruchu zgłosi błąd 0xc000000f")
            self.ctx.nofix(area, advice)
            return
        try:
            hive = regf.Hive.open(bcd)
            problems = [p for p in hive.problems() if not p.startswith("niezakończony")]
            if problems:
                raise regf.HiveError("; ".join(problems))
            objects = regf.bcd_objects(hive)
        except (OSError, regf.HiveError) as exc:
            r.fail(area, f"BCD uszkodzony: {exc}")
            self.ctx.nofix(area, advice)
            return
        mgr = objects.get(regf.BOOTMGR_GUID)
        if not mgr:
            r.fail(area, "BCD bez wpisu menedżera rozruchu {bootmgr}")
            self.ctx.nofix(area, advice)
            return
        loaders = [g for g, e in objects.items() if isinstance(e.get(regf.EL_APP_PATH), str)
                   and "winload" in e[regf.EL_APP_PATH].lower()]
        default = mgr.get(regf.EL_DEFAULT_OBJECT)
        if default and default.lower() not in objects:
            r.fail(area, f"BCD: domyślny wpis {default} nie istnieje")
            self.ctx.nofix(area, advice)
            return
        if not loaders:
            r.fail(area, "BCD nie ma żadnego wpisu uruchamiającego Windows (winload)")
            self.ctx.nofix(area, advice)
            return
        desc = objects.get(default.lower() if default else "", {}).get(regf.EL_DESCRIPTION) or "Windows"
        verdict = self.bcd_points_here(objects, loaders)
        if verdict == "here":
            r.ok(area, f"BCD poprawny, wpisów Windows: {len(loaders)}, domyślny: {desc}; wskazuje partycję {self.part.dev}")
        elif verdict == "boot":
            r.ok(area, f"BCD poprawny, wpisów Windows: {len(loaders)}, domyślny: {desc} (urządzenie „boot”)")
        elif verdict == "unknown":
            r.warn(area, f"BCD poprawny, wpisów Windows: {len(loaders)}, ale nie da się potwierdzić, że wskazuje partycję "
                         f"{self.part.dev}. Jeśli Windows zgłosi błąd 0xc000000e: {advice}")
        else:
            r.fail(area, f"BCD ma wpisy Windows ({len(loaders)}), ale żaden nie wskazuje partycji {self.part.dev} "
                         "(typowe po sklonowaniu dysku albo przeniesieniu partycji): błąd 0xc000000e")
            self.ctx.nofix(area, advice)

    def bcd_points_here(self, objects, loaders):
        """here / boot / elsewhere / unknown. GPT: wpis urzadzenia zawiera GUID partycji. MBR: podpis dysku i
        przesuniecie partycji w bajtach."""
        p = self.part
        layout = self.ctx.layout
        sig = layout.get("disk_signature") or b""
        offset = struct.pack("<Q", p.start * self.ctx.disk.sector)
        boot_only = True
        for g in loaders:
            e = objects[g]
            for blob in (e.get(regf.EL_OS_DEVICE), e.get(regf.EL_APP_DEVICE)):
                if not isinstance(blob, bytes) or len(blob) < 24:
                    continue
                if getattr(p, "unique_raw", None) and bytes(p.unique_raw) in blob:
                    return "here"
                if layout.get("scheme") == "mbr" and sig and sig in blob and offset in blob:
                    return "here"
                if struct.unpack_from("<I", blob, 16)[0] != 5:
                    boot_only = False
        if boot_only:
            return "boot"
        return "elsewhere" if layout.get("scheme") == "gpt" else "unknown"

    def check_nvram(self, esp, area):
        r = self.ctx.report
        if not os.path.isdir("/sys/firmware/efi") or not have("efibootmgr") or esp.scheme != "gpt":
            return
        code, out = run(["efibootmgr", "-v"])
        if code != 0:
            return
        found = any(esp.unique and esp.unique.lower() in line.lower() and "bootmgfw.efi" in line.lower()
                    for line in out.splitlines())
        if found:
            r.ok(area, "w NVRAM jest wpis Windows Boot Manager wskazujący tę partycję EFI")
        else:
            r.warn(area, "w NVRAM komputera nie ma wpisu Windows Boot Manager dla tej partycji EFI")
            self.ctx.action(60, area, "dodanie wpisu Windows Boot Manager do NVRAM (efibootmgr)",
                            lambda: efibootmgr_add(self.ctx.disk.path, esp.index, "Windows Boot Manager",
                                                   "\\EFI\\Microsoft\\Boot\\bootmgfw.efi"))

    def check_bios(self, layout):
        """Rozruch BIOS z dysku MBR: kod MBR, aktywna partycja, jej sektor rozruchowy, bootmgr i Boot\\BCD."""
        r = self.ctx.report
        area = f"Rozruch BIOS Windows ({self.ctx.disk.path})"
        kind, desc = layout["mbr_code"]
        if kind in ("windows", "generic"):
            r.ok(area, f"kod MBR: {desc}")
        elif kind == "grub":
            r.info(area, "kod MBR: GRUB. Windows uruchamia się z menu GRUB (os-prober); bez GRUB-a potrzebny jest kod "
                         "Windows w MBR")
        else:
            r.fail(area, f"kod MBR: {desc}: BIOS nie uruchomi Windows")
            code, code_src = dk.generic_mbr_code()
            if code:
                self.ctx.action(60, area, "zapis standardowego kodu MBR (uruchamia aktywną partycję; tablica partycji i "
                                          "podpis dysku bez zmian)",
                                lambda c=code, s=code_src: (dk.write_mbr_code(self.ctx.disk, c), f"zapisano kod z {s}")[1])
            else:
                self.ctx.nofix(area, "brak pliku mbr.bin (syslinux-common): z nośnika Windows wpisz bootrec /fixmbr")
        sysparts = [p for p in layout["partitions"] if p.bootable]
        candidates = [p for p in layout["partitions"] if p.fstype in ("ntfs", "vfat") and
                      self.ctx.has_file(p, "bootmgr") and self.ctx.has_file(p, "Boot/BCD")]
        if not sysparts:
            if candidates:
                target = candidates[0]
                r.fail(area, f"brak aktywnej partycji: BIOS nie wie, z której uruchomić bootmgr (jest na {target.dev})")
                self.ctx.action(60, area, f"oznaczenie partycji {target.dev} jako aktywnej",
                                lambda: (dk.set_active(self.ctx.disk, target.index), "ustawiono znacznik 0x80")[1])
            else:
                r.fail(area, "brak aktywnej partycji i żadna partycja nie ma bootmgr z Boot\\BCD")
                self.ctx.nofix(area, "z nośnika Windows: bcdboot C:\\Windows /f BIOS, potem diskpart → active")
            return
        sp = sysparts[0]
        if sp.index > 4:
            r.fail(area, "aktywna partycja jest logiczna: BIOS uruchamia tylko partycje podstawowe")
            return
        if sp.fstype not in ("ntfs", "vfat"):
            r.info(area, f"aktywna partycja {sp.dev} ma system plików {sp.fstype}: nie jest to partycja rozruchowa Windows")
            return
        if sp.fstype == "ntfs":
            ck = getattr(sp, "code_kind", ("unknown", ""))
            if ck[0] == "bootmgr":
                r.ok(area, f"aktywna partycja {sp.dev}: {ck[1]}")
            else:
                r.fail(area, f"aktywna partycja {sp.dev}: {ck[1]}: BIOS nie uruchomi bootmgr")
                self.plan_ntfs_code(sp, area)
        root = self.ctx.mount_part(sp)
        if root is None:
            return
        bootmgr = ci(root, "bootmgr")
        own = ci(self.root, "Windows/Boot/PCAT/bootmgr")
        if bootmgr is None:
            r.fail(area, f"brak pliku bootmgr na partycji {sp.dev}: komunikat „BOOTMGR is missing”")
            src = own or self.ctx.media_file("bootmgr")
            if src:
                self.ctx.action(50, area, f"skopiowanie bootmgr na {sp.dev}", lambda: self.copy_bootmgr(sp, src))
            else:
                self.ctx.nofix(area, "brak źródła bootmgr: podłącz nośnik Windows albo z nośnika: bcdboot C:\\Windows /f BIOS")
        else:
            res = pe.check_file(bootmgr, self.catalogs, "bootmgr")
            if res.status == "ok" or (own and not files_differ(own, bootmgr)):
                r.ok(area, "bootmgr poprawny")
            elif own and pe.check_file(own, self.catalogs).status == "ok":
                r.fail(area, f"bootmgr: {res.reason}")
                self.ctx.action(50, area, f"zastąpienie bootmgr kopią z Windows\\Boot\\PCAT",
                                lambda: self.copy_bootmgr(sp, own))
            else:
                r.warn(area, f"bootmgr: {res.reason}")
        self.check_bcd(ci(root, "Boot/BCD"), area, "winload.exe", sp)

    def plan_ntfs_code(self, part, area):
        donor = self.ctx.ntfs_code_donor(exclude=part)
        if donor:
            self.ctx.action(30, area, f"zapis kodu rozruchowego BOOTMGR na {part.dev} (kod z woluminu {donor[0]}, "
                                      "parametry woluminu bez zmian)",
                            lambda: self.ctx.write_ntfs_code(part, donor[1]))
        else:
            self.ctx.nofix(area, f"na innych woluminach NTFS nie ma wzorca kodu rozruchowego BOOTMGR. Uruchom nośnik Windows → "
                                 "Napraw komputer → Rozwiązywanie problemów → Wiersz polecenia i wpisz: bootsect /nt60 SYS /mbr "
                                 f"(zapisze kod do aktywnej partycji {part.dev} i do MBR)")

    def copy_bootmgr(self, part, src):
        root = self.ctx.mount_part(part, rw=True)
        if src.startswith(self.root):
            src = os.path.join(self.ctx.mount_part(self.part), os.path.relpath(src, self.root))
        dst = ci(root, "bootmgr") or os.path.join(root, "bootmgr")
        shutil.copyfile(src, dst)
        os.sync()
        return f"skopiowano bootmgr ({human(os.path.getsize(dst))})"


def version_key(v):
    try:
        return tuple(int(x) for x in (v or "0").split("."))
    except ValueError:
        return (0,)


def files_differ(a, b):
    try:
        if os.path.getsize(a) != os.path.getsize(b):
            return True
        with open(a, "rb") as fa, open(b, "rb") as fb:
            while True:
                x, y = fa.read(1 << 20), fb.read(1 << 20)
                if x != y:
                    return True
                if not x:
                    return False
    except OSError:
        return True


def copy_ntfs_acl(parent, target):
    """Nowy plik dostaje uprawnienia NTFS sasiedniego pliku systemowego (ntfs-3g: atrybut system.ntfs_acl)."""
    try:
        for entry in os.scandir(parent):
            if entry.is_file() and entry.path != target:
                acl = os.getxattr(entry.path, "system.ntfs_acl")
                os.setxattr(target, "system.ntfs_acl", acl)
                return True
    except (OSError, AttributeError):
        pass
    return False


def efibootmgr_add(disk, part_index, label, loader):
    code, out = run(["efibootmgr", "-c", "-d", disk, "-p", str(part_index), "-L", label, "-l", loader])
    if code != 0:
        raise OSError(out.strip() or f"efibootmgr kod {code}")
    return "dodano wpis rozruchowy"
