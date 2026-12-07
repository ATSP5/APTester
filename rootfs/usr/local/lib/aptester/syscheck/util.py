"""Wspolne funkcje: wyniki kontroli, polecenia, montowanie z porzadkowaniem przy wyjsciu."""
import atexit
import json
import os
import signal
import subprocess
import sys
import time

WORK = os.environ.get("APTESTER_SYSCHECK_DIR", "/run/aptester/syscheck")
RESULTS = os.environ.get("APTESTER_RESULTS_DIR", "/run/aptester/results")

LABELS = {"ok": "OK", "warn": "UWAGA", "fail": "BLAD", "info": "INFO", "fix": "NAPRAWA", "nofix": "BRAK NAPRAWY"}
RANK = {"info": 0, "ok": 0, "fix": 0, "warn": 1, "nofix": 2, "fail": 2}


class Report:
    """Ustalenia kontroli. Kazde trafia od razu na wyjscie (panel pokazuje je na biezaco) i do pliku JSON."""

    def __init__(self, kind, target):
        self.kind = kind
        self.target = target
        self.items = []
        self.data = {}
        self.started = time.time()

    def add(self, status, area, message, **extra):
        entry = {"status": status, "area": area, "message": message, **extra}
        self.items.append(entry)
        print(f"{LABELS[status]}: [{area}] {message}", flush=True)
        for line in extra.get("lines", [])[:40]:
            print(f"    {line}", flush=True)
        if len(extra.get("lines", [])) > 40:
            print(f"    ... (razem {len(extra['lines'])}, pełna lista w pliku JSON)", flush=True)
        return entry

    ok = lambda self, area, msg, **kw: self.add("ok", area, msg, **kw)
    warn = lambda self, area, msg, **kw: self.add("warn", area, msg, **kw)
    fail = lambda self, area, msg, **kw: self.add("fail", area, msg, **kw)
    info = lambda self, area, msg, **kw: self.add("info", area, msg, **kw)

    @staticmethod
    def section(title):
        print(f"\n== {title}", flush=True)

    def worst(self):
        rank = max((RANK[i["status"]] for i in self.items), default=0)
        return {0: "OK", 1: "UWAGA", 2: "BLAD"}[rank]

    def save(self, name):
        os.makedirs(RESULTS, exist_ok=True)
        path = os.path.join(RESULTS, name)
        doc = {"kind": self.kind, "target": self.target, "started": time.strftime("%Y-%m-%dT%H:%M:%S",
               time.localtime(self.started)), "duration_s": round(time.time() - self.started, 1),
               "result": self.worst(), "items": self.items, **self.data}
        with open(path, "w", encoding="utf-8") as f:
            json.dump(doc, f, ensure_ascii=False, indent=1, default=str)
        return path


def run(cmd, timeout=600, input_text=None, env=None):
    """(kod, wyjscie). Brak programu daje kod 127."""
    try:
        proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout,
                              input=input_text.encode() if input_text is not None else None,
                              stdin=None if input_text is not None else subprocess.DEVNULL,
                              env={**os.environ, **(env or {})})
        return proc.returncode, proc.stdout.decode("utf-8", "replace")
    except FileNotFoundError:
        return 127, f"brak programu {cmd[0]}"
    except subprocess.TimeoutExpired:
        return 124, f"przekroczono limit {timeout} s: {' '.join(cmd)}"


def have(program):
    return any(os.access(os.path.join(d, program), os.X_OK) for d in os.environ.get("PATH", "/usr/sbin:/usr/bin:/sbin:/bin").split(":"))


class Mounts:
    """Montowanie pod WORK/mnt. Wszystko jest odmontowywane przy wyjsciu, takze po przerwaniu testu."""

    def __init__(self):
        self.active = []  # (punkt, urzadzenie petli albo None)
        self.counter = 0
        atexit.register(self.cleanup)
        for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
            signal.signal(sig, self._signal)

    def _signal(self, signum, frame):
        self.cleanup()
        print("WYNIK: PRZERWANO", flush=True)
        os._exit(143)

    def mount(self, source, fstype=None, options="ro", loop=False):
        """Punkt montowania albo wyjatek OSError z komunikatem mount."""
        self.counter += 1
        point = os.path.join(WORK, "mnt", f"{os.getpid()}-{self.counter}")
        os.makedirs(point, exist_ok=True)
        cmd = ["mount"]
        if fstype:
            cmd += ["-t", fstype]
        opts = options + (",loop" if loop else "")
        cmd += ["-o", opts, source, point]
        code, out = run(cmd, timeout=120)
        if code != 0:
            os.rmdir(point)
            raise OSError(out.strip() or f"mount zakończony kodem {code}")
        self.active.append(point)
        return point

    def bind(self, source, target):
        code, out = run(["mount", "--bind", source, target])
        if code != 0:
            raise OSError(out.strip())
        self.active.append(target)

    def umount(self, point):
        if point in self.active:
            self.active.remove(point)
        code, _ = run(["umount", point], timeout=120)
        if code != 0:
            run(["umount", "-l", point], timeout=60)
        try:
            if point.startswith(os.path.join(WORK, "mnt")):
                os.rmdir(point)
        except OSError:
            pass

    def cleanup(self):
        os.sync()
        for point in reversed(list(self.active)):
            self.umount(point)


def blkid_all():
    """{urzadzenie: pola blkid} dla wszystkich urzadzen blokowych. blkid czyta naglowki sam, bez bazy udev."""
    out = {}
    code, text = run(["blkid", "-c", "/dev/null", "-o", "export"], timeout=120)
    for block in text.split("\n\n"):
        fields = dict(l.split("=", 1) for l in block.splitlines() if "=" in l)
        if fields.get("DEVNAME"):
            out[fields["DEVNAME"]] = fields
    return out


def plural(n, one, few, many):
    """Polska odmiana: 1 plik, 2-4 pliki (bez 12-14), 5 plikow."""
    if n == 1:
        return f"{n} {one}"
    if n % 10 in (2, 3, 4) and n % 100 not in (12, 13, 14):
        return f"{n} {few}"
    return f"{n} {many}"


def human(size):
    for unit in ("B", "KiB", "MiB", "GiB", "TiB"):
        if size < 1024 or unit == "TiB":
            return f"{size:.0f} {unit}" if unit == "B" else f"{size:.1f} {unit}"
        size /= 1024


def stamp():
    return time.strftime("%Y%m%d-%H%M%S")


def safe_join(root, path):
    """Sciezka path wewnatrz katalogu root z rozwiazaniem dowiazan symbolicznych tak, jakby root byl korzeniem
    systemu (dowiazanie /bin -> usr/bin albo /lib64/ld -> /lib/... nie wyjdzie do systemu live)."""
    parts = [p for p in path.split("/") if p not in ("", ".")]
    resolved = []
    hops = 0
    while parts:
        part = parts.pop(0)
        if part == "..":
            if resolved:
                resolved.pop()
            continue
        candidate = os.path.join(root, *resolved, part)
        if os.path.islink(candidate):
            hops += 1
            if hops > 40:
                raise OSError(f"pętla dowiązań: {path}")
            target = os.readlink(candidate)
            if target.startswith("/"):
                resolved = []
            parts = [p for p in target.split("/") if p not in ("", ".")] + parts
            continue
        resolved.append(part)
    return os.path.join(root, *resolved)


def safe_parent(root, path):
    """Jak safe_join, ale ostatni element nie jest rozwiazywany (dla lstat / zapisu samego dowiazania)."""
    head, _, tail = path.rstrip("/").rpartition("/")
    return os.path.join(safe_join(root, head or "/"), tail)


def die(message):
    print(f"BLAD: {message}", flush=True)
    print("WYNIK: BLAD", flush=True)
    sys.exit(1)
