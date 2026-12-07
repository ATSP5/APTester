"""Pliki PE (exe, dll, sys, efi, mui): budowa, skrot Authenticode, podpis wbudowany i katalogi podpisow.

Windows sprawdza pliki systemowe skrotami zapisanymi w katalogach (.cat w System32\\CatRoot, WinSxS\\Catalogs,
servicing\\Packages) albo w podpisie wbudowanym w plik. Te same skroty liczy ten modul, wiec ocena nie zalezy
od wersji pliku: po aktualizacji Windows dochodza nowe katalogi z nowymi skrotami.

Skroty w katalogach i w podpisie sa zapisane jako OCTET STRING DER o dlugosci 20 (SHA-1) albo 32 (SHA-256).
Zbior budujemy z kazdego ciagu 04 14 / 04 20 w pliku. Dodatkowe przypadkowe ciagi nie szkodza: plik uznajemy za
poprawny tylko wtedy, gdy jego skrot jest w zbiorze, a przypadkowa zgodnosc 160 lub 256 bitow nie wystepuje.
"""
import hashlib
import os
import re
import struct

HASH_RE = re.compile(rb"\x04(\x14|\x20)")
CHUNK = 1 << 20


class PEError(ValueError):
    pass


def octet_hashes(data, out=None):
    """Zbior ciagow 20 i 32 bajtow zapisanych jako OCTET STRING DER."""
    out = set() if out is None else out
    for m in HASH_RE.finditer(data):
        size = m.group(1)[0]
        start = m.end()
        if start + size <= len(data):
            out.add(bytes(data[start:start + size]))
    return out


class CatalogStore:
    """Skroty ze wszystkich katalogow podpisow systemu."""

    def __init__(self):
        self.hashes = set()
        self.files = 0
        self.errors = []

    def add_dir(self, path, recursive=False):
        if not os.path.isdir(path):
            return 0
        count = 0
        walker = os.walk(path) if recursive else [(path, [], os.listdir(path))]
        for root, _, names in walker:
            for name in names:
                if name.lower().endswith(".cat"):
                    full = os.path.join(root, name)
                    try:
                        with open(full, "rb") as f:
                            octet_hashes(f.read(), self.hashes)
                        count += 1
                    except OSError as exc:
                        self.errors.append(f"{full}: {exc}")
        self.files += count
        return count

    def __contains__(self, digest):
        return digest in self.hashes

    def __len__(self):
        return len(self.hashes)


class PEInfo:
    """Naglowki PE potrzebne do skrotu Authenticode i oceny budowy pliku."""

    def __init__(self, size, checksum_off, secdir_off, cert_off, cert_size, sections, machine, size_of_image,
                 file_checksum):
        self.size = size
        self.checksum_off = checksum_off
        self.secdir_off = secdir_off
        self.cert_off = cert_off
        self.cert_size = cert_size
        self.sections = sections
        self.machine = machine
        self.size_of_image = size_of_image
        self.file_checksum = file_checksum


def parse_pe(head, size):
    """head: poczatek pliku (wystarczy naglowek, np. 64 KiB). Rzuca PEError przy uszkodzonej budowie."""
    if len(head) < 64 or head[:2] != b"MZ":
        raise PEError("brak sygnatury MZ")
    (pe_off,) = struct.unpack_from("<I", head, 0x3C)
    if pe_off + 24 > len(head) or head[pe_off:pe_off + 4] != b"PE\0\0":
        raise PEError("brak sygnatury PE")
    machine, nsect, _, _, _, opt_size, _ = struct.unpack_from("<HHIIIHH", head, pe_off + 4)
    opt = pe_off + 24
    if opt + opt_size > len(head) or opt_size < 68:
        raise PEError("uszkodzony naglowek opcjonalny")
    (magic,) = struct.unpack_from("<H", head, opt)
    if magic == 0x10B:
        dd = opt + 96
        (nrva,) = struct.unpack_from("<I", head, opt + 92)
    elif magic == 0x20B:
        dd = opt + 112
        (nrva,) = struct.unpack_from("<I", head, opt + 108)
    else:
        raise PEError(f"nieznany typ naglowka 0x{magic:x}")
    (size_of_image,) = struct.unpack_from("<I", head, opt + 56)
    (size_of_headers,) = struct.unpack_from("<I", head, opt + 60)
    checksum_off = opt + 64
    (file_checksum,) = struct.unpack_from("<I", head, checksum_off)
    secdir_off = dd + 4 * 8
    cert_off = cert_size = 0
    if nrva > 4 and secdir_off + 8 <= opt + opt_size:
        cert_off, cert_size = struct.unpack_from("<II", head, secdir_off)
    else:
        secdir_off = None
    sect_table = opt + opt_size
    if sect_table + 40 * nsect > len(head):
        raise PEError("tabela sekcji poza naglowkiem")
    sections = []
    for i in range(nsect):
        name, vsize, va, raw_size, raw_ptr = struct.unpack_from("<8sIIII", head, sect_table + 40 * i)
        label = name.rstrip(b"\0").decode("latin-1")
        if raw_size and raw_ptr + raw_size > size:
            raise PEError(f"sekcja {label} wychodzi poza koniec pliku (plik obcięty)")
        sections.append((label, raw_ptr, raw_size))
    if size_of_headers > size:
        raise PEError("plik krotszy niz naglowki")
    if cert_size and (cert_off < size_of_headers or cert_off + cert_size > size):
        raise PEError("tablica certyfikatow poza plikiem (plik obciety)")
    return PEInfo(size, checksum_off, secdir_off, cert_off, cert_size, sections, machine, size_of_image,
                  file_checksum)


def _feed_range(f, hashers, start, end):
    f.seek(start)
    remaining = end - start
    while remaining > 0:
        chunk = f.read(min(CHUNK, remaining))
        if not chunk:
            raise PEError("nieoczekiwany koniec pliku")
        for h in hashers:
            h.update(chunk)
        remaining -= len(chunk)


def authenticode_digests(f, info):
    """(sha1, sha256) skrotu Authenticode: caly plik bez pola sumy kontrolnej, wpisu katalogu
    certyfikatow i samej tablicy certyfikatow (tak liczy go Windows i osslsigncode)."""
    hashers = [hashlib.sha1(), hashlib.sha256()]
    size = info.size
    if info.secdir_off is None:
        _feed_range(f, hashers, 0, info.checksum_off)
        _feed_range(f, hashers, info.checksum_off + 4, size)
    else:
        _feed_range(f, hashers, 0, info.checksum_off)
        _feed_range(f, hashers, info.checksum_off + 4, info.secdir_off)
        if info.cert_size:
            _feed_range(f, hashers, info.secdir_off + 8, info.cert_off)
            _feed_range(f, hashers, info.cert_off + info.cert_size, size)
        else:
            _feed_range(f, hashers, info.secdir_off + 8, size)
    return hashers[0].digest(), hashers[1].digest()


def flat_digests(f):
    hashers = [hashlib.sha1(), hashlib.sha256()]
    f.seek(0)
    for chunk in iter(lambda: f.read(CHUNK), b""):
        for h in hashers:
            h.update(chunk)
    return hashers[0].digest(), hashers[1].digest()


def embedded_signature_hashes(f, info):
    """Skroty zapisane w podpisie wbudowanym (WIN_CERTIFICATE z PKCS#7, takze podpisy zagniezdzone)."""
    if not info.cert_size:
        return set()
    f.seek(info.cert_off)
    blob = f.read(info.cert_size)
    hashes = set()
    pos = 0
    while pos + 8 <= len(blob):
        length, _, cert_type = struct.unpack_from("<IHH", blob, pos)
        if length < 8 or pos + length > len(blob):
            break
        if cert_type == 2:  # WIN_CERT_TYPE_PKCS_SIGNED_DATA
            octet_hashes(blob[pos + 8:pos + length], hashes)
        pos += (length + 7) & ~7
    return hashes


def checksum_pe(f, info):
    """Suma kontrolna naglowka PE (jak CheckSumMappedFile). Sterowniki i jadro musza ja miec poprawna."""
    f.seek(0)
    total = 0
    offset = 0
    for chunk in iter(lambda: f.read(CHUNK), b""):
        if len(chunk) % 2:
            chunk += b"\0"
        words = struct.unpack(f"<{len(chunk) // 2}H", chunk)
        # Pole sumy kontrolnej liczy sie jako zero.
        cs = info.checksum_off
        if offset <= cs < offset + len(chunk):
            i = (cs - offset) // 2
            words = list(words)
            words[i] = words[i + 1] = 0
        total += sum(words)
        offset += len(chunk)
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return (total + info.size) & 0xFFFFFFFF


PE_EXTENSIONS = {".exe", ".dll", ".sys", ".efi", ".mui", ".ocx", ".cpl", ".drv", ".scr", ".tlb", ".winmd", ".ax",
                 ".acm", ".tsp", ".com", ".iec", ".ime", ".rll", ".tsp", ".ds", ".mun"}


class FileCheck:
    """Wynik sprawdzenia jednego pliku.
    status: ok, corrupt (na pewno uszkodzony), suspect (prawdopodobnie uszkodzony), missing,
    unknown (nie da sie potwierdzic: plik spoza Windows albo pozostalosc po aktualizacji)."""

    def __init__(self, path, status, reason, sha1=None, sha256=None, version=None):
        self.path = path
        self.status = status
        self.reason = reason
        self.sha1 = sha1
        self.sha256 = sha256
        self.version = version

    def to_dict(self):
        d = {"path": self.path, "status": self.status, "reason": self.reason}
        if self.sha256:
            d["sha256"] = self.sha256.hex()
        if self.version:
            d["version"] = self.version
        return d


def file_version(f, info):
    """Wersja pliku z zasobu VS_VERSION_INFO (szukana po sygnaturze 0xFEEF04BD)."""
    for name, ptr, size in info.sections:
        if name != ".rsrc" or not size:
            continue
        f.seek(ptr)
        data = f.read(min(size, 16 << 20))
        idx = data.find(b"\xbd\x04\xef\xfe")
        if idx < 0 or idx + 16 > len(data):
            return None
        ms, ls = struct.unpack_from("<II", data, idx + 8)
        return f"{ms >> 16}.{ms & 0xFFFF}.{ls >> 16}.{ls & 0xFFFF}"
    return None


STRICT_PE = {".exe", ".dll", ".sys", ".efi"}


MS_COMPANY = "Microsoft Corporation".encode("utf-16-le")


def is_microsoft(f, info):
    for name, ptr, size in info.sections:
        if name == ".rsrc" and size:
            f.seek(ptr)
            return MS_COMPANY in f.read(min(size, 16 << 20))
    return False


def check_file(path, catalogs, display=None, build=None):
    """Sprawdza plik skrotem z katalogow albo podpisem wbudowanym.
    Najpierw skrot: pliki 16-bitowe (NE), biblioteki typow itp. sa w katalogach jako zwykly skrot calego pliku.
    build: numer kompilacji zainstalowanego Windows (np. 22631). Plik Microsoftu z ta kompilacja w wersji, ktorego
    skrotu nie ma w katalogach, jest uszkodzony; starsze pliki bez katalogu to zwykle pozostalosci po aktualizacji."""
    shown = display or path
    ext = os.path.splitext(path)[1].lower()
    try:
        st = os.stat(path)
    except FileNotFoundError:
        return FileCheck(shown, "missing", "brak pliku")
    except OSError as exc:
        return FileCheck(shown, "corrupt", f"nie da się odczytać: {exc.strerror or exc}")
    if st.st_size == 0:
        return FileCheck(shown, "corrupt", "plik ma 0 bajtów")
    try:
        with open(path, "rb") as f:
            head = f.read(65536)
            info = None
            pe_error = None
            if head[:2] == b"MZ":
                try:
                    info = parse_pe(head, st.st_size)
                except PEError as exc:
                    pe_error = str(exc)
            version = file_version(f, info) if info else None
            sha1, sha256 = authenticode_digests(f, info) if info else flat_digests(f)
            if sha1 in catalogs or sha256 in catalogs:
                return FileCheck(shown, "ok", "skrót zgodny z katalogiem podpisów", sha1, sha256, version)
            if info and info.cert_size:
                signed = embedded_signature_hashes(f, info)
                if sha1 in signed or sha256 in signed:
                    return FileCheck(shown, "ok", "zgodny z podpisem wbudowanym", sha1, sha256, version)
                if signed:
                    return FileCheck(shown, "corrupt", "treść niezgodna z podpisem wbudowanym w plik", sha1, sha256,
                                     version)
            if head.count(0) == len(head):
                return FileCheck(shown, "corrupt", "początek pliku wypełniony zerami", sha1, sha256)
            # Plik z sygnatura PE, ale uszkodzona budowa (np. obciety); NE/LE (16-bit) nie maja sygnatury PE.
            if pe_error and pe_error != "brak sygnatury PE":
                return FileCheck(shown, "corrupt", f"uszkodzona budowa PE: {pe_error}", sha1, sha256)
            if ext in STRICT_PE and head[:2] != b"MZ":
                return FileCheck(shown, "corrupt", "brak nagłówka MZ: to nie jest poprawny plik programu", sha1, sha256)
            reason = "skrótu nie ma w katalogach podpisów systemu, plik nie ma podpisu"
            status = "unknown"
            microsoft = bool(info) and is_microsoft(f, info)
            if microsoft and build and version and version.startswith(f"10.0.{build}."):
                return FileCheck(shown, "corrupt", f"plik Windows {version} (wersja tego systemu), a jego skrótu nie ma "
                                 "w katalogach podpisów: treść zmieniona", sha1, sha256, version)
            if microsoft and st.st_nlink > 1:
                reason = "plik Windows z magazynu składników (WinSxS), skrótu nie ma w katalogach: prawdopodobnie uszkodzony"
                status = "suspect"
            if info and info.file_checksum and checksum_pe(f, info) != info.file_checksum:
                reason = "suma kontrolna PE niezgodna, skrótu nie ma w katalogach: plik prawdopodobnie uszkodzony"
                status = "suspect"
            return FileCheck(shown, status, reason, sha1, sha256, version)
    except PEError as exc:
        return FileCheck(shown, "corrupt", f"uszkodzona budowa PE: {exc}")
    except OSError as exc:
        return FileCheck(shown, "corrupt", f"błąd odczytu: {exc.strerror or exc}")


def digests_of(path):
    """(sha1, sha256, wersja) tak jak w check_file, dla plikow kandydatow do naprawy."""
    with open(path, "rb") as f:
        head = f.read(65536)
        size = os.fstat(f.fileno()).st_size
        if head[:2] == b"MZ":
            try:
                info = parse_pe(head, size)
                return (*authenticode_digests(f, info), file_version(f, info))
            except PEError:
                pass
        return (*flat_digests(f), None)
