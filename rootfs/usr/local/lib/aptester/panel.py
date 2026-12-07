#!/usr/bin/env python3
"""Panel WWW APTester: stan sprzetu, raporty i testy (tylko standardowa biblioteka Pythona).

Strona "/" jest publiczna i nie zawiera danych, dzieki czemu skanery widza tytul "APTester".
Wszystkie dane i testy pod /api/ wymagaja logowania. Testy nie zapisuja niczego na dyskach; wyjatkiem jest naprawa
systemu (sys_repair), ktora panel uruchamia dopiero po potwierdzeniu.
"""
import base64
import hmac
import json
import os
import re
import signal
import socket
import subprocess
import threading
import time
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

PORT = 80
BASE = Path(__file__).resolve().parent
PASSWORD = Path("/etc/aptester/password").read_text()
VERSION = Path("/etc/aptester/version").read_text().strip()
# amd64: wersja glowna; i386: wersja archeo (32-bit, Debian 12). Testy bez odpowiednika w danej wersji sa ukryte.
ARCH = (Path("/etc/aptester/arch").read_text().strip() if Path("/etc/aptester/arch").exists() else "") or "amd64"
EDITION = "archeo (32-bit)" if ARCH == "i386" else ""
WIFI = "/usr/local/sbin/wifi"
AUDIO = "/usr/local/sbin/aptester-audio"
JOB_DIR = Path("/run/aptester/jobs")
JOB_DIR.mkdir(parents=True, exist_ok=True)
SMART_BAD_ATTRS = {5: "realokowane sektory", 187: "nienaprawialne błędy", 197: "sektory oczekujące",
                   198: "sektory nie do odczytu", 199: "błędy transmisji (kabel)"}
# Atrybuty SSD, ktorych znormalizowana wartosc to pozostala zywotnosc w procentach.
SMART_WEAR_ATTRS = (231, 233, 202, 177, 169)
HOST_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9.:-]{0,252}")
NET_TRANSFER_LIMIT = 4 * 1024 ** 3


def run(cmd, timeout=20, stdin_text=None):
    """Zwraca (kod, wyjscie). Uszkodzony sprzet moze zablokowac proces w jadrze,
    wiec po przekroczeniu czasu nie czekamy na jego zakonczenie."""
    try:
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                stdin=subprocess.DEVNULL if stdin_text is None else subprocess.PIPE,
                                start_new_session=True)
    except OSError as exc:
        return 127, str(exc)
    try:
        out, _ = proc.communicate(None if stdin_text is None else stdin_text.encode(), timeout=timeout)
        return proc.returncode, out.decode("utf-8", "replace")
    except subprocess.TimeoutExpired:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except OSError:
            pass
        return 124, f"(przekroczono limit {timeout} s: {' '.join(cmd)})"


def read(path, default=""):
    try:
        return Path(path).read_text(errors="replace").strip()
    except OSError:
        return default


def run_json(cmd, timeout=20):
    _, out = run(cmd, timeout)
    try:
        return json.loads(out)
    except ValueError:
        return None


def list_disks():
    data = run_json(["lsblk", "-J", "-d", "-o", "NAME,TYPE,MODEL,SIZE,TRAN,SERIAL"]) or {}
    return [d for d in data.get("blockdevices", []) if d.get("type") == "disk"]


def pci_devices(class_prefix):
    for dev in sorted(Path("/sys/bus/pci/devices").glob("*")):
        if read(dev / "class").startswith(class_prefix):
            yield dev


def pci_name(addr):
    _, out = run(["lspci", "-s", addr])
    return out.split(" ", 1)[-1].strip() or addr


def dmesg_matches(pattern):
    _, out = run(["dmesg"])
    regex = re.compile(pattern, re.I)
    return [line for line in out.splitlines() if regex.search(line)]


def item(component, status, detail):
    return {"component": component, "status": status, "detail": detail}


def cpu_temperature():
    data = run_json(["sensors", "-j"]) or {}
    temps = []
    for chip, values in data.items():
        if not chip.startswith(("coretemp", "k10temp", "zenpower")):
            continue
        for sensor in values.values():
            if isinstance(sensor, dict):
                temps += [v for k, v in sensor.items() if k.startswith("temp") and k.endswith("_input")]
    return max(temps) if temps else None


def health_cpu():
    model = next((line.split(":", 1)[1].strip() for line in read("/proc/cpuinfo").splitlines()
                  if line.startswith("model name")), "nieznany")
    detail = f"{model}, wątków: {os.cpu_count()}"
    status = "ok"
    temp = cpu_temperature()
    if temp is not None:
        detail += f", {temp:.0f} °C"
        status = "fail" if temp >= 100 else "warn" if temp >= 85 else "ok"
    errors = dmesg_matches(r"machine check|mce: .*hardware error")
    if errors:
        status = "fail"
        detail += f", błędy MCE: {len(errors)}"
    throttled = sum(int(read(path, "0") or 0)
                    for path in Path("/sys/devices/system/cpu").glob("cpu[0-9]*/thermal_throttle/core_throttle_count"))
    if throttled:
        status = "warn" if status == "ok" else status
        detail += f", ograniczenia termiczne: {throttled}"
    present, online = read("/sys/devices/system/cpu/present"), read("/sys/devices/system/cpu/online")
    if present and online and present != online:
        status = "warn" if status == "ok" else status
        detail += f", wyłączone wątki: obecne {present}, aktywne {online}"
    return item("Procesor", status, detail)


def health_memory():
    total = next((int(line.split()[1]) for line in read("/proc/meminfo").splitlines()
                  if line.startswith("MemTotal")), 0)
    detail = f"{total / 1024 / 1024:.1f} GiB"
    status = "ok"
    corrected = uncorrected = 0
    for mc in Path("/sys/devices/system/edac/mc").glob("mc[0-9]*"):
        corrected += int(read(mc / "ce_count", "0") or 0)
        uncorrected += int(read(mc / "ue_count", "0") or 0)
    if uncorrected:
        status = "fail"
        detail += f", nienaprawialne błędy ECC: {uncorrected}"
    elif corrected:
        status = "warn"
        detail += f", naprawione błędy ECC: {corrected}"
    # ECC wskazuje konkretna kosc: liczniki sa na kazdy modul.
    for dimm in sorted(Path("/sys/devices/system/edac/mc").glob("mc[0-9]*/dimm[0-9]*")):
        ce, ue = int(read(dimm / "dimm_ce_count", "0") or 0), int(read(dimm / "dimm_ue_count", "0") or 0)
        if ce or ue:
            detail += f"; {read(dimm / 'dimm_label') or dimm.name}: naprawione {ce}, nienaprawione {ue}"
    slots = memory_slots()
    if slots:
        filled = [s for s in slots if s["size_mib"]]
        installed = sum(s["size_mib"] for s in filled)
        detail += f", kości: {len(filled)} z {len(slots)} gniazd, razem {installed / 1024:.0f} GiB"
        # System zawsze rezerwuje czesc pamieci, ale brak calej kosci oznacza zwykle zla kosc lub gniazdo.
        if installed and total / 1024 < installed * 0.85:
            status = "warn" if status == "ok" else status
            detail += " (system widzi wyraźnie mniej: sprawdź kości, gniazda i pamięć współdzieloną z GPU)"
        speeds = {s["speed"] for s in filled if s["speed"]}
        if len(speeds) > 1:
            status = "warn" if status == "ok" else status
            detail += f", różne taktowania: {', '.join(sorted(speeds))}"
    return item("Pamięć RAM", status, detail)


_slots_cache = None


def memory_slots():
    """Gniazda pamieci z SMBIOS. Sprzet sie nie zmienia, wiec wystarczy odczytac raz."""
    global _slots_cache
    if _slots_cache is None:
        _, out = run(["dmidecode", "-t", "17"])
        slots = []
        for block in out.split("\n\n"):
            if "Memory Device" not in block:
                continue
            fields = dict((k.strip(), v.strip()) for k, v in (line.split(":", 1) for line in block.splitlines() if ":" in line))
            match = re.match(r"(\d+)\s*(MB|GB|TB|MiB|GiB|TiB)", fields.get("Size", ""))
            size = 0
            if match:
                size = int(match.group(1)) * {"M": 1, "G": 1024, "T": 1024 ** 2}[match.group(2)[0]]
            speed = fields.get("Configured Memory Speed", "")
            slots.append({"locator": fields.get("Locator", ""), "size_mib": size,
                          "speed": "" if speed.lower() == "unknown" else speed})
        _slots_cache = slots
    return _slots_cache


def health_gpu():
    results = []
    for dev in pci_devices("0x03"):
        addr = dev.name
        name = pci_name(addr)
        try:
            vendor = (dev / "config").read_bytes()[:2]
        except OSError:
            vendor = b""
        if vendor in (b"", b"\xff\xff"):
            results.append(item("Karta graficzna", "fail", f"{name}: nie odpowiada na magistrali PCI"))
            continue
        status = "ok"
        driver = dev / "driver"
        notes = [f"sterownik: {driver.resolve().name}" if driver.exists() else "sterownik nie załadowany"]
        width, width_max = read(dev / "current_link_width"), read(dev / "max_link_width")
        if width and width_max and width not in ("0", width_max):
            status = "warn"
            notes.append(f"łącze PCIe x{width} z x{width_max}")
        if width == "0":
            status = "fail"
            notes.append("łącze PCIe nieaktywne")
        vram = read(dev / "mem_info_vram_total")
        if vram:
            notes.append(f"VRAM {int(vram) / 1024 ** 3:.0f} GiB")
        # Sprzetowe liczniki bledow kart AMD; "ue" to bledy nienaprawialne.
        for path in dev.glob("ras/*_err_count"):
            counts = re.search(r"ue:\s*(\d+)\s*ce:\s*(\d+)", read(path).replace("\n", " "))
            if counts and (int(counts.group(1)) or int(counts.group(2))):
                status = "fail" if int(counts.group(1)) else "warn" if status == "ok" else status
                notes.append(f"RAS {path.name.replace('_err_count', '')}: nienaprawione {counts.group(1)}, naprawione {counts.group(2)}")
        results.append(item("Karta graficzna", status, f"{name}: {', '.join(notes)}"))
    return results or [item("Karta graficzna", "warn", "nie wykryto karty na magistrali PCI")]


def health_disk(disk):
    name = f"/dev/{disk['name']}"
    label = f"Dysk {disk['name']}"
    desc = f"{disk.get('model') or 'nieznany'} ({disk.get('size')})"
    data = run_json(["smartctl", "--json", "-a", name], timeout=25)
    if not data or "smart_status" not in data:
        return item(label, "info", f"{desc}: SMART niedostępny")
    status, notes = "ok", []
    if not data["smart_status"].get("passed", True):
        status = "fail"
        notes.append("SMART zgłasza awarię")
    for attr in data.get("ata_smart_attributes", {}).get("table", []):
        raw = attr.get("raw", {}).get("value", 0)
        if attr.get("id") in SMART_BAD_ATTRS and raw > 0:
            status = "fail" if status == "fail" else "warn"
            notes.append(f"{SMART_BAD_ATTRS[attr['id']]}: {raw}")
    nvme = data.get("nvme_smart_health_information_log", {})
    if nvme.get("critical_warning"):
        status = "fail"
        notes.append(f"ostrzeżenie krytyczne NVMe: {nvme['critical_warning']}")
    if nvme.get("media_errors"):
        status = "fail" if status == "fail" else "warn"
        notes.append(f"błędy nośnika: {nvme['media_errors']}")

    # Zuzycie: NVMe podaje je wprost, a SATA SSD przez atrybuty zaleznie od producenta.
    wear = nvme.get("percentage_used")
    if wear is None:
        for attr in data.get("ata_smart_attributes", {}).get("table", []):
            if attr.get("id") in SMART_WEAR_ATTRS and 0 < attr.get("value", 0) <= 100:
                wear = 100 - attr["value"]
                break
    if wear is not None:
        notes.append(f"zużycie {wear}%")
        if wear >= 100:
            status = "fail"
        elif wear >= 90:
            status = "fail" if status == "fail" else "warn"
    spare, spare_min = nvme.get("available_spare"), nvme.get("available_spare_threshold")
    if spare is not None and spare_min and spare <= spare_min:
        status = "fail"
        notes.append(f"zapas komórek {spare}% (próg {spare_min}%)")
    if nvme.get("data_units_written"):
        notes.append(f"zapisano {nvme['data_units_written'] * 512000 / 1e12:.1f} TB")
    hours = data.get("power_on_time", {}).get("hours")
    if hours is not None:
        notes.append(f"{hours} h pracy")
    temp = data.get("temperature", {}).get("current")
    if temp is not None:
        notes.append(f"{temp} °C")
    return item(label, status, f"{desc}: {', '.join(notes) or 'SMART OK'}")


def health_pcie():
    errors = dmesg_matches(r"pcie bus error|aer: .*error")
    if errors:
        return item("Magistrala PCIe", "warn", f"błędy AER w dzienniku: {len(errors)}")
    return item("Magistrala PCIe", "ok", "brak błędów AER")


def health_io():
    errors = dmesg_matches(r"i/o error|ata\d+.*(failed|exception)|nvme.*(timeout|reset)")
    if errors:
        return item("Wejście/wyjście", "warn", f"błędy I/O w dzienniku: {len(errors)}")
    return item("Wejście/wyjście", "ok", "brak błędów I/O")


def health_network():
    results = []
    for nic in sorted(Path("/sys/class/net").glob("*")):
        if not (nic / "device").exists():
            continue
        state = read(nic / "operstate")
        errors = sum(int(read(nic / "statistics" / f, "0") or 0) for f in ("rx_errors", "tx_errors"))
        status = "warn" if errors else "ok" if state == "up" else "info"
        speed = read(nic / "speed") if state == "up" else ""
        detail = f"{state}" + (f", {speed} Mb/s" if speed else "") + (f", błędy: {errors}" if errors else "")
        results.append(item(f"Sieć {nic.name}", status, detail))
    return results


_audio_cache = (0.0, [])


def audio_cards(max_age=10):
    """Karty dzwiekowe z aptester-audio (ALSA). Krotka pamiec podreczna: lista sluzy tez do ustawien testow."""
    global _audio_cache
    if time.time() - _audio_cache[0] < max_age:
        return _audio_cache[1]
    data = run_json([AUDIO, "list", "--json"], timeout=20) or {}
    cards = data.get("cards", [])
    _audio_cache = (time.time(), cards)
    return cards


def health_audio():
    cards = audio_cards()
    # 0x0401 dzwiek (starsze karty PCI), 0x0403 HD Audio: urzadzenie bez sterownika to zwykle niedzialajacy kodek.
    orphans = [dev.name for dev in pci_devices("0x040") if read(dev / "class")[:6] in ("0x0401", "0x0403")
               and not (dev / "driver").exists()]
    codec_errors = dmesg_matches(r"azx_get_response timeout|no codecs (found|initialized)|codec_read|ac97.*not ready")
    results = []
    if not cards:
        if orphans:
            return [item("Dźwięk", "fail", f"urządzenie dźwiękowe PCI {', '.join(orphans)} bez sterownika")]
        hint = " (karty ISA: test „wykryj karty ISA”)" if ARCH == "i386" else ""
        return [item("Dźwięk", "info", f"nie wykryto karty dźwiękowej{hint}")]
    for card in cards:
        status, notes = "ok", []
        outs = [p for p in card["pcms"] if p["stream"] == "playback"]
        ins = [p for p in card["pcms"] if p["stream"] == "capture"]
        notes.append(f"wyjścia: {len(outs)}, wejścia: {len(ins)}")
        if card.get("mixer"):
            notes.append(f"kodek: {card['mixer']}")
        plugged = [j["name"].removesuffix(" Jack") for j in card.get("jacks", []) if j.get("plugged")]
        if plugged:
            notes.append(f"podłączone: {', '.join(plugged)}")
        monitors = [m["name"] or "monitor" for m in card.get("monitors", []) if m.get("present")]
        if monitors:
            notes.append(f"HDMI/DP: {', '.join(monitors)}")
        broken = [p["device"] for p in card["pcms"] if not p["ok"] and not p["busy"]]
        if broken:
            status = "fail"
            notes.append(f"nie działa: {', '.join(broken)}")
        results.append(item(f"Dźwięk {card['id']}", status, f"{card['name']}: {', '.join(notes)}"))
    if codec_errors:
        results[0]["status"] = "fail"
        results[0]["detail"] += f", kodek nie odpowiada (błędy w dzienniku: {len(codec_errors)})"
    if orphans:
        results.append(item("Dźwięk", "fail", f"urządzenie dźwiękowe PCI {', '.join(orphans)} bez sterownika"))
    return results


def health_batteries():
    results = []
    for bat in Path("/sys/class/power_supply").glob("BAT*"):
        full = read(bat / "energy_full") or read(bat / "charge_full")
        design = read(bat / "energy_full_design") or read(bat / "charge_full_design")
        if full and design and int(design):
            pct = 100 * int(full) // int(design)
            results.append(item(f"Bateria {bat.name}", "warn" if pct < 60 else "ok", f"pojemność {pct}% fabrycznej"))
    return results


_health_lock = threading.Lock()
_health_cache = (0.0, [])


def health():
    global _health_cache
    with _health_lock:
        stamp, cached = _health_cache
        if time.time() - stamp < 15:
            return cached
        result = [health_cpu(), health_memory()]
        result += health_gpu()
        result += [health_disk(d) for d in list_disks()]
        result += [health_pcie(), health_io()]
        result += health_audio()
        result += health_network() + health_batteries()
        _health_cache = (time.time(), result)
        return result


def addresses():
    data = run_json(["ip", "-j", "addr"]) or []
    return [{"iface": link["ifname"], "address": addr["local"]}
            for link in data if link["ifname"] != "lo"
            for addr in link.get("addr_info", []) if addr.get("family") == "inet"]


def list_nics():
    return [{"name": nic.name, "state": read(nic / "operstate"), "speed": read(nic / "speed")}
            for nic in sorted(Path("/sys/class/net").glob("*")) if (nic / "device").exists()]


def hwmon_sensors():
    """Czujniki wprost z sysfs: odczyt jest tak czesty, ze uruchamianie 'sensors' byloby zbedne."""
    temps, fans = [], []
    for hw in sorted(Path("/sys/class/hwmon").glob("hwmon*")):
        chip = read(hw / "name")
        for path in sorted(hw.glob("temp*_input")):
            value = read(path)
            if value.lstrip("-").isdigit():
                label = read(hw / path.name.replace("_input", "_label"))
                temps.append({"name": f"{chip} {label}".strip(), "value": round(int(value) / 1000, 1)})
        for path in sorted(hw.glob("fan*_input")):
            value = read(path)
            if value.isdigit():
                label = read(hw / path.name.replace("_input", "_label")) or path.name.split("_")[0]
                fans.append({"name": f"{chip} {label}", "rpm": int(value)})
    return temps, fans


def live_gpus():
    result = []
    for dev in pci_devices("0x03"):
        info = {"name": pci_name(dev.name)}
        busy = read(dev / "gpu_busy_percent")
        if busy.isdigit():
            info["busy"] = int(busy)
        used, total = read(dev / "mem_info_vram_used"), read(dev / "mem_info_vram_total")
        if used.isdigit() and total.isdigit():
            info["vram_used_mib"], info["vram_total_mib"] = int(used) // 1048576, int(total) // 1048576
        for hw in dev.glob("hwmon/hwmon*"):
            temp, power = read(hw / "temp1_input"), read(hw / "power1_average") or read(hw / "power1_input")
            if temp.isdigit():
                info["temp"] = int(temp) // 1000
            if power.isdigit():
                info["power_w"] = round(int(power) / 1e6, 1)
        result.append(info)
    return result


_live_lock = threading.Lock()
_live_prev = {}


def rate(key, value, now):
    """Zmiana licznika na sekunde od poprzedniego odczytu."""
    previous = _live_prev.get(key)
    _live_prev[key] = (value, now)
    if previous is None or now <= previous[1] or value < previous[0]:
        return 0.0
    return (value - previous[0]) / (now - previous[1])


def live():
    with _live_lock:
        now = time.monotonic()
        cores = []
        total_busy = 0.0
        for line in read("/proc/stat").splitlines():
            if not line.startswith("cpu"):
                break
            name, *values = line.split()
            values = [int(v) for v in values[:8]]
            idle = values[3] + values[4]
            all_time = sum(values)
            previous = _live_prev.get(name)
            _live_prev[name] = (idle, all_time)
            busy = 0.0
            if previous and all_time > previous[1]:
                busy = 100 * (1 - (idle - previous[0]) / (all_time - previous[1]))
            if name == "cpu":
                total_busy = busy
            else:
                cores.append(round(busy, 1))
        freqs = [float(line.split(":")[1]) for line in read("/proc/cpuinfo").splitlines() if line.startswith("cpu MHz")]
        power = None
        rapl = read("/sys/class/powercap/intel-rapl:0/energy_uj")
        if rapl.isdigit():
            power = round(rate("rapl", int(rapl), now) / 1e6, 1) or None

        meminfo = {line.split(":")[0]: int(line.split()[1]) for line in read("/proc/meminfo").splitlines() if ":" in line}
        total_mem, available = meminfo.get("MemTotal", 0), meminfo.get("MemAvailable", 0)

        disks = []
        stats = {line.split()[2]: line.split() for line in read("/proc/diskstats").splitlines()}
        for disk in list_disks():
            row = stats.get(disk["name"])
            if row:
                disks.append({"name": disk["name"],
                              "read_mb": round(rate(f"dr{disk['name']}", int(row[5]), now) * 512 / 1e6, 1),
                              "write_mb": round(rate(f"dw{disk['name']}", int(row[9]), now) * 512 / 1e6, 1),
                              "busy": min(100.0, round(rate(f"du{disk['name']}", int(row[12]), now) / 10, 1))})
        nets = []
        for nic in list_nics():
            base = Path("/sys/class/net") / nic["name"] / "statistics"
            nets.append({**nic,
                         "rx_mbit": round(rate(f"nr{nic['name']}", int(read(base / "rx_bytes", "0") or 0), now) * 8 / 1e6, 1),
                         "tx_mbit": round(rate(f"nt{nic['name']}", int(read(base / "tx_bytes", "0") or 0), now) * 8 / 1e6, 1),
                         "errors": sum(int(read(base / f, "0") or 0) for f in ("rx_errors", "tx_errors"))})
        temps, fans = hwmon_sensors()
        return {
            "cpu": {"busy": round(total_busy, 1), "cores": cores, "freq_mhz": round(sum(freqs) / len(freqs)) if freqs else None,
                    "freq_max_mhz": round(max(freqs)) if freqs else None, "power_w": power,
                    "load": read("/proc/loadavg").split()[:3]},
            "memory": {"total_mib": total_mem // 1024, "used_mib": (total_mem - available) // 1024},
            "disks": disks, "nets": nets, "gpus": live_gpus(), "temps": temps, "fans": fans,
        }


def summary():
    dmi = Path("/sys/class/dmi/id")
    uptime = float(read("/proc/uptime", "0 0").split()[0])
    return {
        "version": VERSION,
        "arch": ARCH,
        "edition": EDITION,
        "hostname": socket.gethostname(),
        "machine": f"{read(dmi / 'sys_vendor')} {read(dmi / 'product_name')}".strip(),
        "board": f"{read(dmi / 'board_vendor')} {read(dmi / 'board_name')}".strip(),
        "bios": f"{read(dmi / 'bios_vendor')} {read(dmi / 'bios_version')} ({read(dmi / 'bios_date')})",
        "kernel": os.uname().release,
        "uptime": int(uptime),
        "addresses": addresses(),
        "gpu_safe_mode": "modprobe.blacklist=" in read("/proc/cmdline"),
    }


def section_commands(name):
    if name == "disks":
        cmds = [["lsblk", "-o", "NAME,TYPE,SIZE,MODEL,SERIAL,TRAN,FSTYPE,MOUNTPOINTS"]]
        return cmds + [["smartctl", "-x", f"/dev/{d['name']}"] for d in list_disks()]
    if name == "network":
        return SECTIONS[name][1] + [c for nic in list_nics() for c in (["ethtool", nic["name"]], ["ethtool", "-S", nic["name"]])]
    if name == "audio":
        cmds = SECTIONS[name][1] + [["amixer", "-c", str(card["index"])] for card in audio_cards()]
        codecs = sorted(str(p) for p in Path("/proc/asound").glob("card*/codec#*"))
        elds = sorted(str(p) for p in Path("/proc/asound").glob("card*/eld#*"))
        return cmds + ([["head", "-n", "30"] + codecs] if codecs else []) + ([["cat"] + elds] if elds else [])
    return SECTIONS[name][1]


SECTIONS = {
    "system": ("System i płyta główna", [["dmidecode", "-t", "system", "-t", "baseboard", "-t", "bios"], ["uname", "-a"]]),
    "cpu": ("Procesor", [["lscpu"], ["dmidecode", "-t", "processor"]]),
    "instructions": ("Instrukcje procesora", [["aptester-isa", "--list"]]),
    "memory": ("Pamięć RAM", [["free", "-h"], ["dmidecode", "-t", "memory"], ["dmidecode", "-t", "20"], ["ras-mc-ctl", "--error-count"]]),
    "gpu": ("Karta graficzna", [["lspci", "-nnvk", "-d", "::0300"], ["lspci", "-nnvk", "-d", "::0302"], ["lspci", "-nnvk", "-d", "::0380"], ["vulkaninfo", "--summary"]]),
    "display": ("Wyjścia obrazu i monitory", [["aptester-gfx2d", "info"]]),
    "audio": ("Dźwięk", [["aptester-audio", "list"], ["cat", "/proc/asound/cards"], ["aplay", "-l"], ["arecord", "-l"]]),
    "pci": ("Urządzenia PCI", [["lspci", "-nnk"]]),
    "usb": ("Urządzenia USB", [["lsusb", "-t"], ["lsusb"]]),
    "disks": ("Dyski i SMART", []),
    "sensors": ("Czujniki", [["sensors"]]),
    "network": ("Sieć", [["ip", "addr"], ["ip", "route"], ["networkctl", "--no-pager", "status", "--all"]]),
    "ras": ("Błędy sprzętowe (RAS)", [["ras-mc-ctl", "--summary"], ["ras-mc-ctl", "--errors"]]),
    "errors": ("Błędy jądra", [["dmesg", "-T", "--level=emerg,alert,crit,err,warn"]]),
    "dmesg": ("Pełny dziennik jądra", [["dmesg", "-T"]]),
    "hardware": ("Pełny spis sprzętu", [["inxi", "-Fxxxz", "-c", "0"]]),
}


def section(name):
    parts = []
    for cmd in section_commands(name):
        _, out = run(cmd, timeout=40)
        parts.append(f"$ {' '.join(cmd)}\n{out.rstrip()}\n")
    return "\n".join(parts)


SBIN = "/usr/local/sbin"
RESULTS_DIR = Path("/run/aptester/results")
RESULT_RE = re.compile(r"[A-Za-z0-9_.-]+\.(json|csv)")

# Ustawienia testu scen 3D (aptester-gpu3d). Pierwsza wartosc z "choices" w "default" jest domyslna.
# "modes": tryby renderowania, w ktorych opcja dziala (panel wyszarza pozostale).
GPU3D_OPTIONS = [
    {"id": "mode", "label": "Renderowanie", "default": "raster", "choices": [
        ["raster", "rasteryzacja"], ["rt", "rasteryzacja + śledzenie promieni"], ["pt", "śledzenie ścieżek (path tracing)"]]},
    {"id": "resolution", "label": "Rozdzielczość", "default": "native", "choices": [
        ["native", "jak ekran"], ["1280x720", "1280×720"], ["1920x1080", "1920×1080"], ["2560x1440", "2560×1440"], ["3840x2160", "3840×2160"]]},
    {"id": "scale", "label": "Skala renderowania (SSAA)", "default": "1", "choices": [
        ["0.5", "50%"], ["0.75", "75%"], ["1", "100%"], ["1.5", "150% (SSAA)"], ["2", "200% (SSAA 4×)"]]},
    {"id": "msaa", "label": "Antyaliasing MSAA", "default": "4", "modes": ["raster", "rt"], "choices": [
        ["0", "wyłączony"], ["2", "2×"], ["4", "4×"], ["8", "8×"], ["16", "16×"]]},
    {"id": "tess", "label": "Teselacja", "default": "1", "modes": ["raster", "rt"], "choices": [
        ["1", "wyłączona"], ["2", "2"], ["4", "4"], ["8", "8"], ["16", "16"], ["32", "32"], ["64", "64"]]},
    {"id": "shadows", "label": "Cienie (mapa cieni)", "default": "2048", "modes": ["raster"], "choices": [
        ["0", "wyłączone"], ["1024", "1024"], ["2048", "2048"], ["4096", "4096"], ["8192", "8192"]]},
    {"id": "pcf", "label": "Wygładzanie cieni", "default": "1", "modes": ["raster"], "choices": [
        ["0", "brak"], ["1", "3×3"], ["2", "5×5"], ["3", "7×7"]]},
    {"id": "ssao", "label": "Okluzja otoczenia (SSAO)", "default": "16", "modes": ["raster"], "choices": [
        ["0", "wyłączona"], ["8", "8 próbek"], ["16", "16 próbek"], ["32", "32 próbki"], ["64", "64 próbki"]]},
    {"id": "lights", "label": "Światła punktowe", "default": "8", "choices": [
        ["0", "0"], ["1", "1"], ["4", "4"], ["8", "8"], ["16", "16"], ["32", "32"]]},
    {"id": "rt-spp", "label": "Próbki (promienie) na piksel", "default": "1", "modes": ["rt", "pt"], "choices": [
        ["1", "1"], ["2", "2"], ["4", "4"], ["8", "8"], ["16", "16"]]},
    {"id": "rt-bounces", "label": "Odbicia promieni", "default": "2", "modes": ["rt", "pt"], "choices": [
        ["1", "1"], ["2", "2"], ["3", "3"], ["4", "4"], ["6", "6"], ["8", "8"]]},
    {"id": "rt-ao", "label": "Okluzja promieniami (RTAO)", "default": "2", "modes": ["rt"], "choices": [
        ["0", "wyłączona"], ["1", "1 promień"], ["2", "2 promienie"], ["4", "4 promienie"], ["8", "8 promieni"], ["16", "16 promieni"]]},
    {"id": "rt-shadows", "label": "Cienie promieniami", "default": "1", "modes": ["rt"], "choices": [["1", "tak"], ["0", "nie"]]},
    {"id": "rt-reflections", "label": "Odbicia lustrzane", "default": "1", "modes": ["rt"], "choices": [["1", "tak"], ["0", "nie"]]},
    {"id": "auto-spp", "label": "Więcej próbek, gdy FPS nie spada", "default": "1", "modes": ["rt", "pt"], "choices": [["1", "tak"], ["0", "nie"]]},
    {"id": "detail", "label": "Gęstość siatek", "default": "1", "choices": [
        ["0.5", "niska"], ["1", "średnia"], ["1.5", "wysoka"], ["2", "bardzo wysoka"]]},
    {"id": "step-seconds", "label": "Czas jednego etapu", "default": "8", "choices": [
        ["5", "5 s"], ["8", "8 s"], ["15", "15 s"], ["30", "30 s"]]},
    {"id": "max-minutes", "label": "Limit czasu testu", "default": "30", "choices": [
        ["10", "10 min"], ["30", "30 min"], ["60", "60 min"], ["120", "120 min"]]},
]

DRIVER_OPTION = {"id": "driver", "label": "Sterownik", "default": "card", "choices": [
    ["card", "sterownik karty (KMS)"], ["none", "bez sterownika: obraz VESA / UEFI"]]}
GPU2D_PATTERN_OPTIONS = [
    {"id": "seconds", "label": "Czas jednego obrazu", "default": "6", "choices": [["4", "4 s"], ["6", "6 s"], ["10", "10 s"], ["20", "20 s"]]},
    DRIVER_OPTION,
]
GPU2D_BENCH_OPTIONS = [
    {"id": "seconds", "label": "Czas jednego pomiaru", "default": "2", "choices": [["1", "1 s"], ["2", "2 s"], ["5", "5 s"]]},
    DRIVER_OPTION,
]
GPU2D_VRAM_OPTIONS = [
    {"id": "mb", "label": "Najwięcej pamięci", "default": "256", "choices": [
        ["16", "16 MiB"], ["64", "64 MiB"], ["256", "256 MiB"], ["1024", "1 GiB"], ["4096", "4 GiB"]]},
    DRIVER_OPTION,
]


def audio_device_choices(stream, auto_label):
    choices = [["auto" if auto_label else "all", auto_label or "wszystkie"]]
    for card in audio_cards():
        for pcm in card["pcms"]:
            if pcm["stream"] == stream:
                choices.append([pcm["device"], f"{pcm['device']}: {card['name']} – {pcm['name']}"])
    return choices


SOURCE_OPTION = {"id": "source", "label": "Źródło nagrywania", "default": "auto", "choices": [
    ["auto", "bez zmian (domyślne karty)"], ["line", "wejście liniowe"], ["mic", "mikrofon (gniazdo)"], ["internal", "mikrofon wbudowany"]]}


def audio_out_options():
    return [
        {"id": "device", "label": "Wyjście", "default": "all", "choices": audio_device_choices("playback", None)},
        {"id": "signal", "label": "Sygnał", "default": "tone", "choices": [
            ["tone", "ton, inny na każdym kanale"], ["voice", "głos: nazwa kanału (speaker-test)"],
            ["sweep", "przemiatanie 20 Hz – 20 kHz"], ["noise", "szum różowy"]]},
        {"id": "level", "label": "Poziom", "default": "-12", "choices": [
            ["-30", "−30 dBFS (cicho)"], ["-20", "−20 dBFS"], ["-12", "−12 dBFS"], ["-6", "−6 dBFS (głośno)"]]},
        {"id": "seconds", "label": "Czas na kanał", "default": "2", "choices": [["1", "1 s"], ["2", "2 s"], ["4", "4 s"], ["8", "8 s"]]},
    ]


def audio_in_options():
    return [
        {"id": "device", "label": "Wejście", "default": "all", "choices": audio_device_choices("capture", None)},
        {"id": "seconds", "label": "Czas nagrania", "default": "5", "choices": [["3", "3 s"], ["5", "5 s"], ["10", "10 s"], ["30", "30 s"]]},
        SOURCE_OPTION,
    ]


def audio_loop_options():
    return [
        {"id": "out", "label": "Wyjście", "default": "auto", "choices": audio_device_choices("playback", "automatycznie (analogowe tej samej karty)")},
        {"id": "in", "label": "Wejście", "default": "auto", "choices": audio_device_choices("capture", "automatycznie (analogowe tej samej karty)")},
        {"id": "path", "label": "Połączenie", "default": "cable", "choices": [
            ["cable", "kabel: wyjście → wejście (pomiar jakości)"], ["acoustic", "głośnik → mikrofon (czy dźwięk dociera)"]]},
        {"id": "level", "label": "Poziom wyjścia", "default": "auto", "choices": [
            ["auto", "automatycznie (bez przesterowania)"], ["-20", "−20 dBFS"], ["-10", "−10 dBFS"], ["-6", "−6 dBFS"], ["-3", "−3 dBFS"]]},
        SOURCE_OPTION,
    ]


SYSCHECK = f"{SBIN}/aptester-system-check"
SYS_LEVEL_OPTION = {"id": "level", "label": "Zakres kontroli plików", "default": "quick", "choices": [
    ["quick", "szybki: rozruch, pliki krytyczne, sterowniki startowe, pakiety podstawowe"],
    ["full", "pełny: wszystkie pliki systemowe Windows / wszystkie pakiety (długo)"]]}
_media_cache = (0.0, [])
_media_lock = threading.Lock()


def _refresh_media():
    global _media_cache
    try:
        found = run_json([SYSCHECK, "media", "--json"], timeout=300)
        if isinstance(found, list):
            _media_cache = (time.time(), found)
    finally:
        _media_lock.release()


def install_media(max_age=120):
    """Nosniki instalacyjne Windows, Debiana i Ubuntu (lista do ustawien naprawy). Wyszukiwanie montuje partycje
    i trwa nawet minute, wiec idzie w tle: panel od razu dostaje ostatnia liste. Nie w trakcie kontroli i naprawy
    systemu, bo montowalyby te same partycje."""
    global _media_cache
    # Wynik ostatniego wyszukiwania (takze z testu "wykryj nosniki") zapisuje samo narzedzie.
    try:
        cache = Path("/run/aptester/syscheck/media.json")
        if cache.stat().st_mtime > _media_cache[0]:
            _media_cache = (cache.stat().st_mtime, json.loads(cache.read_text())["media"])
    except (OSError, ValueError, KeyError):
        pass
    busy = any(j["status"] == "running" and TESTS[j["test"]]["group"] == "system" for j in list(_jobs.values()))
    if time.time() - _media_cache[0] >= max_age and not busy and _media_lock.acquire(blocking=False):
        threading.Thread(target=_refresh_media, daemon=True).start()
    return _media_cache[1]


def sys_repair_options():
    media = [["auto", "automatycznie: wszystkie wykryte nośniki"], ["none", "bez nośnika: tylko kopie na dysku (WinSxS, pamięć apt)"]]
    media += [[m["id"], f"{m['id']}: {m['description']}"[:160]] for m in install_media()]
    return [
        {"id": "mode", "label": "Tryb", "default": "auto", "choices": [
            ["auto", "automatyczny: napraw wszystko, co się da"], ["plan", "tylko plan: pokaż, co zostanie zrobione (bez zapisu)"]]},
        {"id": "media", "label": "Nośnik instalacyjny", "default": "auto", "choices": media},
        {"id": "scope", "label": "Co naprawiać", "default": "all", "choices": [
            ["all", "wszystko"], ["boot", "tylko rozruch: tablica partycji, sektory, bootmgr/GRUB, BCD, ESP"],
            ["files", "tylko pliki systemowe"], ["fs", "tylko systemy plików (chkdsk/fsck)"]]},
        SYS_LEVEL_OPTION,
        {"id": "unverified", "label": "Pliki z nośnika w innej wersji niż system", "default": "no", "choices": [
            ["no", "nie kopiuj (tylko pliki zweryfikowane)"], ["yes", "kopiuj także niezweryfikowane (ryzyko niezgodności)"]]},
        {"id": "hiberfile", "label": "Windows w hibernacji / szybkim uruchamianiu", "default": "keep", "choices": [
            ["keep", "nie zapisuj na partycję Windows"], ["remove", "usuń stan hibernacji i napraw (niezapisane dane sesji przepadną)"]]},
    ]


SYS_SCAN_NOTE = ("Tylko odczyt. Tablica partycji (MBR/GPT z sumami CRC i kopią), kod rozruchowy MBR, sektory rozruchowe NTFS/FAT "
                 "z kopiami, systemy plików (ntfsfix, fsck), dla Windows 10/11: rejestr, BCD, ESP, bootmgr, pliki systemowe "
                 "i sterowniki startowe sprawdzane skrótami z katalogów podpisów Windows; dla Debiana i Ubuntu: sumy MD5 plików "
                 "pakietów, jądra, initramfs, GRUB (BIOS i UEFI), fstab. Wynik z listą uszkodzonych plików w pliku JSON.")
SYS_REPAIR_NOTE = ("ZAPISUJE NA DYSKU. Podłącz nośnik instalacyjny tego systemu (pendrive, płyta albo plik ISO na innym dysku). "
                   "Pliki trafiają na dysk tylko, gdy zgadzają się z sumami zapisanymi w naprawianym systemie (katalogi podpisów "
                   "Windows, baza dpkg). Zastąpione pliki trafiają do APTester-backup (Windows) albo /var/backups/aptester-* "
                   "(Linux). Po naprawie kontrola jest powtarzana; czego nie da się naprawić, opisuje komunikat z dalszymi krokami.")
SYS_REPAIR_CONFIRM = ("Naprawa ZAPISZE zmiany na wybranym dysku (tablica partycji, sektory rozruchowe, pliki systemowe). "
                      "Przed naprawą warto mieć kopię ważnych danych. Kontynuować?")

GPU3D_NOTE = ("Obraz pojawia się na monitorze badanego komputera. Scena zaczyna od sześcianu, potem czajnik i czaszka, a dalej "
              "podwaja liczbę obiektów, aż średni FPS etapu spadnie do 1. Wyniki z wszystkimi ustawieniami i pomiarami (FPS, "
              "obciążenie GPU, VRAM, temperatury, wierzchołki) trafiają do pliku JSON i CSV oraz do pełnego raportu. Śledzenie "
              "promieni działa w shaderach (OpenGL 4.3), także na kartach bez rdzeni RT.")

# group: "cpu" itd. wybiera sekcje w panelu; target: "disk" lub "nic" wymaga wskazania urzadzenia.
# options: ustawienia wybierane w panelu, dopisywane do polecenia jako --id=wartosc (lista albo funkcja,
# gdy wybor zalezy od sprzetu, np. urzadzenia dzwiekowe). arch: tylko w danej wersji; requires: potrzebny plik.
TESTS = {
    "cpu": {"group": "cpu", "label": "CPU: pełny test (instrukcje + obciążenie)", "time": "ok. 5 min", "cmd": lambda t, p: [f"{SBIN}/aptester-cpu-test"]},
    "cpu_isa": {"group": "cpu", "label": "CPU: instrukcje na każdym wątku", "time": "ok. 1 min", "cmd": lambda t, p: [f"{SBIN}/aptester-isa"]},
    "ram_quick": {"group": "ram", "label": "RAM: szybkie obciążenie", "time": "2 min", "cmd": lambda t, p: ["stress-ng", "--vm", "0", "--vm-bytes", "80%", "--verify", "--timeout", "120s", "--metrics-brief"]},
    "ram_full": {"group": "ram", "label": "RAM: pełny test z adresami błędów", "time": "minuty do godzin", "cmd": lambda t, p: [f"{SBIN}/aptester-ram-test", "--passes", "2"]},
    "gpu2d_info": {"group": "gpu2d", "label": "GPU 2D: wyjścia, monitory (EDID) i tryby", "time": "kilka sekund",
                   "cmd": lambda t, p: [f"{SBIN}/aptester-gpu-test", "2d-info"]},
    "gpu2d_patterns": {"group": "gpu2d", "label": "GPU 2D: obrazy testowe na monitorze", "time": "ok. 1 min",
                       "options": GPU2D_PATTERN_OPTIONS, "cmd": lambda t, p: [f"{SBIN}/aptester-gpu-test", "2d-patterns"],
                       "note": "Pasy kolorów, pełne kolory (martwe i świecące piksele), gradienty (przejścia tonalne), szachownica 1 px "
                               "(ostrość, skalowanie), siatka z ramką (geometria, overscan) i ruchomy pas (smugi, rozrywanie obrazu). "
                               "Na klawiaturze badanego komputera: spacja przechodzi dalej, Esc kończy, H ukrywa napisy."},
    "gpu2d_bench": {"group": "gpu2d", "label": "GPU 2D: bufor ramki i odświeżanie", "time": "ok. 30 s",
                    "options": GPU2D_BENCH_OPTIONS, "cmd": lambda t, p: [f"{SBIN}/aptester-gpu-test", "2d-bench"],
                    "note": "Zapis, odczyt i kopiowanie w pamięci obrazu, wypełnianie, pełne przerysowanie ekranu oraz zmierzona "
                            "częstotliwość odświeżania i opuszczone klatki (vsync). Działa na każdej karcie z obrazem, także bez 3D."},
    "gpu2d_vram": {"group": "gpu2d", "label": "GPU 2D: pamięć przez bufory ramki", "time": "od sekund do kilku minut",
                   "options": GPU2D_VRAM_OPTIONS, "cmd": lambda t, p: [f"{SBIN}/aptester-gpu-test", "2d-vram"],
                   "note": "Zapis i odczyt wzorców w buforach obrazu z adresami i bitami błędów. Sprawdza VRAM kart z własną pamięcią "
                           "(radeon, amdgpu, nouveau, Matrox, ASPEED, VESA), także starych kart bez Vulkana. Karty zintegrowane "
                           "trzymają bufory w RAM: wynik to zaznacza."},
    "gpu": {"group": "gpu", "label": "GPU 3D: sterownik i renderowanie (glmark2)", "time": "kilka minut", "cmd": lambda t, p: [f"{SBIN}/aptester-gpu-test", "render"]},
    "gpu_vram": {"group": "gpu", "label": "GPU: pamięć VRAM (Vulkan)", "time": "6 min na kartę", "requires": "/usr/local/bin/memtest_vulkan",
                 "cmd": lambda t, p: [f"{SBIN}/aptester-gpu-test", "vram"]},
    "gpu_stress": {"group": "gpu", "label": "GPU 3D: obciążenie", "time": "10 min", "cmd": lambda t, p: [f"{SBIN}/aptester-gpu-test", "stress"]},
    "gpu_scene": {"group": "gpu", "label": "GPU 3D: sceny do 1 FPS", "time": "kilka do kilkudziesięciu minut",
                  "options": GPU3D_OPTIONS, "note": GPU3D_NOTE, "cmd": lambda t, p: [f"{SBIN}/aptester-gpu-test", "scene"]},
    "audio_info": {"group": "audio", "label": "Dźwięk: karty, kodeki i gniazda", "time": "kilka sekund",
                   "cmd": lambda t, p: [f"{SBIN}/aptester-audio-test", "info"]},
    "audio_out": {"group": "audio", "label": "Dźwięk: wyjścia (sygnał na każdym kanale)", "time": "kilka sekund na kanał",
                  "options": audio_out_options, "cmd": lambda t, p: [f"{SBIN}/aptester-audio-test", "outputs"],
                  "note": "Sygnał gra kolejno na każdym kanale każdego wyjścia: głośniki, słuchawki, HDMI/DisplayPort, S/PDIF, USB. "
                          "Program wykrywa błędy karty, przerwy w strumieniu i odchyłkę zegara; czy dźwięk słychać, oceniasz słuchem."},
    "audio_in": {"group": "audio", "label": "Dźwięk: wejścia (szum, przydźwięk, przester, bity)", "time": "kilka sekund na wejście",
                 "options": audio_in_options, "cmd": lambda t, p: [f"{SBIN}/aptester-audio-test", "inputs"],
                 "note": "Nagranie z każdego wejścia: poziom, szum, składowa stała, przydźwięk 50/60 Hz, przesterowanie, cyfrowa cisza "
                         "i zablokowane bity przetwornika. Przy mikrofonie powiedz coś w trakcie nagrania."},
    "audio_loop": {"group": "audio", "label": "Dźwięk: jakość w pętli wyjście → wejście", "time": "ok. 15 s",
                   "options": audio_loop_options, "cmd": lambda t, p: [f"{SBIN}/aptester-audio-test", "loop"],
                   "note": "Połącz kablem jack 3,5 mm wyjście (zielone) z wejściem liniowym (niebieskie). Pomiar: THD, THD+N, SNR, "
                           "pasmo przenoszenia 20 Hz – 20 kHz, przesłuch i zamiana kanałów, trzaski i przerwy, opóźnienie, różnica "
                           "zegarów kart. Wyniki trafiają do pliku JSON i pełnego raportu."},
    "audio_beep": {"group": "audio", "label": "Dźwięk: głośniczek systemowy (PC speaker)", "time": "3 s",
                   "cmd": lambda t, p: [f"{SBIN}/aptester-audio-test", "beep"]},
    "audio_isa": {"group": "audio", "label": "Dźwięk: wykryj karty ISA (Sound Blaster i zgodne)", "time": "do 1 min", "arch": ("i386",),
                  "cmd": lambda t, p: [f"{SBIN}/aptester-audio-test", "isa"]},
    "disk_smart": {"group": "disk", "target": "disk", "label": "Dysk: krótki autotest SMART", "time": "kilka minut", "cmd": lambda t, p: [f"{SBIN}/aptester-smart-test", t, "short"]},
    "disk_smart_long": {"group": "disk", "target": "disk", "label": "Dysk: pełny autotest SMART", "time": "nawet godziny", "cmd": lambda t, p: [f"{SBIN}/aptester-smart-test", t, "long"]},
    "disk_read": {"group": "disk", "target": "disk", "label": "Dysk: prędkość odczytu", "time": "30 s", "cmd": lambda t, p: ["fio", "--name=odczyt", f"--filename={t}", "--readonly", "--rw=read", "--bs=1M", "--direct=1", "--runtime=30", "--time_based"]},
    "disk_load": {"group": "disk", "target": "disk", "label": "Dysk: obciążenie odczytem", "time": "2 min", "cmd": lambda t, p: [f"{SBIN}/aptester-disk-test", t, "load"]},
    "disk_surface": {"group": "disk", "target": "disk", "label": "Dysk: skan powierzchni", "time": "nawet godziny", "cmd": lambda t, p: [f"{SBIN}/aptester-disk-test", t, "surface"]},
    "net": {"group": "net", "target": "nic", "peer": True, "label": "LAN: łącze, błędy, utrata pakietów", "time": "1 min", "cmd": lambda t, p: [f"{SBIN}/aptester-net-test", t] + ([p] if p else [])},
    "sys_scan": {"group": "system", "target": "disk", "label": "System: sprawdź rozruch, partycje i pliki systemowe",
                 "time": "od 1 min (szybki) do godziny (pełny)", "options": [SYS_LEVEL_OPTION], "note": SYS_SCAN_NOTE,
                 "cmd": lambda t, p: [SYSCHECK, "scan", t]},
    "sys_repair": {"group": "system", "target": "disk", "label": "System: napraw z nośnika instalacyjnego",
                   "time": "od kilku minut", "options": sys_repair_options, "note": SYS_REPAIR_NOTE,
                   "confirm": SYS_REPAIR_CONFIRM, "cmd": lambda t, p: [SYSCHECK, "repair", t]},
    "sys_media": {"group": "system", "label": "System: wykryj nośniki instalacyjne", "time": "do 1 min",
                  "cmd": lambda t, p: [SYSCHECK, "media", "--fresh"]},
    "bench_cpu": {"group": "bench", "label": "Benchmark: CPU", "time": "ok. 2 min", "cmd": lambda t, p: [f"{SBIN}/aptester-bench", "cpu"]},
    "bench_ram": {"group": "bench", "label": "Benchmark: RAM", "time": "ok. 1 min", "cmd": lambda t, p: [f"{SBIN}/aptester-bench", "ram"]},
    "bench_gpu": {"group": "bench", "label": "Benchmark: GPU 3D i VRAM", "time": "kilka minut", "cmd": lambda t, p: [f"{SBIN}/aptester-bench", "gpu"]},
    "bench_gpu2d": {"group": "bench", "label": "Benchmark: grafika 2D", "time": "ok. 30 s", "cmd": lambda t, p: [f"{SBIN}/aptester-bench", "gpu2d"]},
    "bench_disk": {"group": "disk", "target": "disk", "label": "Benchmark: dysk (odczyt)", "time": "ok. 1 min", "cmd": lambda t, p: [f"{SBIN}/aptester-bench", "disk", t]},
    "bench_net": {"group": "net", "target": "nic", "peer": True, "label": "Benchmark: LAN (iperf3)", "time": "ok. 1 min", "cmd": lambda t, p: [f"{SBIN}/aptester-bench", "net", t] + ([p] if p else [])},
}

_jobs = {}
_jobs_lock = threading.Lock()


def test_options(spec):
    opts = spec.get("options", [])
    return opts() if callable(opts) else opts


def test_available(spec):
    if "arch" in spec and ARCH not in spec["arch"]:
        return False
    return not spec.get("requires") or Path(spec["requires"]).exists()


def option_args(spec, options):
    """Tylko wartosci z listy: do polecenia nie trafia nic, czego panel nie przewiduje."""
    options = options if isinstance(options, dict) else {}
    known = {o["id"]: o for o in test_options(spec)}
    for key in options:
        if key not in known:
            raise ValueError(f"nieznane ustawienie: {key}")
    args = []
    for oid, opt in known.items():
        value = str(options.get(oid, opt["default"]))
        if value not in {c[0] for c in opt["choices"]}:
            raise ValueError(f"nieprawidłowa wartość ustawienia „{opt['label']}”")
        args.append(f"--{oid}={value}")
    return args


def start_job(test, device, peer=None, options=None):
    spec = TESTS.get(test)
    if spec is None or not test_available(spec):
        raise ValueError("nieznany test")
    extra = option_args(spec, options)
    target = None
    if spec.get("target") == "disk":
        if device not in {d["name"] for d in list_disks()}:
            raise ValueError("nieznany dysk")
        target = f"/dev/{device}"
    elif spec.get("target") == "nic":
        if device not in {n["name"] for n in list_nics()}:
            raise ValueError("nieznany interfejs sieciowy")
        target = device
    peer = str(peer or "").strip()
    if peer and (not spec.get("peer") or not HOST_RE.fullmatch(peer)):
        raise ValueError("nieprawidłowy adres komputera")
    with _jobs_lock:
        for job in _jobs.values():
            if job["test"] == test and job["device"] == device and job["status"] == "running":
                raise ValueError("ten test już trwa")
            # Kontrola i naprawa tego samego dysku naraz montowalyby te same partycje.
            if (spec["group"] == "system" and job["status"] == "running" and TESTS[job["test"]]["group"] == "system"
                    and job["device"] == device):
                raise ValueError("na tym dysku trwa już kontrola albo naprawa systemu")
        job_id = uuid.uuid4().hex[:12]
        log_path = JOB_DIR / f"{job_id}.log"
        cmd = spec["cmd"](target, peer) + extra
        with open(log_path, "wb") as log:
            log.write(f"$ {' '.join(cmd)}\n".encode())
            log.flush()
            proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                                    start_new_session=True)
        job = {"id": job_id, "test": test, "device": device, "label": spec["label"], "status": "running",
               "returncode": None, "started": time.time(), "finished": None, "pid": proc.pid, "log": str(log_path)}
        _jobs[job_id] = job
    threading.Thread(target=_watch_job, args=(job, proc), daemon=True).start()
    return job_id


def _watch_job(job, proc):
    code = proc.wait()
    job.update(returncode=code, finished=time.time(),
               status="stopped" if job.get("stop_requested") else "passed" if code == 0 else "failed")


def stop_job(job_id):
    job = _jobs.get(job_id)
    if job is None:
        raise ValueError("nieznany test")
    if job["status"] == "running":
        job["stop_requested"] = True
        try:
            os.killpg(job["pid"], signal.SIGTERM)
        except OSError:
            pass


def job_public(job, tail=32768):
    try:
        with open(job["log"], "rb") as log:
            log.seek(0, os.SEEK_END)
            log.seek(max(0, log.tell() - tail))
            output = log.read().decode("utf-8", "replace")
    except OSError:
        output = ""
    keys = ("id", "test", "device", "label", "status", "returncode", "started", "finished")
    return {**{k: job[k] for k in keys}, "output": output}


def jobs_list():
    return sorted((job_public(j) for j in list(_jobs.values())), key=lambda j: -j["started"])


def wifi_status():
    _, out = run([WIFI, "status"])
    return dict(line.split("=", 1) for line in out.splitlines() if "=" in line)


def wifi_scan():
    code, out = run([WIFI, "scan"], timeout=40)
    if code != 0:
        raise ValueError(out.strip() or "skanowanie nie powiodło się")
    networks = []
    for line in out.splitlines():
        parts = line.split("\t", 2)
        if len(parts) == 3:
            networks.append({"signal": int(parts[0]), "secured": parts[1] == "secured", "ssid": parts[2]})
    return networks


def wifi_connect(data):
    cmd = [WIFI, "connect", str(data.get("ssid") or "")]
    for key in ("ip", "gateway", "dns"):
        if data.get(key):
            cmd += [f"--{key}", str(data[key])]
    code, out = run(cmd, timeout=90, stdin_text=str(data.get("password") or "") + "\n")
    if code != 0:
        raise ValueError(out.strip() or "połączenie nie powiodło się")
    return out.strip()


def wifi_disconnect():
    code, out = run([WIFI, "disconnect"], timeout=30)
    if code != 0:
        raise ValueError(out.strip() or "rozłączenie nie powiodło się")
    return out.strip()


def power(action):
    if action not in ("poweroff", "reboot"):
        raise ValueError("nieznana akcja")
    # Z opoznieniem, zeby przegladarka zdazyla dostac odpowiedz.
    threading.Timer(1, lambda: subprocess.run(["systemctl", action])).start()


def list_results():
    try:
        files = sorted(RESULTS_DIR.iterdir(), key=lambda f: f.stat().st_mtime, reverse=True)
    except OSError:
        return []
    return [{"name": f.name, "size": f.stat().st_size, "time": f.stat().st_mtime}
            for f in files if f.is_file() and RESULT_RE.fullmatch(f.name)]


def result_path(name):
    if not RESULT_RE.fullmatch(name):
        raise ValueError("nieprawidłowa nazwa pliku")
    path = RESULTS_DIR / name
    if not path.is_file():
        raise ValueError("nie ma takiego pliku")
    return path


def results_for_report():
    """Pliki JSON z wynikami testow (np. sceny 3D): wszystkie parametry i pomiary trafiaja do raportu."""
    out = {}
    for item in list_results():
        if item["name"].endswith(".json"):
            try:
                out[item["name"]] = json.loads((RESULTS_DIR / item["name"]).read_text())
            except (OSError, ValueError) as exc:
                out[item["name"]] = {"error": str(exc)}
    return out


def full_report():
    return {
        "generated": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "summary": summary(),
        "health": health(),
        "tests": jobs_list(),
        "results": results_for_report(),
        "sections": {name: section(name) for name in SECTIONS},
    }


class Handler(BaseHTTPRequestHandler):
    server_version = f"APTester/{VERSION}"
    sys_version = ""
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def respond(self, code, body, content_type="application/json; charset=utf-8", headers=None):
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        for key, value in (headers or {}).items():
            self.send_header(key, value)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def respond_json(self, data, code=200, headers=None):
        self.respond(code, json.dumps(data, ensure_ascii=False).encode(), headers=headers)

    def authorized(self):
        # Panel na lokalnym monitorze: kto ma ten ekran, ma tez konsole root obok.
        if self.client_address[0] == "127.0.0.1":
            return True
        header = self.headers.get("Authorization", "")
        ok = False
        if header.startswith("Basic "):
            try:
                user, _, password = base64.b64decode(header[6:]).decode().partition(":")
                ok = hmac.compare_digest(user, "root") & hmac.compare_digest(password.encode(), PASSWORD.encode())
            except (ValueError, UnicodeDecodeError):
                ok = False
        if not ok:
            self.respond_json({"error": "wymagane logowanie"}, 401, {"WWW-Authenticate": 'Basic realm="APTester"'})
        return ok

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        if path == "/":
            self.respond(200, (BASE / "index.html").read_bytes(), "text/html; charset=utf-8")
            return
        if not path.startswith("/api/"):
            self.respond_json({"error": "nie znaleziono"}, 404)
            return
        if not self.authorized():
            return
        if path == "/api/summary":
            self.respond_json(summary())
        elif path == "/api/health":
            self.respond_json(health())
        elif path == "/api/live":
            self.respond_json(live())
        elif path == "/api/net/download":
            self.net_download()
        elif path == "/api/sections":
            self.respond_json([{"id": k, "label": v[0]} for k, v in SECTIONS.items()])
        elif path.startswith("/api/section/") and path.rsplit("/", 1)[1] in SECTIONS:
            self.respond(200, section(path.rsplit("/", 1)[1]).encode(), "text/plain; charset=utf-8")
        elif path == "/api/tests":
            self.respond_json({
                "tests": [{"id": k, "label": v["label"], "group": v["group"], "time": v["time"],
                           "target": v.get("target"), "peer": bool(v.get("peer")), "note": v.get("note", ""),
                           "confirm": v.get("confirm", ""), "options": test_options(v)}
                          for k, v in TESTS.items() if test_available(v)],
                "disks": list_disks(),
                "nics": list_nics(),
            })
        elif path == "/api/jobs":
            self.respond_json(jobs_list())
        elif path == "/api/results":
            self.respond_json(list_results())
        elif path.startswith("/api/results/"):
            name = path.rsplit("/", 1)[1]
            try:
                body = result_path(name).read_bytes()
            except (ValueError, OSError) as exc:
                self.respond_json({"error": str(exc)}, 404)
                return
            kind = "application/json" if name.endswith(".json") else "text/csv"
            self.respond(200, body, f"{kind}; charset=utf-8",
                         {"Content-Disposition": f'attachment; filename="{socket.gethostname()}-{name}"'})
        elif path == "/api/wifi":
            self.respond_json(wifi_status())
        elif path == "/api/wifi/scan":
            try:
                self.respond_json(wifi_scan())
            except ValueError as exc:
                self.respond_json({"error": str(exc)}, 400)
        elif path == "/api/report":
            name = f"aptester-{socket.gethostname()}-{time.strftime('%Y%m%d-%H%M%S')}.json"
            self.respond_json(full_report(), headers={"Content-Disposition": f'attachment; filename="{name}"'})
        else:
            self.respond_json({"error": "nie znaleziono"}, 404)

    def net_download(self):
        """Dane do pomiaru predkosci LAN z przegladarki, bez instalowania czegokolwiek po drugiej stronie."""
        query = parse_qs(urlsplit(self.path).query)
        try:
            size = min(int(query.get("bytes", ["0"])[0]), NET_TRANSFER_LIMIT)
        except ValueError:
            size = 0
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(size))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        chunk = bytes(1024 * 1024)
        while size > 0 and self.command != "HEAD":
            part = chunk if size >= len(chunk) else chunk[:size]
            self.wfile.write(part)
            size -= len(part)

    def net_upload(self, length):
        """Czyta dane porcjami i je porzuca: wysylka nie moze zapelnic pamieci."""
        remaining = length
        while remaining > 0:
            part = self.rfile.read(min(remaining, 1024 * 1024))
            if not part:
                break
            remaining -= len(part)
        self.respond_json({"received": length - remaining})

    def do_POST(self):
        length = int(self.headers.get("Content-Length") or 0)
        if self.path == "/api/net/upload":
            if length > NET_TRANSFER_LIMIT:
                self.close_connection = True
                self.respond_json({"error": "za dużo danych"}, 413)
            elif self.authorized():
                if self.headers.get("X-APTester") != "1":
                    self.close_connection = True
                    self.respond_json({"error": "brak nagłówka X-APTester"}, 403)
                else:
                    self.net_upload(length)
            else:
                self.close_connection = True
            return
        raw = self.rfile.read(length) if length else b"{}"
        if not self.authorized():
            return
        # Obca strona nie ustawi tego naglowka bez zgody CORS, co blokuje ataki CSRF.
        if self.headers.get("X-APTester") != "1":
            self.respond_json({"error": "brak nagłówka X-APTester"}, 403)
            return
        try:
            data = json.loads(raw or b"{}")
            if self.path == "/api/jobs":
                self.respond_json({"id": start_job(data.get("test"), data.get("device"), data.get("peer"),
                                                   data.get("options"))}, 201)
            elif re.fullmatch(r"/api/jobs/[0-9a-f]+/stop", self.path):
                stop_job(self.path.split("/")[3])
                self.respond_json({"ok": True})
            elif self.path == "/api/wifi/connect":
                self.respond_json({"message": wifi_connect(data)})
            elif self.path == "/api/wifi/disconnect":
                self.respond_json({"message": wifi_disconnect()})
            elif self.path == "/api/power":
                power(data.get("action"))
                self.respond_json({"ok": True})
            elif self.path == "/api/console":
                # Tylko z lokalnego monitora: zdalnie zabraloby komus ekran.
                if self.client_address[0] != "127.0.0.1":
                    self.respond_json({"error": "dostępne tylko na lokalnym monitorze"}, 403)
                    return
                run(["chvt", "1"])
                self.respond_json({"ok": True})
            else:
                self.respond_json({"error": "nie znaleziono"}, 404)
        except ValueError as exc:
            self.respond_json({"error": str(exc)}, 400)


class Server(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


if __name__ == "__main__":
    Server(("0.0.0.0", PORT), Handler).serve_forever()
