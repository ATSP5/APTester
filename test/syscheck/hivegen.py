"""Generator malych plikow rejestru (regf) do testow: SYSTEM, SOFTWARE i BCD naprawianego "Windows".
Poprawnosc sprawdza w tescie niezalezny czytnik hivexget (libhivex).

  python3 hivegen.py system  WYJSCIE
  python3 hivegen.py software WYJSCIE BUILD UBR
  python3 hivegen.py bcd     WYJSCIE efi|bios GUID_PARTYCJI|PODPIS_DYSKU:PRZESUNIECIE
"""
import struct
import sys
import uuid

REG_SZ, REG_BINARY, REG_DWORD, REG_MULTI_SZ = 1, 3, 4, 7


class Writer:
    def __init__(self):
        self.data = bytearray()

    def cell(self, payload):
        """Dodaje zajeta komorke, zwraca jej przesuniecie wzgledem poczatku danych (po naglowku hbin)."""
        off = 32 + len(self.data)
        size = (len(payload) + 4 + 7) & ~7
        self.data += struct.pack("<i", -size) + payload + bytes(size - 4 - len(payload))
        return off

    def build(self, root_off):
        body = bytes(self.data)
        bin_size = (32 + len(body) + 8 + 4095) & ~4095
        free = bin_size - 32 - len(body)
        hbin = b"hbin" + struct.pack("<III", 0, bin_size, 0) + bytes(16) + body + struct.pack("<i", free) + bytes(free - 4)
        base = bytearray(4096)
        base[0:4] = b"regf"
        struct.pack_into("<IIQIIIIIII", base, 4, 1, 1, 0, 1, 5, 0, 1, root_off, bin_size, 1)
        checksum = 0
        for (w,) in struct.iter_unpack("<I", bytes(base[:508])):
            checksum ^= w
        struct.pack_into("<I", base, 508, checksum)
        return bytes(base) + hbin


def value(w, name, vtype, data):
    if vtype in (REG_SZ,):
        raw = (data + "\0").encode("utf-16-le")
    elif vtype == REG_MULTI_SZ:
        raw = ("\0".join(data) + "\0\0").encode("utf-16-le")
    elif vtype == REG_DWORD:
        raw = struct.pack("<I", data)
    else:
        raw = bytes(data)
    nm = name.encode("latin-1")
    if len(raw) <= 4:
        size, doff = len(raw) | 0x80000000, struct.unpack("<I", raw.ljust(4, b"\0"))[0]
    else:
        size, doff = len(raw), w.cell(raw)
    return w.cell(b"vk" + struct.pack("<HIIIHH", len(nm), size, doff, vtype, 1, 0) + nm)


def key(w, name, values, children, sk, root=False):
    """children: lista (nazwa, wartosci, dzieci). Zwraca przesuniecie nk (rodzic poprawiany pozniej)."""
    child_offs = [key(w, n, v, c, sk) for n, v, c in sorted(children, key=lambda x: x[0].upper())]
    val_offs = [value(w, *v) for v in values]
    sub_list = 0xFFFFFFFF
    if child_offs:
        entries = b"".join(struct.pack("<I", o) + sorted(children, key=lambda x: x[0].upper())[i][0][:4].encode("latin-1").ljust(4, b"\0")
                           for i, o in enumerate(child_offs))
        sub_list = w.cell(b"lf" + struct.pack("<H", len(child_offs)) + entries)
    val_list = w.cell(b"".join(struct.pack("<I", o) for o in val_offs)) if val_offs else 0xFFFFFFFF
    nm = name.encode("latin-1")
    flags = 0x20 | (0x2C if root else 0)
    nk = (b"nk" + struct.pack("<HQII", flags, 0, 0, 0) + struct.pack("<IIIIII", len(child_offs), 0, sub_list, 0xFFFFFFFF,
                                                                    len(val_offs), val_list)
          + struct.pack("<II", sk, 0xFFFFFFFF) + struct.pack("<IIIII", 64, 0, 64, 1024, 0) + struct.pack("<HH", len(nm), 0) + nm)
    off = w.cell(nk)
    # Rodzic w dzieciach: pole pod przesunieciem 16 kazdego nk.
    for c in child_offs:
        pos = c - 32 + 4 + 16
        struct.pack_into("<I", w.data, pos, off)
    return off


def build_hive(tree):
    w = Writer()
    sd = bytes([1, 0, 4, 0x80]) + bytes(16)
    sk_off = 32 + len(w.data)
    sk = b"sk" + struct.pack("<HIIII", 0, sk_off, sk_off, 1000, len(sd)) + sd
    w.cell(sk)
    name, values, children = tree
    root = key(w, name, values, children, sk_off, root=True)
    return w.build(root)


def system_hive():
    services = [
        ("disk", [("Start", REG_DWORD, 0), ("Type", REG_DWORD, 1), ("ImagePath", REG_SZ, "System32\\drivers\\disk.sys")], []),
        ("Ntfs", [("Start", REG_DWORD, 0), ("Type", REG_DWORD, 2), ("ImagePath", REG_SZ, "\\SystemRoot\\System32\\Drivers\\Ntfs.sys")], []),
        ("partmgr", [("Start", REG_DWORD, 0), ("Type", REG_DWORD, 1)], []),
        ("Spooler", [("Start", REG_DWORD, 2), ("Type", REG_DWORD, 16), ("ImagePath", REG_SZ, "%SystemRoot%\\System32\\spoolsv.exe")], []),
    ]
    tree = ("ROOT", [], [
        ("Select", [("Current", REG_DWORD, 1), ("Default", REG_DWORD, 1)], []),
        ("ControlSet001", [], [
            ("Services", [], services),
            ("Control", [], [("Session Manager", [], [("Environment", [("PROCESSOR_ARCHITECTURE", REG_SZ, "AMD64")], [])])]),
        ]),
    ])
    return build_hive(tree)


def software_hive(build, ubr):
    cv = [("ProductName", REG_SZ, "Windows 10 Pro"), ("CurrentBuildNumber", REG_SZ, build), ("CurrentBuild", REG_SZ, build),
          ("UBR", REG_DWORD, int(ubr)), ("EditionID", REG_SZ, "Professional"), ("DisplayVersion", REG_SZ, "22H2")]
    tree = ("ROOT", [], [("Microsoft", [], [("Windows NT", [], [("CurrentVersion", cv, [])])])])
    return build_hive(tree)


def bcd_hive(kind, ident):
    os_guid = "{6b5a1f3e-0000-4000-8000-0000000000aa}"
    if kind == "efi":
        part = uuid.UUID(ident).bytes_le
        blob = bytes(16) + struct.pack("<IIII", 6, 0, 0x48, 0) + part + bytes(8) + bytes(16)
        loader = "\\Windows\\system32\\winload.efi"
    else:
        sig, offset = ident.split(":")
        blob = bytes(16) + struct.pack("<IIII", 6, 0, 0x48, 0) + struct.pack("<Q", int(offset)) + bytes(8) + \
            struct.pack("<I", 1) + bytes.fromhex(sig) + bytes(12)
        loader = "\\Windows\\system32\\winload.exe"

    def el(code, vtype, data):
        return (code, [("Element", vtype, data)], [])
    objects = [
        ("{9dea862c-5cdd-4e70-acc1-f32b344d4795}", [], [
            ("Description", [("Type", REG_DWORD, 0x10100002)], []),
            ("Elements", [], [el("12000004", REG_SZ, "Windows Boot Manager"), el("23000003", REG_SZ, os_guid),
                              el("24000001", REG_MULTI_SZ, [os_guid])])]),
        (os_guid, [], [
            ("Description", [("Type", REG_DWORD, 0x10200003)], []),
            ("Elements", [], [el("11000001", REG_BINARY, blob), el("12000002", REG_SZ, loader),
                              el("12000004", REG_SZ, "Windows 11"), el("21000001", REG_BINARY, blob),
                              el("22000002", REG_SZ, "\\Windows")])]),
    ]
    tree = ("NewStoreRoot", [], [("Description", [("KeyName", REG_SZ, "BCD00000000")], []), ("Objects", [], objects)])
    return build_hive(tree)


if __name__ == "__main__":
    kind, out = sys.argv[1], sys.argv[2]
    if kind == "system":
        data = system_hive()
    elif kind == "software":
        data = software_hive(sys.argv[3], sys.argv[4])
    else:
        data = bcd_hive(sys.argv[3], sys.argv[4])
    with open(out, "wb") as f:
        f.write(data)
