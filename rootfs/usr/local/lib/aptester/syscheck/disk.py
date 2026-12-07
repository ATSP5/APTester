"""Dysk: tablica partycji MBR i GPT, kod rozruchowy MBR, sektory rozruchowe NTFS i FAT, kontrola systemow plikow."""
import fcntl
import os
import re
import struct
import uuid
import zlib

from .util import run, have

ESP_GUID = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b"
BIOS_BOOT_GUID = "21686148-6449-6e6f-744e-656564454649"
MS_BASIC_GUID = "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7"
MS_RESERVED_GUID = "e3c9e316-0b5c-4db8-817d-f92df00215ae"
MS_RECOVERY_GUID = "de94bba4-06d1-4d40-a16a-bfd50179d6ac"
LINUX_FS_GUIDS = {"0fc63daf-8483-4772-8e79-3d69d8477de4", "4f68bce3-e8cd-4db1-96e7-fbcaf984b709",
                  "44479540-f297-41b2-9af7-d131d5f0458a", "bc13c2ff-59e6-4262-a352-b275fd6f7172"}
LINUX_SWAP_GUID = "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f"
LINUX_LVM_GUID = "e6d6d379-f507-44c2-a23c-238f2a3df928"
GPT_TYPE_NAMES = {ESP_GUID: "partycja systemowa EFI", BIOS_BOOT_GUID: "BIOS boot (GRUB)", MS_BASIC_GUID: "dane Microsoft",
                  MS_RESERVED_GUID: "zastrzeżona Microsoft (MSR)", MS_RECOVERY_GUID: "odzyskiwanie Windows (WinRE)",
                  LINUX_SWAP_GUID: "Linux swap", LINUX_LVM_GUID: "Linux LVM",
                  **{g: "system plików Linux" for g in LINUX_FS_GUIDS}}
MBR_TYPE_NAMES = {0x07: "NTFS/exFAT", 0x0B: "FAT32", 0x0C: "FAT32 LBA", 0x0E: "FAT16 LBA", 0x06: "FAT16", 0x27: "odzyskiwanie Windows",
                  0x83: "Linux", 0x82: "Linux swap", 0x8E: "Linux LVM", 0xEF: "EFI", 0xEE: "ochronna GPT",
                  0x05: "rozszerzona", 0x0F: "rozszerzona LBA", 0x85: "rozszerzona Linux", 0xFD: "Linux RAID"}
EXTENDED = {0x05, 0x0F, 0x85}

BLKFLSBUF = 0x1261

SYSLINUX_MBR = ["/usr/lib/syslinux/mbr/mbr.bin", "/usr/lib/SYSLINUX/mbr.bin", "/usr/share/syslinux/mbr.bin"]


def guid_str(raw):
    return str(uuid.UUID(bytes_le=bytes(raw)))


def guid_raw(text):
    return uuid.UUID(text).bytes_le


class Disk:
    def __init__(self, path):
        self.path = path
        self.name = os.path.basename(os.path.realpath(path))
        try:
            with open(f"/sys/block/{self.name}/queue/logical_block_size") as f:
                self.sector = int(f.read())
        except (OSError, ValueError):
            self.sector = 512
        fd = os.open(path, os.O_RDONLY)
        try:
            self.size = os.lseek(fd, 0, os.SEEK_END)
        finally:
            os.close(fd)
        self.lbas = self.size // self.sector
        self.model = ""
        try:
            with open(f"/sys/block/{self.name}/device/model") as f:
                self.model = f.read().strip()
        except OSError:
            pass
        self.flush()

    def flush(self):
        """Odrzuca bufory jadra dysku i jego partycji. Dysk i kazda partycja maja osobne bufory: bez tego odczyt przez
        /dev/sda moze zwrocic stara tresc sektora zapisanego przez /dev/sda2 (i odwrotnie po naszym zapisie)."""
        for dev in [self.path, *self.partition_devices().values()]:
            try:
                fd = os.open(dev, os.O_RDONLY)
            except OSError:
                continue
            try:
                fcntl.ioctl(fd, BLKFLSBUF)
            except OSError:
                pass
            finally:
                os.close(fd)

    def read(self, lba, count=1):
        fd = os.open(self.path, os.O_RDONLY)
        try:
            data = os.pread(fd, count * self.sector, lba * self.sector)
        finally:
            os.close(fd)
        if len(data) != count * self.sector:
            raise OSError(f"odczyt LBA {lba}: za mało danych")
        return data

    def read_bytes(self, offset, length):
        fd = os.open(self.path, os.O_RDONLY)
        try:
            return os.pread(fd, length, offset)
        finally:
            os.close(fd)

    def write(self, lba, data):
        if len(data) % self.sector:
            raise ValueError("zapis niepełnego sektora")
        fd = os.open(self.path, os.O_WRONLY)
        try:
            os.pwrite(fd, data, lba * self.sector)
            os.fsync(fd)
        finally:
            os.close(fd)
        self.flush()

    def reread(self):
        run(["blockdev", "--rereadpt", self.path], timeout=60)
        run(["partprobe", self.path], timeout=60)
        run(["udevadm", "settle"], timeout=60)
        self.flush()

    def partition_devices(self):
        """{poczatek w sektorach logicznych: /dev/...} z sysfs (sysfs podaje poczatek w jednostkach 512 B)."""
        out = {}
        base = f"/sys/block/{self.name}"
        try:
            names = os.listdir(base)
        except OSError:
            return out
        for name in names:
            try:
                with open(os.path.join(base, name, "start")) as f:
                    start = int(f.read()) * 512 // self.sector
                out[start] = f"/dev/{name}"
            except (OSError, ValueError):
                continue
        return out


class Partition:
    def __init__(self, index, start, size, ptype, scheme, bootable=False, unique=None, name=""):
        self.index = index
        self.start = start
        self.size = size
        self.type = ptype        # GPT: guid tekstowo, MBR: liczba
        self.scheme = scheme     # "gpt" / "mbr"
        self.bootable = bootable
        self.unique = unique     # GPT: guid tekstowo
        self.name = name
        self.dev = None
        self.fstype = None
        self.uuid = None
        self.label = None
        self.notes = []

    @property
    def end(self):
        return self.start + self.size - 1

    def type_name(self):
        if self.scheme == "gpt":
            return GPT_TYPE_NAMES.get(self.type, self.type)
        return f"0x{self.type:02X} {MBR_TYPE_NAMES.get(self.type, '')}".strip()

    def is_esp(self):
        return self.type == ESP_GUID if self.scheme == "gpt" else self.type == 0xEF

    def label_text(self):
        return f"{self.dev or ('partycja ' + str(self.index))}"


def mbr_code_kind(sec0):
    code = sec0[:440]
    if code.count(0) == len(code):
        return "empty", "brak kodu rozruchowego (same zera)"
    if b"GRUB" in code:
        return "grub", "GRUB (boot.img)"
    if b"Invalid partition table" in code and b"Missing operating system" in code:
        return "windows", "Windows (uruchamia aktywną partycję)"
    if b"Missing operating system" in code or b"Operating system load error" in code:
        return "generic", "standardowy (uruchamia aktywną partycję)"
    if b"isolinux" in code.lower() or b"SYSLINUX" in code:
        return "generic", "SYSLINUX"
    return "unknown", "nierozpoznany kod rozruchowy"


def parse_mbr_entries(sec):
    entries = []
    for i in range(4):
        off = 446 + 16 * i
        flag, ptype = sec[off], sec[off + 4]
        start, size = struct.unpack_from("<II", sec, off + 8)
        entries.append((i + 1, flag, ptype, start, size))
    return entries


def read_layout(disk, report):
    """Odczytuje i sprawdza tablice partycji. Zwraca slownik z partycjami, rodzajem tablicy i akcjami naprawy."""
    area = "Tablica partycji"
    layout = {"scheme": None, "partitions": [], "repairs": [], "mbr_code": None, "disk_signature": None}
    sec0 = disk.read(0)
    layout["sec0"] = sec0
    if sec0[510:512] != b"\x55\xaa":
        if disk.read(1)[:8] == b"EFI PART":
            report.fail(area, "sektor 0 (MBR) nie ma sygnatury 55AA, ale jest nagłówek GPT: brak ochronnego MBR")
            layout["repairs"].append(("protective_mbr", "odtworzenie ochronnego MBR dla GPT"))
        else:
            report.fail(area, "sektor 0 nie ma sygnatury 55AA: brak tablicy partycji albo jest ona zniszczona")
            if disk.read(disk.lbas - 1)[:8] == b"EFI PART":
                report.info(area, "na końcu dysku jest zapasowy nagłówek GPT: tablicę da się odtworzyć")
                layout["repairs"].append(("protective_mbr", "odtworzenie ochronnego MBR dla GPT"))
                layout["repairs"].append(("gpt_primary", "odtworzenie głównej tablicy GPT z kopii na końcu dysku"))
                gpt_layout(disk, report, layout)
            return layout
    entries = parse_mbr_entries(sec0)
    layout["disk_signature"] = sec0[440:444]
    layout["mbr_code"] = mbr_code_kind(sec0)
    if any(e[2] == 0xEE for e in entries):
        gpt_layout(disk, report, layout)
        others = [e for e in entries if e[2] not in (0, 0xEE)]
        if others:
            report.warn(area, "hybrydowy MBR (GPT z dodatkowymi wpisami MBR): część komputerów uruchomi system w trybie BIOS "
                              "z innej partycji niż oczekiwana")
        return layout
    mbr_layout(disk, report, layout, entries)
    return layout


def mbr_layout(disk, report, layout, entries):
    area = "Tablica partycji"
    layout["scheme"] = "mbr"
    parts = []
    active = [e for e in entries if e[1] == 0x80]
    for idx, flag, ptype, start, size in entries:
        if ptype == 0:
            continue
        if flag not in (0, 0x80):
            report.fail(area, f"wpis {idx}: nieprawidłowy znacznik aktywności 0x{flag:02X} (dozwolone 00 i 80)")
            layout["repairs"].append(("mbr_flags", f"poprawienie znacznika aktywności wpisu {idx}"))
        if start == 0 or size == 0 or start + size > disk.lbas:
            report.fail(area, f"wpis {idx}: partycja poza dyskiem (start {start}, rozmiar {size}, dysk {disk.lbas} sektorów)")
            continue
        if ptype in EXTENDED:
            parts += read_ebr_chain(disk, start, size, report)
            continue
        parts.append(Partition(idx, start, size, ptype, "mbr", bootable=flag == 0x80))
    if len(active) > 1:
        report.fail(area, f"kilka partycji aktywnych ({len(active)}): BIOS uruchomi tylko jedną")
    check_overlaps(parts, report)
    layout["partitions"] = parts
    report.ok(area, f"MBR, partycji: {len(parts)}, aktywna: {active[0][0] if active else 'brak'}")


def read_ebr_chain(disk, ext_start, ext_size, report):
    parts = []
    lba = ext_start
    index = 5
    seen = set()
    while lba and lba not in seen and index < 128:
        seen.add(lba)
        try:
            sec = disk.read(lba)
        except OSError as exc:
            report.fail("Tablica partycji", f"partycja rozszerzona: odczyt EBR pod LBA {lba} nieudany: {exc}")
            break
        if sec[510:512] != b"\x55\xaa":
            report.fail("Tablica partycji", f"partycja rozszerzona: uszkodzony EBR pod LBA {lba} (brak 55AA), dalsze partycje "
                                            "logiczne niewidoczne")
            break
        e = parse_mbr_entries(sec)
        if e[0][2]:
            parts.append(Partition(index, lba + e[0][3], e[0][4], e[0][2], "mbr", bootable=e[0][1] == 0x80))
            index += 1
        lba = ext_start + e[1][3] if e[1][2] in EXTENDED and e[1][3] else 0
    return parts


def check_overlaps(parts, report):
    ordered = sorted(parts, key=lambda p: p.start)
    for a, b in zip(ordered, ordered[1:]):
        if b.start <= a.end:
            report.fail("Tablica partycji", f"partycje {a.index} i {b.index} nachodzą na siebie")


def gpt_header(disk, lba):
    """(naglowek, blad). Naglowek: slownik pol."""
    sec = disk.read(lba)
    if sec[:8] != b"EFI PART":
        return None, "brak sygnatury EFI PART"
    hsize, = struct.unpack_from("<I", sec, 12)
    if hsize < 92 or hsize > disk.sector:
        return None, f"nieprawidłowy rozmiar nagłówka {hsize}"
    stored, = struct.unpack_from("<I", sec, 16)
    raw = bytearray(sec[:hsize])
    raw[16:20] = b"\0\0\0\0"
    if zlib.crc32(raw) & 0xFFFFFFFF != stored:
        return None, "niezgodna suma CRC32 nagłówka"
    my, alt, first, last = struct.unpack_from("<QQQQ", sec, 24)
    disk_guid = sec[56:72]
    entries_lba, count, esize, ecrc = struct.unpack_from("<QIII", sec, 72)
    if my != lba:
        return None, f"nagłówek wskazuje własne położenie {my}, a leży pod {lba}"
    if esize < 128 or esize % 8 or count > 4096 or count == 0:
        return None, "nieprawidłowy rozmiar albo liczba wpisów"
    hdr = {"raw": sec, "my": my, "alt": alt, "first": first, "last": last, "disk_guid": disk_guid,
           "entries_lba": entries_lba, "count": count, "esize": esize, "ecrc": ecrc, "hsize": hsize}
    nsect = (count * esize + disk.sector - 1) // disk.sector
    try:
        entries = disk.read(entries_lba, nsect)[:count * esize]
    except OSError as exc:
        return hdr, f"tablica wpisów nieczytelna: {exc}"
    hdr["entries"] = entries
    if zlib.crc32(entries) & 0xFFFFFFFF != ecrc:
        return hdr, "niezgodna suma CRC32 tablicy wpisów"
    return hdr, None


def gpt_layout(disk, report, layout):
    area = "Tablica partycji"
    layout["scheme"] = "gpt"
    primary, perr = gpt_header(disk, 1)
    backup, berr = (None, "brak")
    if primary and not perr:
        backup, berr = gpt_header(disk, primary["alt"]) if primary["alt"] < disk.lbas else (None, "poza dyskiem")
    if backup is None or berr:
        b2, e2 = gpt_header(disk, disk.lbas - 1)
        if b2 and not e2:
            backup, berr = b2, None
    use = None
    if primary and not perr:
        use = primary
        report.ok(area, "GPT: główny nagłówek i tablica wpisów poprawne (CRC32 zgodne)")
    else:
        report.fail(area, f"GPT: główny nagłówek uszkodzony: {perr}")
    if backup and not berr:
        if use is None:
            use = backup
            report.info(area, "GPT: kopia zapasowa na końcu dysku jest poprawna, z niej odczytano partycje")
            layout["repairs"].append(("gpt_primary", "odtworzenie głównej tablicy GPT z kopii zapasowej"))
        else:
            report.ok(area, "GPT: kopia zapasowa nagłówka poprawna")
            if backup["entries"] != primary["entries"]:
                report.warn(area, "GPT: kopia zapasowa ma inne wpisy niż tablica główna")
                layout["repairs"].append(("gpt_backup", "zapis kopii zapasowej GPT zgodnej z tablicą główną"))
            if primary["alt"] != disk.lbas - 1:
                report.warn(area, "GPT: kopia zapasowa nie leży na końcu dysku (dysk powiększony lub sklonowany na "
                                  "większy)")
                layout["repairs"].append(("gpt_backup", "przeniesienie kopii zapasowej GPT na koniec dysku"))
    else:
        if primary and not perr:
            report.fail(area, f"GPT: kopia zapasowa na końcu dysku uszkodzona: {berr}")
            layout["repairs"].append(("gpt_backup", "odtworzenie kopii zapasowej GPT z tablicy głównej"))
        else:
            report.fail(area, "GPT: obie kopie tablicy są uszkodzone. Automatyczna naprawa nie jest możliwa: "
                              "użyj testdisk (wyszukanie partycji) albo gdisk (menu odzyskiwania)")
            return
    layout["gpt"] = {"primary": primary if primary and not perr else None, "backup": backup if backup and not berr else None}
    sec0 = layout.get("sec0", b"")
    if sec0[510:512] == b"\x55\xaa":
        ee = [e for e in parse_mbr_entries(sec0) if e[2] == 0xEE]
        if ee and ee[0][3] != 1:
            report.warn(area, "ochronny MBR nie zaczyna się od LBA 1")
    parts = []
    for i in range(use["count"]):
        raw = use["entries"][i * use["esize"]:(i + 1) * use["esize"]]
        if raw[:16] == b"\0" * 16:
            continue
        first, last, attrs = struct.unpack_from("<QQQ", raw, 32)
        name = raw[56:128].decode("utf-16-le", "replace").split("\0", 1)[0]
        if last < first or first < use["first"] or last > use["last"]:
            report.fail(area, f"GPT: wpis {i + 1} poza obszarem danych dysku ({first}-{last})")
            continue
        p = Partition(i + 1, first, last - first + 1, guid_str(raw[:16]), "gpt", unique=guid_str(raw[16:32]), name=name)
        p.unique_raw = raw[16:32]
        p.attrs = attrs
        parts.append(p)
    check_overlaps(parts, report)
    layout["partitions"] = parts
    layout["disk_guid"] = guid_str(use["disk_guid"])
    report.ok(area, f"GPT, partycji: {len(parts)}")


def rebuild_gpt(disk, layout, which):
    """Odtwarza naglowek "primary" z kopii albo "backup" z tablicy glownej. Zwraca opis."""
    g = layout["gpt"]
    src = g["backup"] if which == "primary" else g["primary"]
    if src is None:
        raise OSError("brak poprawnej kopii źródłowej")
    entries = src["entries"]
    nsect = (len(entries) + disk.sector - 1) // disk.sector
    padded = entries + b"\0" * (nsect * disk.sector - len(entries))
    last_lba = disk.lbas - 1
    if which == "primary":
        my, alt, elba = 1, last_lba, 2
    else:
        my, alt, elba = last_lba, 1, last_lba - nsect
    hdr = bytearray(src["raw"][:src["hsize"]])
    struct.pack_into("<QQ", hdr, 24, my, alt)
    if which == "backup":
        # Obszar danych musi sie konczyc przed kopia wpisow (gdy dysk sie powiekszyl, zostaje bez zmian).
        last_usable = min(src["last"], elba - 1)
        struct.pack_into("<Q", hdr, 40, last_usable)
    struct.pack_into("<Q", hdr, 72, elba)
    struct.pack_into("<I", hdr, 16, 0)
    struct.pack_into("<I", hdr, 16, zlib.crc32(bytes(hdr)) & 0xFFFFFFFF)
    sector = bytes(hdr) + b"\0" * (disk.sector - len(hdr))
    if which == "primary":
        disk.write(2, padded)
        disk.write(1, sector)
    else:
        disk.write(elba, padded)
        disk.write(last_lba, sector)
    return f"zapisano nagłówek GPT pod LBA {my} i wpisy pod LBA {elba}"


def write_protective_mbr(disk):
    sec = bytearray(disk.read(0))
    if sec[510:512] != b"\x55\xaa":
        sec[:446] = bytes(446)
    sec[446:510] = bytes(64)
    size = min(disk.lbas - 1, 0xFFFFFFFF)
    sec[446:462] = bytes([0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF]) + struct.pack("<II", 1, size)
    sec[510:512] = b"\x55\xaa"
    disk.write(0, bytes(sec))


def write_mbr_code(disk, source_code):
    """Zapisuje tylko kod rozruchowy (446 B bez podpisu dysku i tablicy: pierwsze 440 B)."""
    sec = bytearray(disk.read(0))
    sec[:440] = source_code[:440].ljust(440, b"\0")
    disk.write(0, bytes(sec))


def generic_mbr_code():
    for path in SYSLINUX_MBR:
        if os.path.isfile(path):
            with open(path, "rb") as f:
                data = f.read()
            if len(data) >= 440:
                return data[:440], path
    return None, None


def set_active(disk, index):
    sec = bytearray(disk.read(0))
    for i in range(4):
        sec[446 + 16 * i] = 0x80 if i + 1 == index else 0
    disk.write(0, bytes(sec))


# --- sektory rozruchowe woluminow ---

def detect_fs(head):
    """Rodzaj zawartosci partycji z pierwszych 128 KiB (bez blkid, takze gdy blkid zawiedzie)."""
    if head[3:11] == b"NTFS    ":
        return "ntfs"
    if head[3:11] == b"-FVE-FS-":
        return "bitlocker"
    if head[3:11] == b"EXFAT   ":
        return "exfat"
    if head[82:90] == b"FAT32   ":
        return "vfat"
    if head[54:59] in (b"FAT12", b"FAT16") or head[54:57] == b"FAT":
        return "vfat"
    if len(head) > 1080 and head[1080:1082] == b"\x53\xef":
        return "ext4"
    if head[:4] == b"XFSB":
        return "xfs"
    if head[:6] == b"LUKS\xba\xbe":
        return "crypto_LUKS"
    if len(head) > 65600 and head[65600:65608] == b"_BHRfS_M":
        return "btrfs"
    for s in range(4):
        if head[s * 512:s * 512 + 8] == b"LABELONE":
            return "LVM2_member"
    for page in (4096, 8192, 16384, 65536):
        if len(head) >= page and head[page - 10:page] in (b"SWAPSPACE2", b"SWAP-SPACE"):
            return "swap"
    if head[510:512] == b"\x55\xaa" and head[3:11] == b"\0" * 8 and head[:440].count(0) > 400:
        return None
    return None


NTFS_BOOTMGR_MARK = b"BOOTMGR"


def ntfs_vbr_problems(sec, part_size, part_start, sector_size):
    """Lista usterek sektora rozruchowego NTFS (sektor 0 woluminu albo jego kopia)."""
    p = []
    if sec[510:512] != b"\x55\xaa":
        p.append("brak sygnatury 55AA")
    if sec[3:11] != b"NTFS    ":
        p.append("brak identyfikatora NTFS")
        return p
    bps, spc = struct.unpack_from("<HB", sec, 11)
    if bps not in (512, 1024, 2048, 4096):
        p.append(f"nieprawidłowy rozmiar sektora {bps}")
    # Wartosc ponad 0x80 oznacza 2^(256 - wartosc) sektorow (klastry ponad 64 KiB).
    spc_val = spc if spc <= 0x80 else 1 << (0x100 - spc)
    if spc == 0 or spc_val & (spc_val - 1) or spc_val > 1 << 16:
        p.append(f"nieprawidłowa liczba sektorów w klastrze {spc}")
        spc_val = 1
    total, = struct.unpack_from("<Q", sec, 0x28)
    mft, mftmirr = struct.unpack_from("<QQ", sec, 0x30)
    if bps and part_size and total * bps > part_size * sector_size:
        p.append(f"wolumin ({total} sektorów) większy niż partycja")
    clusters = total // spc_val
    if mft == 0 or mftmirr == 0 or (clusters and (mft >= clusters or mftmirr >= clusters)):
        p.append("położenie $MFT lub $MFTMirr poza woluminem")
    return p


def ntfs_code_kind(sectors):
    sec0 = sectors[:512]
    code = sec0[0x54:0x1FE]
    if code.count(0) == len(code):
        return "none", "brak kodu rozruchowego"
    if NTFS_BOOTMGR_MARK in sec0:
        ipl = sectors[512:8192]
        filled = sum(1 for i in range(0, len(ipl), 512) if ipl[i:i + 512].count(0) < 500)
        if filled < 3:
            return "bootmgr-noipl", "kod BOOTMGR bez dalszej części (sektory 1–15 puste)"
        return "bootmgr", "kod rozruchowy Windows (BOOTMGR)"
    if b"NTLDR" in sec0:
        return "ntldr", "kod rozruchowy Windows XP (NTLDR)"
    if b"not a bootable" in sec0:
        return "none", "wolumin bez kodu rozruchowego (np. utworzony przez mkntfs)"
    return "unknown", "nierozpoznany kod rozruchowy"


def fat_vbr_problems(sec):
    p = []
    if sec[510:512] != b"\x55\xaa":
        p.append("brak sygnatury 55AA")
    bps, spc, reserved, nfats = struct.unpack_from("<HBHB", sec, 11)
    if bps not in (512, 1024, 2048, 4096):
        p.append(f"nieprawidłowy rozmiar sektora {bps}")
    if spc == 0 or spc & (spc - 1):
        p.append(f"nieprawidłowa liczba sektorów w klastrze {spc}")
    if reserved == 0:
        p.append("zero sektorów zarezerwowanych")
    if nfats not in (1, 2):
        p.append(f"nieprawidłowa liczba tablic FAT {nfats}")
    return p


def vbr_hidden_sectors(sec):
    return struct.unpack_from("<I", sec, 0x1C)[0]


# --- kontrola systemow plikow ---

FSCK = {
    "ntfs": (["ntfsfix", "-n"], ["ntfsfix"]),
    "vfat": (["fsck.fat", "-n"], ["fsck.fat", "-a", "-w"]),
    "ext2": (["e2fsck", "-n"], ["e2fsck", "-fp"]),
    "ext3": (["e2fsck", "-n"], ["e2fsck", "-fp"]),
    "ext4": (["e2fsck", "-n"], ["e2fsck", "-fp"]),
    "xfs": (["xfs_repair", "-n"], ["xfs_repair"]),
    "btrfs": (["btrfs", "check", "--readonly"], None),
}


def fs_check(dev, fstype, full):
    """(status, opis, wiersze). status: ok / warn / fail / info."""
    if fstype not in FSCK:
        return "info", f"brak narzędzia do kontroli systemu plików {fstype}", []
    cmd = list(FSCK[fstype][0])
    if not have(cmd[0]):
        return "info", f"brak programu {cmd[0]}", []
    if fstype.startswith("ext"):
        # Bez -f e2fsck pomija system plikow oznaczony jako czysty, a uszkodzenia bywaja bez tego znacznika.
        cmd.insert(1, "-f")
    code, out = run(cmd + [dev], timeout=6 * 3600)
    lines = [l for l in out.splitlines() if l.strip()]
    tail = lines[-15:]
    if fstype.startswith("ext"):
        if code == 0:
            return "ok", "e2fsck: brak błędów", tail
        if code & 8:
            return "fail", f"e2fsck nie mógł sprawdzić systemu plików (kod {code})", tail
        if "recovery" in out.lower() and "journal" in out.lower():
            return "warn", "system plików ma niezakończony dziennik (niepoprawne zamknięcie): e2fsck odtworzy go przy naprawie", tail
        return "fail", f"e2fsck znalazł błędy (kod {code})", tail
    if fstype == "ntfs":
        if code != 0:
            return "fail", "ntfsfix: wolumin NTFS uszkodzony albo nie da się go odczytać", tail
        if re.search(r"hibernat|unclean|dirty", out, re.I):
            return "warn", "ntfsfix: wolumin oznaczony jako niepoprawnie zamknięty", tail
        return "ok", "ntfsfix: struktura $MFT, $MFTMirr i kopia sektora rozruchowego poprawne", tail
    if fstype == "vfat":
        if code == 0:
            return "ok", "fsck.fat: brak błędów", tail
        problems = [l for l in lines if not l.startswith(("fsck.fat", " ", "	", "Leaving", "Performing", "Checking"))]
        if problems and all(re.search(r"Free cluster summary|Dirty bit|boot sector and its backup", l) for l in problems):
            return "warn", "fsck.fat: drobne niezgodności (licznik wolnych miejsc, znacznik niepoprawnego odłączenia)", tail
        return "fail", f"fsck.fat znalazł błędy (kod {code})", tail
    if code == 0:
        return "ok", f"{cmd[0]}: brak błędów", tail
    return "fail", f"{cmd[0]} znalazł błędy (kod {code})", tail


def fs_repair(dev, fstype):
    """(udane, opis, wiersze)."""
    spec = FSCK.get(fstype)
    if not spec or not spec[1]:
        return False, f"automatyczna naprawa {fstype} niedostępna", []
    if not have(spec[1][0]):
        return False, f"brak programu {spec[1][0]}", []
    code, out = run(spec[1] + [dev], timeout=6 * 3600)
    lines = [l for l in out.splitlines() if l.strip()][-20:]
    if fstype.startswith("ext"):
        if code & 4:
            # -p nie naprawia wszystkiego bez pytan: pelna naprawa z odpowiedzia "tak" na kazde pytanie.
            code, out = run(["e2fsck", "-fy", dev], timeout=6 * 3600)
            lines += ["(e2fsck -fy)"] + [l for l in out.splitlines() if l.strip()][-20:]
        ok = code in (0, 1, 2)
        return ok, ("e2fsck naprawił system plików" if code else "e2fsck: brak błędów") if ok else f"e2fsck kod {code}", lines
    if fstype == "ntfs":
        return code == 0, ("ntfsfix poprawił podstawowe usterki i zlecił chkdsk przy następnym starcie Windows"
                           if code == 0 else "ntfsfix nie naprawił woluminu: uruchom chkdsk /f z nośnika Windows"), lines
    if fstype == "vfat":
        return code in (0, 1), "fsck.fat naprawił system plików" if code in (0, 1) else f"fsck.fat kod {code}", lines
    return code == 0, f"{spec[1][0]} kod {code}", lines


def blkid(dev):
    code, out = run(["blkid", "-p", "-o", "export", dev], timeout=60)
    info = {}
    for line in out.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            info[k] = v
    return info
