"""Odczyt i kontrola plikow rejestru Windows (regf): SYSTEM, SOFTWARE, SAM, SECURITY, DEFAULT oraz BCD.

Tylko odczyt. Kontrola budowy: naglowek, suma kontrolna, numery sekwencji (rozne = niezakonczony zapis, Windows
odtworzy go z plikow .LOG1/.LOG2) i lancuch blokow hbin z komorkami.
"""
import struct

REG_SZ, REG_EXPAND_SZ, REG_BINARY, REG_DWORD, REG_MULTI_SZ, REG_QWORD = 1, 2, 3, 4, 7, 11


class HiveError(ValueError):
    pass


def header_checksum(data):
    words = struct.unpack_from("<127I", data, 0)
    value = 0
    for w in words:
        value ^= w
    if value == 0xFFFFFFFF:
        value = 0xFFFFFFFE
    elif value == 0:
        value = 1
    return value


class Hive:
    def __init__(self, data):
        if len(data) < 4096 + 32:
            raise HiveError("plik za krótki")
        if data[:4] != b"regf":
            raise HiveError("brak sygnatury regf")
        self.data = data
        self.seq1, self.seq2 = struct.unpack_from("<II", data, 4)
        self.major, self.minor = struct.unpack_from("<II", data, 20)
        self.root_off, self.bins_size = struct.unpack_from("<II", data, 36)
        (self.stored_checksum,) = struct.unpack_from("<I", data, 508)
        self.checksum_ok = header_checksum(data) == self.stored_checksum
        self.dirty = self.seq1 != self.seq2

    @classmethod
    def open(cls, path):
        with open(path, "rb") as f:
            return cls(f.read())

    def problems(self):
        """Lista opisow usterek budowy. Pusta: plik w porzadku."""
        out = []
        if not self.checksum_ok:
            out.append("niezgodna suma kontrolna nagłówka")
        if self.dirty:
            out.append(f"niezakończony zapis (sekwencje {self.seq1} ≠ {self.seq2}); Windows odtworzy go z plików .LOG1/.LOG2, "
                       "jeśli są całe")
        end = 4096 + self.bins_size
        if end > len(self.data):
            out.append(f"plik obcięty: brakuje {end - len(self.data)} B bloków hbin")
            end = len(self.data)
        pos = 4096
        bins = 0
        while pos < end:
            if self.data[pos:pos + 4] != b"hbin":
                out.append(f"uszkodzony blok hbin pod przesunięciem 0x{pos:x}")
                break
            rel, size = struct.unpack_from("<II", self.data, pos + 4)
            if rel != pos - 4096 or size < 4096 or size % 4096 or pos + size > end:
                out.append(f"błędny nagłówek bloku hbin pod przesunięciem 0x{pos:x}")
                break
            cell = pos + 32
            while cell < pos + size:
                (csize,) = struct.unpack_from("<i", self.data, cell)
                length = abs(csize)
                if length < 8 or length % 8 or cell + length > pos + size:
                    out.append(f"uszkodzona komórka pod przesunięciem 0x{cell:x}")
                    return out
                cell += length
            bins += 1
            pos += size
        if not bins and not out:
            out.append("brak bloków danych")
        try:
            self.root()
        except HiveError as exc:
            out.append(f"klucz główny nieczytelny: {exc}")
        return out

    # --- komorki ---
    def cell(self, off):
        pos = 4096 + off
        if off < 32 or pos + 4 > len(self.data):
            raise HiveError(f"komórka poza plikiem (0x{off:x})")
        (size,) = struct.unpack_from("<i", self.data, pos)
        length = abs(size)
        if length < 8 or pos + length > len(self.data):
            raise HiveError(f"uszkodzona komórka 0x{off:x}")
        return self.data[pos + 4:pos + length]

    def root(self):
        return Key(self, self.root_off)

    def key(self, path):
        """Klucz po sciezce "A\\B\\C" (bez rozrozniania wielkosci liter) albo None."""
        key = self.root()
        for part in [p for p in path.replace("/", "\\").split("\\") if p]:
            key = key.subkey(part)
            if key is None:
                return None
        return key

    def value(self, path, name, default=None):
        key = self.key(path)
        if key is None:
            return default
        v = key.value(name)
        return default if v is None else v


class Key:
    def __init__(self, hive, off):
        self.hive = hive
        self.off = off
        d = hive.cell(off)
        if d[:2] != b"nk":
            raise HiveError(f"brak sygnatury nk (0x{off:x})")
        self.d = d
        flags = struct.unpack_from("<H", d, 2)[0]
        self.n_subkeys, = struct.unpack_from("<I", d, 20)
        self.subkeys_off, = struct.unpack_from("<I", d, 28)
        self.n_values, = struct.unpack_from("<I", d, 36)
        self.values_off, = struct.unpack_from("<I", d, 40)
        name_len, = struct.unpack_from("<H", d, 72)
        raw = d[76:76 + name_len]
        self.name = raw.decode("latin-1") if flags & 0x20 else raw.decode("utf-16-le", "replace")

    def subkeys(self):
        if not self.n_subkeys or self.subkeys_off == 0xFFFFFFFF:
            return []
        return [Key(self.hive, off) for off in self._list(self.subkeys_off)]

    def _list(self, off, depth=0):
        if depth > 4:
            raise HiveError("zbyt głęboka lista podkluczy")
        d = self.hive.cell(off)
        sig, count = d[:2], struct.unpack_from("<H", d, 2)[0]
        if sig in (b"lf", b"lh"):
            return [struct.unpack_from("<I", d, 4 + 8 * i)[0] for i in range(count)]
        if sig == b"li":
            return [struct.unpack_from("<I", d, 4 + 4 * i)[0] for i in range(count)]
        if sig == b"ri":
            out = []
            for i in range(count):
                out += self._list(struct.unpack_from("<I", d, 4 + 4 * i)[0], depth + 1)
            return out
        raise HiveError(f"nieznana lista podkluczy {sig!r}")

    def subkey(self, name):
        lname = name.lower()
        for k in self.subkeys():
            if k.name.lower() == lname:
                return k
        return None

    def values(self):
        if not self.n_values or self.values_off == 0xFFFFFFFF:
            return []
        d = self.hive.cell(self.values_off)
        return [Value(self.hive, struct.unpack_from("<I", d, 4 * i)[0]) for i in range(self.n_values)]

    def value(self, name):
        lname = name.lower()
        for v in self.values():
            if v.name.lower() == lname:
                return v.data()
        return None


class Value:
    def __init__(self, hive, off):
        self.hive = hive
        d = hive.cell(off)
        if d[:2] != b"vk":
            raise HiveError(f"brak sygnatury vk (0x{off:x})")
        name_len, self.size, self.data_off, self.type, flags = struct.unpack_from("<HIIIH", d, 2)
        raw = d[20:20 + name_len]
        self.name = raw.decode("latin-1") if flags & 1 else raw.decode("utf-16-le", "replace")

    def raw(self):
        size = self.size & 0x7FFFFFFF
        if self.size & 0x80000000:
            return struct.pack("<I", self.data_off)[:size]
        d = self.hive.cell(self.data_off)
        if d[:2] == b"db" and size > 16344:
            count, list_off = struct.unpack_from("<HI", d, 2)
            segs = self.hive.cell(list_off)
            out = b""
            for i in range(count):
                out += self.hive.cell(struct.unpack_from("<I", segs, 4 * i)[0])[:16344]
            return out[:size]
        return d[:size]

    def data(self):
        raw = self.raw()
        if self.type in (REG_SZ, REG_EXPAND_SZ):
            return raw.decode("utf-16-le", "replace").split("\0", 1)[0]
        if self.type == REG_MULTI_SZ:
            return [s for s in raw.decode("utf-16-le", "replace").split("\0") if s]
        if self.type == REG_DWORD and len(raw) >= 4:
            return struct.unpack_from("<I", raw)[0]
        if self.type == REG_QWORD and len(raw) >= 8:
            return struct.unpack_from("<Q", raw)[0]
        return raw


# --- BCD ---
BOOTMGR_GUID = "{9dea862c-5cdd-4e70-acc1-f32b344d4795}"
EL_DEFAULT_OBJECT = "23000003"
EL_DISPLAY_ORDER = "24000001"
EL_APP_DEVICE = "11000001"
EL_APP_PATH = "12000002"
EL_DESCRIPTION = "12000004"
EL_OS_DEVICE = "21000001"
EL_SYSTEM_ROOT = "22000002"


def bcd_objects(hive):
    """{guid: {element: wartosc}} ze wszystkich obiektow BCD."""
    objects = hive.key("Objects")
    if objects is None:
        raise HiveError("brak klucza Objects: to nie jest magazyn BCD")
    out = {}
    for obj in objects.subkeys():
        elements = {}
        el_key = obj.subkey("Elements")
        for el in el_key.subkeys() if el_key else []:
            elements[el.name.lower()] = el.value("Element")
        desc = obj.subkey("Description")
        elements["type"] = desc.value("Type") if desc else None
        out[obj.name.lower()] = elements
    return out


def guid_bytes(text):
    """GUID w zapisie {xxxxxxxx-...} na 16 bajtow w kolejnosci Windows (mieszana)."""
    h = text.strip("{}").replace("-", "")
    b = bytes.fromhex(h)
    return b[3::-1] + b[5:3:-1] + b[7:5:-1] + b[8:]
