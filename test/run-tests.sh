#!/bin/bash
# Uruchamia ISO jako pendrive USB w QEMU BEZ karty graficznej, w wirtualnym LAN-ie,
# i sprawdza to, co zobaczy uzytkownik: skanery sieci, panel, SSH, netconsole.
#   tryby: bios | uefi | secureboot
#          gpu    = BIOS + karta graficzna (ladowanie sterownika na zadanie)
#          direct = BIOS + kabel wprost, bez serwera DHCP
#          gui    = BIOS + karta graficzna + pozycja menu "pelna grafika"
#   ISO=/iso/plik.iso PASSWORD=aptester ARCH=amd64|i386
#   ARCH=i386: wersja archeo na 32-bitowym procesorze (Pentium III, w trybach z grafika Atom N270),
#   start z CD-ROM IDE, dysk IDE, karty dzwiekowe ISA (Sound Blaster 16), AC97 i HD Audio.
set -uo pipefail

MODE=${1:-bios}
ISO=${ISO:?podaj sciezke do ISO}
PASSWORD=${PASSWORD:-aptester}
ARCH=${ARCH:-amd64}
BRIDGE_IP=10.77.0.1
GUEST_MAC=52:54:00:a1:b2:c3
EXPECT_NAME=APTESTER-A1B2C3
LOG=/out/test-$MODE
[[ $ARCH == i386 ]] && LOG=/out/test-archeo-$MODE
# QEMU_CPU: inny model procesora niz domyslny (np. pentium3,-pae); logi dostaja przyrostek z nazwa modelu.
QEMU_CPU=${QEMU_CPU:-}
[[ -n $QEMU_CPU ]] && LOG=$LOG-cpu-${QEMU_CPU//[^a-zA-Z0-9]/_}
# QEMU_VGA: inna karta graficzna niz domyslna dla trybu (np. cirrus, virtio); logi z przyrostkiem -vga-...
QEMU_VGA=${QEMU_VGA:-}
[[ -n $QEMU_VGA ]] && LOG=$LOG-vga-$QEMU_VGA
mkdir -p /out
: > "$LOG-serial.log"
failures=0

pass() { echo "PASS  $*"; }
fail() { echo "FAIL  $*"; failures=$((failures + 1)); }
check() {
  local label=$1; shift
  if "$@" >/dev/null 2>&1; then pass "$label"; else fail "$label"; fi
}

ip link add br0 type bridge
if [[ $MODE == direct ]]; then
  ip addr add 169.254.1.1/16 dev br0
else
  ip addr add "$BRIDGE_IP/24" dev br0
fi
ip link set br0 up
ip tuntap add tap0 mode tap
ip link set tap0 master br0
ip link set tap0 up

if [[ $MODE != direct ]]; then
  dnsmasq --interface=br0 --bind-interfaces --dhcp-range=10.77.0.100,10.77.0.150,1h \
    --log-dhcp --log-facility="$LOG-dnsmasq.log" --dhcp-leasefile=/tmp/leases --port=0
fi

qemu-img create -q -f raw /tmp/disk.img 256M

ACCEL=tcg
[[ -e /dev/kvm ]] && ACCEL=kvm
FIRMWARE=()
MACHINE=q35
case $MODE in
  uefi)
    cp /usr/share/OVMF/OVMF_VARS_4M.fd /tmp/vars.fd
    FIRMWARE=(-drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd
              -drive if=pflash,format=raw,file=/tmp/vars.fd)
    ;;
  secureboot)
    cp /usr/share/OVMF/OVMF_VARS_4M.ms.fd /tmp/vars.fd
    MACHINE=q35,smm=on
    FIRMWARE=(-global driver=cfi.pflash01,property=secure,value=on
              -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.secboot.fd
              -drive if=pflash,format=raw,file=/tmp/vars.fd)
    ;;
esac

VGA=none
[[ $MODE == gpu || $MODE == gui ]] && VGA=std

# Dzwiek: HD Audio z wejsciem i wyjsciem oraz PC speaker. Dzwiek nigdzie nie wychodzi (audiodev none),
# a wejscie daje cisze. Jakosc w petli sprawdza wirtualna karta snd-aloop w systemie goscia.
AUDIO=(-audiodev none,id=snd0 -device intel-hda -device hda-duplex,audiodev=snd0)
if [[ $ARCH == i386 ]]; then
  # Komputer klasy Pentium III: chipset i440FX, CD-ROM i dysk IDE, USB 1.1, karta sieciowa RTL8139,
  # Sound Blaster 16 na ISA (bez PnP, 0x220 IRQ 5 DMA 1) i AC97. Z grafika: Atom N270 (SSE3, bez 64 bitow).
  QEMU_BIN=qemu-system-i386
  CPU=pentium3
  [[ $MODE == gpu || $MODE == gui ]] && CPU=n270
  MEM=1536
  [[ $MACHINE == q35 ]] && MACHINE=pc
  [[ $MODE == uefi ]] && { MACHINE=q35; FIRMWARE=(-drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF32_CODE_4M.secboot.fd
                                                  -drive if=pflash,format=raw,file=/tmp/vars.fd); cp /usr/share/OVMF/OVMF32_VARS_4M.fd /tmp/vars.fd; }
  [[ $MODE == gpu ]] && VGA=cirrus
  MACHINE="$MACHINE,pcspk-audiodev=snd0"
  AUDIO+=(-device AC97,audiodev=snd0)
  [[ $MODE != uefi ]] && AUDIO+=(-device sb16,audiodev=snd0)
  BOOT=(-drive if=ide,index=2,media=cdrom,file="$ISO",format=raw,readonly=on -boot order=d)
  [[ $MODE == uefi ]] && BOOT=(-drive if=none,id=cd,file="$ISO",format=raw,readonly=on -device ide-cd,drive=cd,bus=ide.0,bootindex=1)
  USB=(-device piix3-usb-uhci -device usb-serial,chardev=usbcom)
  [[ $MODE == uefi ]] && USB=(-device qemu-xhci -device usb-serial,chardev=usbcom)
  DISKDEV=(-drive if=ide,index=0,file=/tmp/disk.img,format=raw)
  [[ $MODE == uefi ]] && DISKDEV=(-drive if=none,id=hd,file=/tmp/disk.img,format=raw -device ide-hd,drive=hd,bus=ide.1)
  NIC=rtl8139
  DISK=sda
  # Pentium III nie ma SSE2: grupy dostepne na kazdym z emulowanych procesorow 32-bitowych.
  ISA_GROUP=SSE ISA_FLAG=sse ISA_ILL=MMX
  VULKAN_TOOLS=""
  SEVENZIP=7zz GUEST_SUFFIX=-i386  # Debian 12: 7-Zip jako 7zz; hostapd do testu Wi-Fi z Debiana 12 i386
else
  QEMU_BIN=qemu-system-x86_64
  CPU=max
  MEM=3072
  MACHINE="$MACHINE,pcspk-audiodev=snd0"
  BOOT=(-drive if=none,id=usb,file="$ISO",format=raw,readonly=on -device usb-storage,drive=usb,bootindex=1)
  USB=(-device qemu-xhci -device usb-serial,chardev=usbcom)
  DISKDEV=(-drive if=none,id=nvm,file=/tmp/disk.img,format=raw -device nvme,drive=nvm,serial=APT0001)
  NIC=e1000
  DISK=nvme0n1
  ISA_GROUP="AVX2 (arytmetyka)" ISA_FLAG=avx2 ISA_ILL=SSE3
  VULKAN_TOOLS=memtest_vulkan
  SEVENZIP=7z GUEST_SUFFIX=""
fi

[[ -n $QEMU_CPU ]] && CPU=$QEMU_CPU
[[ -n $QEMU_VGA ]] && VGA=$QEMU_VGA
echo "Start QEMU: wersja=$ARCH, tryb=$MODE, akceleracja=$ACCEL, -cpu $CPU, -vga $VGA"
$QEMU_BIN -machine "$MACHINE,accel=$ACCEL" -cpu "$CPU" -m "$MEM" -smp 2 -vga "$VGA" -display none \
  "${FIRMWARE[@]}" \
  -chardev "socket,id=com1,path=/tmp/com1,server=on,wait=off,logfile=$LOG-serial.log" -serial chardev:com1 \
  -monitor unix:/tmp/monitor,server,nowait \
  -chardev socket,id=usbcom,path=/tmp/usbcom,server=on,wait=off \
  "${USB[@]}" "${BOOT[@]}" "${DISKDEV[@]}" "${AUDIO[@]}" \
  -netdev tap,id=net0,ifname=tap0,script=no,downscript=no -device $NIC,netdev=net0,mac=$GUEST_MAC &
QEMU=$!
trap 'kill $QEMU 2>/dev/null' EXIT

monitor() {
  python3 -I -c '
import socket, sys, time
s = socket.socket(socket.AF_UNIX)
s.connect("/tmp/monitor")
time.sleep(0.5)
for command in sys.argv[1:]:
    s.sendall(command.encode() + b"\n")
    time.sleep(0.5)
time.sleep(2)
' "$@"
}

if [[ $MODE == gui ]]; then
  echo "Czekam na menu GRUB..."
  for _ in $(seq 1 300); do
    grep -aq 'will be executed automatically' "$LOG-serial.log" && break
    sleep 1
  done
  monitor "sendkey down" "sendkey ret"
fi

if [[ $MODE == direct ]]; then
  echo "Czekam na ogloszenie mDNS z adresu 169.254.x.x..."
  GUEST=$(timeout 900 tcpdump -i br0 -n -l -c 1 'udp port 5353 and src net 169.254.0.0/16' 2>/dev/null \
    | sed -nE 's/.* IP (169\.254\.[0-9]+\.[0-9]+)\.5353 .*/\1/p')
  [[ -n $GUEST && $GUEST != 169.254.1.1 ]] && pass "bez DHCP: adres link-local $GUEST" || { fail "bez DHCP: brak adresu"; exit 1; }
  for _ in $(seq 1 120); do
    curl -fs -m 3 "http://$GUEST/" >/dev/null && break
    sleep 2
  done
  home=$(curl -fs -m 10 "http://$GUEST/")
  grep -q '<title>APTester' <<< "$home" && pass "bez DHCP: panel odpowiada" || fail "bez DHCP: panel"
  sleep 20
  dig +short +time=3 +tries=2 -p 5353 @"$GUEST" aptester.local A | grep -q "$GUEST" && pass "bez DHCP: aptester.local" || fail "bez DHCP: aptester.local"
  nmblookup -A "$GUEST" 2>/dev/null | grep -q "$EXPECT_NAME" && pass "bez DHCP: NetBIOS $EXPECT_NAME" || fail "bez DHCP: NetBIOS"
  ((failures)) && { echo "WYNIK ($MODE): $failures niezaliczonych"; exit 1; }
  echo "WYNIK ($MODE): wszystko zaliczone"
  exit 0
fi

echo "Czekam na DHCP..."
GUEST=""
for _ in $(seq 1 ${BOOT_TIMEOUT:-300}); do
  GUEST=$(awk '{print $3}' /tmp/leases 2>/dev/null | head -1)
  [[ -n $GUEST ]] && break
  kill -0 $QEMU 2>/dev/null || break
  sleep 2
done
if [[ -z $GUEST ]]; then
  fail "system dostal adres z DHCP"
  tail -n 40 "$LOG-serial.log"
  exit 1
fi
pass "system dostal adres z DHCP: $GUEST"

for _ in $(seq 1 120); do
  curl -fs -m 3 "http://$GUEST/" >/dev/null && break
  sleep 2
done
sleep 20  # mDNS i NetBIOS wstaja chwile po panelu

ssh_guest() {
  sshpass -p "$PASSWORD" ssh -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR \
    -o ConnectTimeout=10 "root@$GUEST" "$@"
}
auth=(-fs -m 90 -u "root:$PASSWORD")
# SSH wstaje po panelu; w emulacji bez KVM nawet kilka minut pozniej.
for _ in $(seq 1 100); do ssh_guest true 2>/dev/null && break; sleep 3; done
# System, ktory nie odpowiada przez SSH, dalej dalby same puste wyniki: zapis stanu goscia i koniec.
if ! ssh_guest true 2>/dev/null; then
  fail "system odpowiada przez SSH"
  monitor "screendump $LOG-hang-monitor.ppm"
  python3 -I -c '
import socket, time
s = socket.socket(socket.AF_UNIX)
s.connect("/tmp/monitor")
s.settimeout(3)
out = b""
for c in (b"info status", b"info registers -a", b"info cpus"):
    s.sendall(c + b"\n")
    time.sleep(2)
    try:
        while True:
            d = s.recv(65536)
            if not d: break
            out += d
    except socket.timeout:
        pass
print(out.decode(errors="replace"))
' > "$LOG-hang-qemu.txt" 2>&1
  # SysRq z klawiatury: stan procesorow, zablokowane i wszystkie zadania w konsoli jadra (tez na porcie szeregowym).
  monitor "sendkey alt-sysrq-l" "sendkey alt-sysrq-w" "sendkey alt-sysrq-t"
  sleep 20
  tail -n 300 "$LOG-serial.log" > "$LOG-hang-serial.txt"
  echo "WYNIK ($MODE): system przestal odpowiadac - stan w $LOG-hang-*.txt"
  exit 1
fi

# DIAG=1 (test.ps1 -Diag plik.sh): zamiast testow wykonuje skrypt diagnostyczny w systemie goscia.
if [[ ${DIAG:-} == 1 ]]; then
  [[ $MODE == gui ]] && sleep 120  # grafika startuje po panelu
  tr -d '
' < /diag.sh | ssh_guest 'bash -s' > "$LOG-diag.txt" 2>&1
  monitor "screendump $LOG-diag-monitor.ppm"
  echo "Diagnostyka zapisana: $LOG-diag.txt"
  exit 0
fi

echo; echo "--- Wykrywalnosc w skanerach ---"
grep -q "$EXPECT_NAME" /tmp/leases && pass "DHCP: serwer zna nazwe $EXPECT_NAME" || fail "DHCP: brak nazwy w dzierzawie"
nmap_ping=$(nmap -sn -oG - --dns-servers "$BRIDGE_IP" "$GUEST" 2>&1)
echo "$nmap_ping" | grep -q 'Status: Up' && pass "nmap -sn: host odpowiada" || fail "nmap -sn"
nmap_svc=$(nmap -Pn -sU -sT -p U:137,5353,T:22,80,7681,5201 --script http-title,nbstat "$GUEST" 2>&1)
echo "$nmap_svc" | tee "$LOG-nmap.txt" | grep -E 'open |http-title|NetBIOS name|Nmap scan'
echo "$nmap_svc" | grep -q 'APTester' && pass "nmap http-title: APTester" || fail "nmap http-title"
echo "$nmap_svc" | grep -q "NetBIOS name: $EXPECT_NAME" && pass "nmap nbstat: NetBIOS $EXPECT_NAME" || fail "nmap nbstat"
nmblookup -A "$GUEST" 2>/dev/null | grep -q "$EXPECT_NAME" && pass "nmblookup: $EXPECT_NAME" || fail "nmblookup"
dig +short +time=3 +tries=2 -p 5353 @"$GUEST" aptester.local A | grep -q "$GUEST" && pass "mDNS: aptester.local -> $GUEST" || fail "mDNS aptester.local"
dig +short +time=3 +tries=2 -p 5353 @"$GUEST" _http._tcp.local PTR | grep -qi aptester && pass "mDNS: usluga _http._tcp" || fail "mDNS _http._tcp"

python3 -I "$(dirname "$0")/wsd-probe.py" "$BRIDGE_IP" > "$LOG-wsd.txt" 2>&1 && grep -q ProbeMatch "$LOG-wsd.txt" \
  && pass "WS-Discovery: odpowiedz na zapytanie" || fail "WS-Discovery"

echo; echo "--- Uslugi ---"
failed_units=$(ssh_guest 'systemctl --failed --no-legend')
[[ -z $failed_units ]] && pass "zadna usluga nie zawiodla" || fail "nieudane uslugi: $failed_units"
for unit in wsdd2 nmbd avahi-daemon ssh aptester-panel aptester-ttyd aptester-ttyd-local aptester-iperf aptester-netconsole aptester-dashboard aptester-serial rasdaemon; do
  # Pod emulacja TCG usluga moze jeszcze startowac (activating) - czekamy do 120 s.
  for _ in $(seq 24); do
    state=$(ssh_guest "systemctl is-active $unit")
    [[ $state == activating || $state == reloading ]] || break
    sleep 5
  done
  [[ $state == active ]] || {
    fail "usluga $unit nie dziala (stan: $state)"
    ssh_guest "systemctl status --no-pager -l $unit; journalctl -b -u $unit --no-pager" > "$LOG-unit-$unit.txt" 2>&1
  }
done
pass "uslugi sprawdzone"

echo; echo "--- Konsola na monitorze ---"
ssh_guest 'command -v chvt && command -v setterm && command -v tmux' >/dev/null && pass "narzedzia konsoli obecne" || fail "brak narzedzi konsoli"
ssh_guest 'echo "aptester-probe-jadra" > /dev/kmsg; sleep 2; grep -aq aptester-probe-jadra /dev/vcs12' && pass "komunikaty jadra trafiaja na tty12" || fail "komunikaty jadra nie trafiaja na tty12"
ssh_guest '! grep -aq aptester-probe-jadra /dev/vcs1' && pass "komunikaty jadra nie zasmiecaja konsoli tty1" || fail "komunikaty jadra na konsoli tty1"
ssh_guest 'tmux send-keys -t konsola "echo konsola-dziala > /tmp/konsola-test" Enter; sleep 2; grep -q konsola-dziala /tmp/konsola-test' \
  && pass "polecenie wpisane w konsoli tty1 wykonane" || fail "konsola tty1"
code=$(curl -s -m 5 -o /dev/null -w '%{http_code}' "http://$GUEST:7682/")
[[ $code == 000 ]] && pass "terminal lokalny niedostepny z sieci" || fail "terminal lokalny z sieci zwrocil $code"
code=$(ssh_guest "curl -s -m 5 -o /dev/null -w '%{http_code}' http://127.0.0.1:7682/")
[[ $code == 200 ]] && pass "terminal lokalny dziala na tym komputerze" || fail "terminal lokalny zwrocil $code"
code=$(ssh_guest "curl -s -m 5 -o /dev/null -w '%{http_code}' http://127.0.0.1/api/summary")
[[ $code == 200 ]] && pass "panel lokalny bez hasla" || fail "panel lokalny zwrocil $code"

if [[ $MODE == gui ]]; then
  echo; echo "--- Pelna grafika ---"
  ssh_guest 'grep -q aptester.gui /proc/cmdline' && pass "wybrano pozycje pelnej grafiki" || fail "pozycja pelnej grafiki"
  ssh_guest '! grep -q modprobe.blacklist /proc/cmdline' && pass "sterowniki GPU bez blokady" || fail "sterowniki GPU zablokowane"
  # Przegladarka jako proces potomny cage albo xinit (zapasowa grafika X11 w archeo na kartach bez PRIME import).
  # Sam wiersz polecen cage/xinit tez zawiera jej nazwe i adres, dlatego sprawdzany jest proces potomny.
  browser_running='c=$(pgrep -d, -x "cage|xinit") && ps -o comm= --ppid "$c" | grep -qE "^(chromium|firefox-esr)$"'
  for _ in $(seq 1 80); do
    ssh_guest "$browser_running" && break
    sleep 3
  done
  if ssh_guest 'pgrep -x cage >/dev/null'; then GUI_BACKEND=wayland; pass "grafika: kompozytor cage (Wayland)"
  elif ssh_guest 'pgrep -u kiosk -x Xorg >/dev/null'; then GUI_BACKEND=x11; pass "grafika: zapasowy Xorg (X11)"
  else GUI_BACKEND=none; fail "grafika: ani cage, ani Xorg"; fi
  ssh_guest "$browser_running" && pass "przegladarka dziala" || fail "przegladarka"
  [[ $(ssh_guest 'cat /sys/class/tty/tty0/active') == tty7 ]] && pass "monitor pokazuje interfejs (tty7)" || fail "monitor nie pokazuje interfejsu"
  # Tez wszystko od uzytkownika kiosk: komunikaty procesu, ktory szybko sie zakonczyl, nie zawsze sa przypisane do uslugi.
  ssh_guest 'journalctl -b --no-pager _SYSTEMD_UNIT=aptester-gui.service + _UID=$(id -u kiosk) 2>&1 | tail -n 80' > "$LOG-gui-journal.txt"
  sleep 60  # programowe renderowanie w QEMU bez KVM jest wolne
  monitor "screendump $LOG-monitor.ppm"
  # Panel ma jasne tlo; konsola tekstowa jest prawie cala czarna.
  python3 -I -c '
import sys
d = open(sys.argv[1], "rb").read().split(b"\n", 3)[3]
px = range(0, len(d) - 2, 3 * 97)
sys.exit(0 if sum(d[i] + d[i + 1] + d[i + 2] > 600 for i in px) > len(px) // 2 else 1)
' "$LOG-monitor.ppm" && pass "monitor pokazuje panel (zrzut ekranu)" || fail "monitor nie pokazuje panelu (zrzut ekranu)"
  code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' -u "root:$PASSWORD" -H 'X-APTester: 1' -d '{}' "http://$GUEST/api/console")
  [[ $code == 403 ]] && pass "przelaczanie ekranu zablokowane z sieci" || fail "przelaczanie ekranu z sieci zwrocilo $code"
  ssh_guest "curl -fs -m 10 -H 'X-APTester: 1' -d '{}' http://127.0.0.1/api/console" >/dev/null
  sleep 3
  [[ $(ssh_guest 'cat /sys/class/tty/tty0/active') == tty1 ]] && pass "przycisk przelacza na konsole" || fail "przycisk przelaczania na konsole"
  monitor "screendump $LOG-tty1.ppm"
  ssh_guest 'chvt 7'
  sleep 3
  [[ $(ssh_guest 'cat /sys/class/tty/tty0/active') == tty7 ]] && pass "chvt 7 wraca do panelu" || fail "powrot do panelu"
  # Zakladka Terminal, tak jak widzi ja przegladarka na monitorze.
  if [[ $ARCH == i386 ]]; then
    ssh_guest 'timeout 180 firefox-esr --headless --no-remote --profile "$(mktemp -d)" --window-size=1200,700 --screenshot /tmp/terminal.png "http://127.0.0.1/#terminal" >/dev/null 2>&1'
  else
    ssh_guest 'timeout 120 chromium --headless --no-sandbox --disable-gpu --hide-scrollbars --window-size=1200,700 --virtual-time-budget=20000 --screenshot=/tmp/terminal.png "http://127.0.0.1/#terminal" >/dev/null 2>&1'
  fi
  sshpass -p "$PASSWORD" scp -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR "root@$GUEST:/tmp/terminal.png" $LOG-terminal.png \
    && pass "zrzut zakladki Terminal" || fail "zrzut zakladki Terminal"
fi

if [[ $MODE == gpu ]]; then
  # Konsola trybu bezpiecznego: komunikat jadra nie moze pojawic sie miedzy poleceniami.
  sleep 25
  ssh_guest 'echo "aptester-probe-jadra" > /dev/kmsg'
  sleep 3
  monitor "sendkey e" "sendkey c" "sendkey h" "sendkey o" "sendkey spc" "sendkey k" "sendkey o" "sendkey n" "sendkey s" "sendkey o" "sendkey l" "sendkey a" "sendkey ret"
  sleep 3
  monitor "screendump $LOG-tty1.ppm"
  monitor "sendkey ctrl-alt-f2"
  sleep 3
  [[ $(ssh_guest 'cat /sys/class/tty/tty0/active') == tty2 ]] && pass "Ctrl+Alt+F2 otwiera druga konsole" || fail "Ctrl+Alt+F2"
  monitor "sendkey ctrl-alt-f1"
  sleep 3
  [[ $(ssh_guest 'cat /sys/class/tty/tty0/active') == tty1 ]] && pass "Ctrl+Alt+F1 wraca do pierwszej konsoli" || fail "Ctrl+Alt+F1"
fi

if [[ $MODE == bios ]]; then
  echo; echo "--- Port COM ---"
  python3 -I "$(dirname "$0")/serial-check.py" /tmp/com1 > "$LOG-com1.txt" 2>&1 && pass "COM1: polecenie wykonane" || fail "COM1"
  # QEMU podlacza konwerter przy polaczeniu z gniazdem i odlacza po rozlaczeniu, jak wyjecie z USB.
  # Sprawdza to wiec tez podlaczenie w trakcie pracy systemu.
  python3 -I "$(dirname "$0")/serial-check.py" /tmp/usbcom > "$LOG-usbcom.txt" 2>&1 && pass "konwerter USB: polecenie wykonane" || fail "konwerter USB"
  grep -aq 'now attached to ttyUSB0' "$LOG-serial.log" && pass "konwerter USB: wykryty jako ttyUSB0" || fail "konwerter USB: ttyUSB0"

  echo; echo "--- Wi-Fi (symulowane karty radiowe) ---"
  sshpass -p "$PASSWORD" scp -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR /opt/guest$GUEST_SUFFIX/hostapd_*.deb "root@$GUEST:/tmp/hostapd.deb"
  ssh_guest 'dpkg -i --force-depends /tmp/hostapd.deb >/dev/null 2>&1; modprobe mac80211_hwsim radios=2; sleep 3
    printf "[Match]\nName=wlan1\n[Network]\nAddress=10.88.0.1/24\nDHCPServer=yes\n" > /etc/systemd/network/05-test-ap.network
    printf "interface=wlan1\nssid=Siec Testowa\nhw_mode=g\nchannel=1\nwpa=2\nwpa_passphrase=haslo12345\nwpa_key_mgmt=WPA-PSK\nrsn_pairwise=CCMP\n" > /tmp/hostapd.conf
    networkctl reload; hostapd -B /tmp/hostapd.conf >/tmp/hostapd.log 2>&1; sleep 5; networkctl reconfigure wlan1; sleep 3'
  wifi_post() { curl -s -m 100 -u "root:$PASSWORD" -H 'X-APTester: 1' -w '\n%{http_code}' -d "$2" "http://$GUEST$1"; }
  curl "${auth[@]}" "http://$GUEST/api/wifi" | jq -e '.interface == "wlan0"' >/dev/null && pass "panel: karta Wi-Fi wykryta" || fail "panel: karta Wi-Fi"
  # hostapd pod wolna emulacja (archeo) moze jeszcze nie nadawac - do 3 prob co 5 s.
  for try in 1 2 3; do
    scan=$(curl "${auth[@]}" "http://$GUEST/api/wifi/scan")
    jq -e 'any(.[]; .ssid == "Siec Testowa" and .secured)' >/dev/null 2>&1 <<< "$scan" && break
    sleep 5
  done
  if jq -e 'any(.[]; .ssid == "Siec Testowa" and .secured)' >/dev/null 2>&1 <<< "$scan"; then
    pass "panel: skanowanie sieci$([[ $try -gt 1 ]] && echo " (proba $try)")"
  else
    fail "panel: skanowanie sieci: ${scan:0:300}"
    ssh_guest 'tail -20 /tmp/hostapd.log; iw dev' | sed 's/^/      /'
  fi
  wifi_post /api/wifi/connect '{"ssid":"Siec Testowa","password":"zle-haslo-123"}' | tail -1 | grep -q 400 && pass "zle haslo zgloszone jako blad" || fail "zle haslo"
  result=$(wifi_post /api/wifi/connect '{"ssid":"Siec Testowa","password":"haslo12345"}'); echo "      $result" | head -1
  [[ $(tail -1 <<< "$result") == 200 ]] && pass "polaczenie z DHCP" || fail "polaczenie z DHCP: $result"
  ssh_guest 'ip -4 -o addr show dev wlan0' | grep -q '10\.88\.0\.' && pass "adres DHCP na Wi-Fi" || fail "adres DHCP na Wi-Fi"
  result=$(wifi_post /api/wifi/connect '{"ssid":"Siec Testowa","password":"haslo12345","ip":"10.88.0.77/24","gateway":"10.88.0.1","dns":"10.88.0.1"}')
  [[ $(tail -1 <<< "$result") == 200 ]] && ssh_guest 'ip -4 -o addr show dev wlan0' | grep -q '10\.88\.0\.77/24' && pass "polaczenie ze stalym IP" || fail "stale IP: $result"
  wifi_post /api/wifi/disconnect '{}' | tail -1 | grep -q 200 && pass "rozlaczenie" || fail "rozlaczenie"
  [[ -z $(ssh_guest 'ip -4 -o addr show dev wlan0 scope global') ]] && pass "po rozlaczeniu brak adresu" || fail "adres po rozlaczeniu"
  result=$(ssh_guest "echo haslo12345 | wifi connect 'Siec Testowa'")
  grep -q 'Połączono' <<< "$result" && pass "polecenie wifi connect w konsoli" || fail "wifi connect: $result"
  ssh_guest 'wifi disconnect >/dev/null; ! wifi connect "Siec Testowa" --ip zly-adres </dev/null' 2>/dev/null && pass "bledny adres odrzucony" || fail "bledny adres"
fi

echo; echo "--- Dostep ---"
home=$(curl -fs -m 10 "http://$GUEST/")
grep -q '<title>APTester' <<< "$home" && pass "panel: strona glowna publiczna" || fail "panel: strona glowna"
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' "http://$GUEST/api/summary")
[[ $code == 401 ]] && pass "panel: API bez hasla odrzucone (401)" || fail "panel: API bez hasla zwrocilo $code"
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' -u root:zle "http://$GUEST/api/summary")
[[ $code == 401 ]] && pass "panel: zle haslo odrzucone (401)" || fail "panel: zle haslo zwrocilo $code"
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' -u "root:$PASSWORD" -X POST -d '{"test":"cpu"}' "http://$GUEST/api/jobs")
[[ $code == 403 ]] && pass "panel: POST bez naglowka zablokowany (403)" || fail "panel: POST bez naglowka zwrocil $code"
[[ $(ssh_guest hostname) == "$EXPECT_NAME" ]] && pass "SSH: logowanie i nazwa hosta" || fail "SSH"
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' -u "root:$PASSWORD" "http://$GUEST:7681/")
[[ $code == 200 ]] && pass "terminal WWW: odpowiada" || fail "terminal WWW zwrocil $code"
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' "http://$GUEST:7681/")
[[ $code == 401 ]] && pass "terminal WWW: bez hasla odrzucony" || fail "terminal WWW bez hasla zwrocil $code"

echo; echo "--- Diagnostyka ---"
curl "${auth[@]}" "http://$GUEST/api/health" > "$LOG-health.json" && pass "panel: stan podzespolow" || fail "panel: stan podzespolow"
jq -r '.[] | "      \(.status)\t\(.component)\t\(.detail)"' "$LOG-health.json"
jq -e --arg d "Dysk $DISK" 'any(.[]; .component == $d)' "$LOG-health.json" >/dev/null && pass "wykryto dysk $DISK" || fail "wykryto dysk $DISK"
curl "${auth[@]}" -m 300 "http://$GUEST/api/report" > "$LOG-report.json" && jq -e '.sections.pci | length > 0' "$LOG-report.json" >/dev/null \
  && pass "panel: pelny raport" || fail "panel: pelny raport"
for tool in lspci lsusb dmidecode lshw hwinfo inxi smartctl nvme hdparm sensors stress-ng memtester fio badblocks ethtool iperf3 glmark2-es2-drm glxinfo vulkaninfo ras-mc-ctl aptester-isa aptester-ramtest aptester-ram-test aptester-cpu-test aptester-disk-test aptester-net-test aptester-bench aptester-audio aptester-audio-test aptester-gfx2d aptester-gpu3d aptester-system-check ntfs-3g wimlib-imagex fsck.fat efibootmgr unsquashfs speaker-test amixer $VULKAN_TOOLS sysbench $SEVENZIP mbw; do
  ssh_guest "command -v $tool" >/dev/null || fail "brak narzedzia $tool"
done
pass "narzedzia diagnostyczne sprawdzone"

run_job() {  # test, urzadzenie, limit sekund [, ustawienia JSON [, nazwa logu]]
  local body id status
  body=$(jq -nc --arg t "$1" --arg d "$2" --argjson o "${4:-{\}}" '{test:$t, device:(if $d == "" then null else $d end), options:$o}')
  id=$(curl "${auth[@]}" -H 'X-APTester: 1' -d "$body" "http://$GUEST/api/jobs" | jq -r .id)
  for _ in $(seq 1 $(($3 / 3))); do
    status=$(curl "${auth[@]}" "http://$GUEST/api/jobs" | jq -r --arg i "$id" '.[] | select(.id == $i) | .status')
    [[ $status != running ]] && break
    sleep 3
  done
  curl "${auth[@]}" "http://$GUEST/api/jobs" | jq -r --arg i "$id" '.[] | select(.id == $i) | .output' > "$LOG-job-${5:-$1}.txt"
  echo "$status"
}
[[ $(run_job cpu "" 720) == passed ]] && pass "test CPU" || fail "test CPU"
[[ $(run_job disk_read "$DISK" 120) == passed ]] && pass "test odczytu dysku" || fail "test odczytu dysku"
[[ $(run_job disk_surface "$DISK" 120) == passed ]] && pass "skan powierzchni dysku" || fail "skan powierzchni dysku"
[[ $(run_job disk_load "$DISK" 240) == passed ]] && pass "obciazenie dysku" || fail "obciazenie dysku"
[[ $ARCH == amd64 ]] && { jq -e 'any(.[]; (.component | startswith("Dysk nvme")) and (.detail | test("zużycie")))' "$LOG-health.json" >/dev/null && pass "stan: zuzycie dysku NVMe" || fail "stan: zuzycie dysku NVMe"; }

echo; echo "--- Kontrola i naprawa systemu na dysku ---"
# Dysk testowy dostaje GPT z partycja EFI (FAT32) i NTFS; potem niszczymy glowny GPT i sektor rozruchowy NTFS.
PART=$DISK; [[ $DISK == nvme* ]] && PART=${DISK}p
ssh_guest "wipefs -a -q /dev/$DISK && printf 'label: gpt
size=100M, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B
type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7
' | sfdisk -q /dev/$DISK   && udevadm settle && mkfs.fat -F32 -s 1 -n SYSTEM /dev/${PART}1 >/dev/null && mkntfs -Q -L Windows /dev/${PART}2 >/dev/null"   && pass "system: przygotowany dysk z ESP i NTFS" || fail "system: przygotowanie dysku"
curl "${auth[@]}" "http://$GUEST/api/tests" | jq -e '[.tests[] | select(.group == "system") | .id] | index("sys_scan") and index("sys_repair") and index("sys_media")' >/dev/null   && pass "panel: grupa System" || fail "panel: grupa System"
[[ $(run_job sys_scan "$DISK" 300 '{}' sys_scan-ok) == passed ]] && pass "system: kontrola zdrowego dysku" || fail "system: kontrola zdrowego dysku"
grep -q "sektor rozruchowy NTFS i jego kopia poprawne" "$LOG-job-sys_scan-ok.txt" && grep -q "sektor rozruchowy FAT32 i jego kopia poprawne" "$LOG-job-sys_scan-ok.txt"   && pass "system: sektory rozruchowe NTFS i FAT32 sprawdzone" || fail "system: sektory rozruchowe"
# Najpierw sektor NTFS (przez partycje), potem GPT: po zapisie do dysku udev odczytuje tablice na nowo i partycje
# znikaja, a dd do nieistniejacego /dev/...2 utworzyloby zwykly plik. Dalej sektor NTFS czytamy przez dysk.
NTFS_START=$(ssh_guest "cat /sys/class/block/${PART}2/start")
ssh_guest "[ -b /dev/${PART}2 ] && dd if=/dev/zero of=/dev/${PART}2 bs=512 count=1 conv=notrunc,fsync 2>/dev/null && dd if=/dev/zero of=/dev/$DISK bs=512 seek=1 count=1 conv=notrunc,fsync 2>/dev/null; sync; udevadm settle"
ntfs_sector0() { ssh_guest "dd if=/dev/$DISK bs=512 skip=$NTFS_START count=1 iflag=direct 2>/dev/null | tr -d '\0' | wc -c"; }
[[ $(run_job sys_scan "$DISK" 300 '{}' sys_scan-bad) == failed ]] && grep -q "główny nagłówek uszkodzony" "$LOG-job-sys_scan-bad.txt"   && grep -q "sektor rozruchowy NTFS uszkodzony" "$LOG-job-sys_scan-bad.txt" && pass "system: uszkodzony GPT i sektor NTFS wykryte" || fail "system: wykrycie uszkodzen"
run_job sys_repair "$DISK" 300 '{"mode":"plan","media":"none"}' sys_repair-plan >/dev/null
[[ $(ntfs_sector0) == 0 ]] && grep -q "Plan naprawy" "$LOG-job-sys_repair-plan.txt"   && pass "system: plan naprawy bez zapisu" || fail "system: plan naprawy"
[[ $(run_job sys_repair "$DISK" 600 '{"mode":"auto","media":"none"}' sys_repair-auto) == passed ]] && pass "system: naprawa automatyczna" || fail "system: naprawa automatyczna"
ssh_guest "sgdisk -v /dev/$DISK | grep -q 'No problems found' && ntfsfix -n /dev/${PART}2 >/dev/null" && pass "system: GPT i NTFS poprawne po naprawie" || fail "system: stan po naprawie"
[[ $(run_job sys_media "" 120) == passed ]] && pass "system: wyszukiwanie nosnikow" || fail "system: wyszukiwanie nosnikow"
grep -qiE "^/dev/.*aptester" "$LOG-job-sys_media.txt" && fail "system: nosnik APTester uznany za instalacyjny" || pass "system: nosnik APTester pominiety"

echo; echo "--- Wykrywanie usterek: instrukcje CPU ---"
[[ $(run_job cpu_isa "" 240) == passed ]] && pass "instrukcje: zdrowy CPU zaliczony" || fail "instrukcje: zdrowy CPU"
grep -E '^  (BLAD|NIEPEWNE)' "$LOG-job-cpu_isa.txt"
grep -q "OK         $ISA_GROUP  " "$LOG-job-cpu_isa.txt" && pass "instrukcje: $ISA_GROUP sprawdzone" || fail "instrukcje: $ISA_GROUP"
grep -q 'OK         CMOV  ' "$LOG-job-cpu_isa.txt" && pass "instrukcje: CMOV sprawdzone" || fail "instrukcje: CMOV"
curl "${auth[@]}" "http://$GUEST/api/section/instructions" | grep -qw "$ISA_FLAG" && pass "panel: spis instrukcji" || fail "panel: spis instrukcji"
out=$(ssh_guest "aptester-isa --inject '$ISA_GROUP:wrong'"); rc=$?
[[ $rc == 1 ]] && grep -q "BLAD       $ISA_GROUP  *na 1 z 2" <<< "$out" && grep -q 'CPU 1 (rdzen' <<< "$out" \
  && pass "instrukcje: zly wynik wskazuje watek" || fail "instrukcje: zly wynik: $out"
out=$(ssh_guest "aptester-isa --inject '$ISA_ILL:ill'"); rc=$?
[[ $rc == 1 ]] && grep -q 'SIGILL' <<< "$out" && pass "instrukcje: SIGILL wykryty" || fail "instrukcje: SIGILL"

echo; echo "--- Wykrywanie usterek: RAM ---"
out=$(ssh_guest 'aptester-ram-test --mb 256 --passes 1'); rc=$?
[[ $rc == 0 ]] && grep -q 'WYNIK: OK' <<< "$out" && pass "RAM: zdrowa pamiec zaliczona" || fail "RAM: zdrowa pamiec: $out"
out=$(ssh_guest 'aptester-ram-test --mb 256 --passes 1 --inject-bit 13'); rc=$?
echo "$out" > "$LOG-ram-fault.txt"
[[ $rc == 1 ]] && grep -q 'Uszkodzone bity w slowie 64-bitowym: 13' <<< "$out" && grep -q 'bity 0x0000000000002000' <<< "$out" \
  && pass "RAM: uszkodzony bit wskazany" || fail "RAM: uszkodzony bit"
grep -Eq 'Najczestsze adresy' <<< "$out" && grep -Eq '0x0*[1-9a-f][0-9a-f]+: 20 razy|: 10 razy' <<< "$out" && pass "RAM: staly adres fizyczny" || fail "RAM: adres fizyczny"
grep -q 'roznych rdzeniach' <<< "$out" && pass "RAM: odroznia pamiec od rdzenia" || fail "RAM: pamiec a rdzen"
grep -q '== Ktora kosc' <<< "$out" && pass "RAM: wskazowka o kosci" || fail "RAM: wskazowka o kosci"
id=$(curl "${auth[@]}" -H 'X-APTester: 1' -d '{"test":"ram_full"}' "http://$GUEST/api/jobs" | jq -r .id)
sleep 8
curl "${auth[@]}" -H 'X-APTester: 1' -d '{}' "http://$GUEST/api/jobs/$id/stop" >/dev/null
for _ in $(seq 1 60); do
  status=$(curl "${auth[@]}" "http://$GUEST/api/jobs" | jq -r --arg i "$id" '.[] | select(.id == $i) | .status')
  [[ $status != running ]] && break
  sleep 2
done
curl "${auth[@]}" "http://$GUEST/api/jobs" | jq -r --arg i "$id" '.[] | select(.id == $i) | .output' > "$LOG-job-ram_full.txt"
[[ $status == stopped ]] && grep -q 'Interpretacja' "$LOG-job-ram_full.txt" && pass "RAM: przerwanie z podsumowaniem" || fail "RAM: przerwanie ($status)"
[[ $(curl "${auth[@]}" "http://$GUEST/api/summary" | jq -r .version) != "" ]] && pass "panel przezyl test pamieci" || fail "panel po tescie pamieci"

if [[ $ARCH == amd64 ]]; then
echo; echo "--- Wykrywanie usterek: VRAM (programowy Vulkan i symulowany blad) ---"
# Pod emulacja TCG program startuje na programowym Vulkanie po okolo 45 s, a druga iteracja konczy sie po okolo 55 s.
out=$(ssh_guest 'APTESTER_ALLOW_SOFTWARE_VULKAN=1 APTESTER_VRAM_SECONDS=120 aptester-gpu-test vram 2>&1'); rc=$?
echo "$out" > "$LOG-vram-ok.txt"
[[ $rc == 0 ]] && grep -q 'WYNIK: OK' <<< "$out" && pass "VRAM: bez bledow zaliczone" || fail "VRAM: bez bledow (kod $rc)"
out=$(ssh_guest 'APTESTER_ALLOW_SOFTWARE_VULKAN=1 APTESTER_VRAM_SECONDS=120 MEMTEST_VULKAN_EMULATE_WRITE_BUG_ITERATION=2 aptester-gpu-test vram 2>&1'); rc=$?
echo "$out" > "$LOG-vram-fault.txt"
[[ $rc == 1 ]] && grep -q 'wykryto bledy pamieci karty' <<< "$out" && grep -q 'Zakresy adresow' <<< "$out" \
  && pass "VRAM: symulowany blad wykryty z adresem" || fail "VRAM: symulowany blad (kod $rc)"
# Limit krotszy niz start programu udaje karte, ktora milczy: to ma byc blad z wlasciwym powodem.
out=$(ssh_guest 'APTESTER_ALLOW_SOFTWARE_VULKAN=1 APTESTER_VRAM_SECONDS=5 aptester-gpu-test vram 2>&1'); rc=$?
echo "$out" > "$LOG-vram-timeout.txt"
[[ $rc == 1 ]] && grep -q 'nie zaczal testu' <<< "$out" && pass "VRAM: milczaca karta zgloszona" || fail "VRAM: milczaca karta (kod $rc)"
# Programowy Vulkan nie sprawdza VRAM, wiec domyslnie test ma uczciwie powiedziec, ze nie ma czego testowac.
out=$(ssh_guest 'APTESTER_VRAM_SECONDS=10 aptester-gpu-test vram 2>&1'); rc=$?
echo "$out" > "$LOG-vram-none.txt"
[[ $rc == 1 ]] && pass "VRAM: bez sprzetowego Vulkana brak falszywego OK" || fail "VRAM: falszywy wynik bez karty"
else
  curl "${auth[@]}" "http://$GUEST/api/tests" | jq -e '[.tests[].id] | (index("gpu_vram") | not) and index("audio_isa")' >/dev/null \
    && pass "archeo: bez testu Vulkan VRAM, z testem kart ISA" || fail "archeo: lista testow"
  [[ $(ssh_guest "uname -m") == i686 ]] && pass "archeo: jadro 32-bitowe" || fail "archeo: jadro $(ssh_guest "uname -m")"
  ssh_guest "for f in /usr/local/sbin/aptester-isa /usr/local/sbin/aptester-audio; do od -An -tx1 -j4 -N1 \$f; done" | grep -c " 01" | grep -q 2 \
    && pass "archeo: narzedzia 32-bitowe" || fail "archeo: narzedzia nie sa 32-bitowe"
  # Procesor bez flagi PAE w CPUID (jak Pentium M Banias/Dothan): GRUB ma dodac forcepae.
  if [[ $CPU == *-pae* ]]; then
    ssh_guest 'grep -qw forcepae /proc/cmdline' && pass "archeo: GRUB dodal forcepae (CPU bez flagi PAE)" || fail "archeo: brak forcepae"
  else
    ssh_guest '! grep -qw forcepae /proc/cmdline' && pass "archeo: bez forcepae (CPU zglasza PAE)" || fail "archeo: zbedne forcepae"
  fi
fi

echo; echo "--- Wykrywanie usterek: dysk (symulowane bledy nosnika) ---"
ssh_guest 'modprobe scsi_debug dev_size_mb=16 opts=2; sleep 3'
bad=$(ssh_guest "lsblk -dno NAME,MODEL | awk '/scsi_debug/ { print \$1; exit }'")
if [[ -n $bad ]]; then
  [[ $(run_job disk_surface "$bad" 180) == failed ]] && pass "dysk: bledy nosnika oznaczaja test niezaliczony" || fail "dysk: bledy nosnika nie wykryte"
  grep -E 'LBA|uszkodzone' "$LOG-job-disk_surface.txt" | head -n 5
  grep -q 'LBA 465[0-9]' "$LOG-job-disk_surface.txt" && pass "dysk: wskazany numer LBA" || fail "dysk: numer LBA"
  ssh_guest 'rmmod scsi_debug'
else
  fail "dysk: scsi_debug nie utworzyl dysku"
fi

echo; echo "--- Siec i obciazenie ---"
iperf3 -s -D --bind "$BRIDGE_IP" >/dev/null 2>&1
nic=$(ssh_guest "ip -o -4 route show default | awk '{ print \$5; exit }'")
run_net() {  # test, limit: jak run_job, z komputerem iperf3
  local body id status
  body=$(jq -nc --arg t "$1" --arg d "$nic" --arg p "$BRIDGE_IP" '{test:$t, device:$d, peer:$p}')
  id=$(curl "${auth[@]}" -H 'X-APTester: 1' -d "$body" "http://$GUEST/api/jobs" | jq -r .id)
  for _ in $(seq 1 $(($2 / 3))); do
    status=$(curl "${auth[@]}" "http://$GUEST/api/jobs" | jq -r --arg i "$id" '.[] | select(.id == $i) | .status')
    [[ $status != running ]] && break
    sleep 3
  done
  curl "${auth[@]}" "http://$GUEST/api/jobs" | jq -r --arg i "$id" '.[] | select(.id == $i) | .output' > "$LOG-job-${5:-$1}.txt"
  echo "$status"
}
[[ $(run_net net 180) == passed ]] && grep -Eq 'wysylanie: [0-9.]+ Mbits' "$LOG-job-net.txt" && pass "LAN: test z iperf3" || fail "LAN: test z iperf3"
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' -u "root:$PASSWORD" -H 'X-APTester: 1' -d '{"test":"net","device":"zly;kabel"}' "http://$GUEST/api/jobs")
[[ $code == 400 ]] && pass "LAN: nieznany interfejs odrzucony" || fail "LAN: interfejs zwrocil $code"
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' -u "root:$PASSWORD" -H 'X-APTester: 1' -d "{\"test\":\"net\",\"device\":\"$nic\",\"peer\":\"--help\"}" "http://$GUEST/api/jobs")
[[ $code == 400 ]] && pass "LAN: zly adres komputera odrzucony" || fail "LAN: adres zwrocil $code"
got=$(curl -s -m 60 -u "root:$PASSWORD" -w '%{size_download}' -o /dev/null "http://$GUEST/api/net/download?bytes=33554432")
[[ $got == 33554432 ]] && pass "LAN: pobieranie z panelu" || fail "LAN: pobieranie $got"
got=$(head -c 33554432 /dev/zero | curl -s -m 60 -u "root:$PASSWORD" -H 'X-APTester: 1' -H 'Content-Type: application/octet-stream' -H 'Expect:' --data-binary @- "http://$GUEST/api/net/upload" | jq -r .received)
[[ $got == 33554432 ]] && pass "LAN: wysylanie do panelu" || fail "LAN: wysylanie $got"
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' "http://$GUEST/api/net/download?bytes=1024")
[[ $code == 401 ]] && pass "LAN: pomiar wymaga logowania" || fail "LAN: pomiar zwrocil $code"
curl "${auth[@]}" "http://$GUEST/api/live" > /dev/null; sleep 2
curl "${auth[@]}" "http://$GUEST/api/live" > "$LOG-live.json"
jq -e '(.cpu.cores | length) == 2 and .memory.total_mib > 0 and (.nets | length) > 0 and (.disks | length) > 0' "$LOG-live.json" >/dev/null \
  && pass "monitor: odczyty na zywo" || fail "monitor: odczyty na zywo"

echo; echo "--- Benchmarki ---"
for kind in cpu ram; do
  [[ $(run_job "bench_$kind" "" 480) == passed ]] && pass "benchmark $kind" || fail "benchmark $kind"
  sed -n '/== Wyniki/,$p' "$LOG-job-bench_$kind.txt"
done
[[ $(run_job bench_disk "$DISK" 240) == passed ]] && pass "benchmark dysku" || fail "benchmark dysku"
sed -n '/== Wyniki/,$p' "$LOG-job-bench_disk.txt"
[[ $(run_net bench_net 180) == passed ]] && pass "benchmark LAN" || fail "benchmark LAN"
sed -n '/== Wyniki/,$p' "$LOG-job-bench_net.txt"
if [[ $MODE == gpu || $MODE == gui ]]; then
  # Karta QEMU nie ma akceleracji 3D: sterownik ma wstac, a test ma uczciwie zglosic brak renderowania sprzetowego.
  jq -e 'any(.[]; .component == "Karta graficzna" and .status == "ok")' "$LOG-health.json" >/dev/null && pass "panel: karta wykryta" || fail "panel: karta wykryta"
  run_job gpu "" 420 >/dev/null
  grep -Eq '^card[0-9]' "$LOG-job-gpu.txt" && pass "test GPU: sterownik utworzyl urzadzenie DRM" || fail "test GPU: urzadzenie DRM"
  grep -q 'WYNIK: BLAD' "$LOG-job-gpu.txt" && pass "test GPU: brak sprzetowego 3D zgloszony" || fail "test GPU: wynik"

  echo; echo "--- Sceny 3D (aptester-gpu3d) ---"
  # Panel przepuszcza tylko wartosci z listy ustawien: nic innego nie trafi do polecenia.
  code=$(curl -s -m 30 -o /dev/null -w '%{http_code}' -u "root:$PASSWORD" -H 'X-APTester: 1' \
    -d '{"test":"gpu_scene","options":{"mode":"raster; reboot"}}' "http://$GUEST/api/jobs")
  [[ $code == 400 ]] && pass "sceny 3D: panel odrzuca nieprawidlowe ustawienie" || fail "sceny 3D: walidacja ustawien (HTTP $code)"
  curl "${auth[@]}" "http://$GUEST/api/tests" | jq -e '.tests[] | select(.id == "gpu_scene") | .options | map(.id) | index("tess") and index("msaa") and index("rt-spp")' >/dev/null \
    && pass "sceny 3D: ustawienia w panelu" || fail "sceny 3D: ustawienia w panelu"
  # Karta QEMU nie ma 3D: renderuje llvmpipe w emulacji, wiec maly obraz i krotkie etapy.
  # W trybie gui obraz idzie oknem Wayland nad panelem, w gpu pelnym ekranem przez KMS.
  # W emulacji juz szescian ma ponizej 1 FPS: nizszy prog, zeby test przeszedl kilka etapow.
  : > "$LOG-gpu3d.txt"
  ssh_guest 'APTESTER_ALLOW_SOFTWARE_GL=1 aptester-gpu-test scene --resolution=320x180 --step-seconds=2 --detail=0.4 --msaa=0 --ssao=8 --target-fps=0.1 --max-minutes=10' \
    > "$LOG-gpu3d.txt" 2>&1 &
  SCENE=$!
  for _ in $(seq 1 300); do
    grep -q '^Etap  1:' "$LOG-gpu3d.txt" && break
    kill -0 $SCENE 2>/dev/null || break
    sleep 2
  done
  monitor "screendump $LOG-gpu3d.ppm"
  wait $SCENE
  rc=$?
  want_video=kmsdrm
  [[ $MODE == gui ]] && want_video=${GUI_BACKEND/none/wayland}
  if grep -qiE "okno: $want_video [0-9]{4}x[0-9]{3,4}" "$LOG-gpu3d.txt"; then pass "sceny 3D: pelny ekran przez $want_video"; else
    fail "sceny 3D: pelny ekran przez $want_video"
    ssh_guest 'systemctl status --no-pager aptester-gui; id kiosk; ls -la /run/user/ /run/user/*/; loginctl list-sessions; pgrep -a cage; pgrep -a Xorg; ls -la /tmp/.X11-unix; for p in $(pgrep cage); do tr "\0" "\n" < /proc/$p/environ | grep -E "XDG|WAYLAND"; done' > "$LOG-gpu3d-wayland.txt" 2>&1
  fi
  grep -q '^Etap  1: szescian' "$LOG-gpu3d.txt" && grep -q '^Etap  2: czajnik' "$LOG-gpu3d.txt" \
    && pass "sceny 3D: kolejne etapy" || fail "sceny 3D: kolejne etapy"
  [[ $rc == 0 ]] && grep -q 'osiagnieto docelowy FPS' "$LOG-gpu3d.txt" && grep -q 'WYNIK: OK' "$LOG-gpu3d.txt" \
    && pass "sceny 3D: koniec po spadku do 1 FPS" || fail "sceny 3D: koniec testu (kod $rc)"
  python3 -I -c '
import sys
d = open(sys.argv[1], "rb").read().split(b"\n", 3)[3]
sys.exit(0 if len(set(d[i] for i in range(0, len(d), 97))) > 20 else 1)
' "$LOG-gpu3d.ppm" && pass "sceny 3D: obraz na monitorze" || fail "sceny 3D: obraz na monitorze (pusty)"
  name=$(curl "${auth[@]}" "http://$GUEST/api/results" | jq -r '[.[] | select(.name | endswith(".json"))][0].name')
  curl "${auth[@]}" "http://$GUEST/api/results/$name" > "$LOG-gpu3d.json"
  jq -e '.target_reached and .settings.mode == "raster" and .settings.msaa == 0 and .steps[0].vertices == 24
         and (.steps | length) >= 2 and (.samples | length) > 0 and .gpu.renderer != null' "$LOG-gpu3d.json" >/dev/null \
    && pass "sceny 3D: plik wynikow z ustawieniami i pomiarami" || fail "sceny 3D: plik wynikow"
  curl "${auth[@]}" "http://$GUEST/api/report" | jq -e --arg n "$name" '.results[$n].steps | length >= 2' >/dev/null \
    && pass "sceny 3D: wyniki w pelnym raporcie" || fail "sceny 3D: wyniki w pelnym raporcie"
  [[ $(curl -s -m 30 -o /dev/null -w '%{http_code}' -u "root:$PASSWORD" "http://$GUEST/api/results/..%2Fpassword") == 404 ]] \
    && pass "sceny 3D: pobieranie tylko plikow wynikow" || fail "sceny 3D: pobieranie spoza katalogu wynikow"
else
  # Brak GPU w tej maszynie: test ma to uczciwie zglosic jako niezaliczony.
  [[ $(run_job gpu "" 60) == failed ]] && grep -q 'nie wykryto' "$LOG-job-gpu.txt" && pass "test GPU: zglasza brak karty" || fail "test GPU przy braku karty"
fi

run_opts() {  # test, ustawienia JSON, limit sekund: jak run_job, z ustawieniami z panelu
  local id status
  id=$(curl "${auth[@]}" -H 'X-APTester: 1' -d "{\"test\":\"$1\",\"options\":$2}" "http://$GUEST/api/jobs" | jq -r .id)
  for _ in $(seq 1 $(($3 / 3))); do
    status=$(curl "${auth[@]}" "http://$GUEST/api/jobs" | jq -r --arg i "$id" '.[] | select(.id == $i) | .status')
    [[ $status != running ]] && break
    sleep 3
  done
  curl "${auth[@]}" "http://$GUEST/api/jobs" | jq -r --arg i "$id" '.[] | select(.id == $i) | .output' > "$LOG-job-${5:-$1}.txt"
  echo "$status"
}

echo; echo "--- Dzwiek ---"
jq -e 'any(.[]; .component | startswith("Dźwięk"))' "$LOG-health.json" >/dev/null && pass "stan: pozycja Dzwiek" || fail "stan: pozycja Dzwiek"
ssh_guest 'aptester-audio list' > "$LOG-audio-list.txt"
[[ $(run_job audio_info "" 120) == passed ]] && grep -q 'odtwarz' "$LOG-job-audio_info.txt" && pass "dzwiek: karty, kodeki, gniazda" || fail "dzwiek: spis urzadzen"
hda=$(ssh_guest 'aptester-audio list --json' | jq -r '[.cards[] | select(.driver | test("HDA"; "i")) | .pcms[] | select(.stream == "playback")][0].device')
if [[ -n $hda && $hda != null ]]; then
  [[ $(run_opts audio_out "{\"device\":\"$hda\",\"seconds\":\"1\"}" 300) == passed ]] && grep -q 'kanal 2 (' "$LOG-job-audio_out.txt" \
    && pass "dzwiek: wyjscie HD Audio, kazdy kanal" || fail "dzwiek: wyjscie HD Audio"
else
  fail "dzwiek: nie wykryto karty HD Audio"
fi
[[ $(run_opts audio_in '{"seconds":"3"}' 300) == passed ]] && grep -q 'szum RMS' "$LOG-job-audio_in.txt" && pass "dzwiek: analiza wejsc" || fail "dzwiek: wejscia"
code=$(curl -s -m 30 -o /dev/null -w '%{http_code}' -u "root:$PASSWORD" -H 'X-APTester: 1' \
  -d '{"test":"audio_out","options":{"device":"hw:0,0; reboot"}}' "http://$GUEST/api/jobs")
[[ $code == 400 ]] && pass "dzwiek: panel odrzuca nieznane urzadzenie" || fail "dzwiek: walidacja urzadzenia (HTTP $code)"
[[ $(run_job audio_beep "" 90) == passed ]] && pass "dzwiek: glosniczek systemowy" || fail "dzwiek: glosniczek systemowy"
# Petla: wirtualny kabel snd-aloop (wyjscie urzadzenia 0 trafia na wejscie urzadzenia 1).
ssh_guest 'modprobe snd-aloop; sleep 2'
sleep 12  # panel trzyma liste urzadzen 10 s
lb=$(ssh_guest 'aptester-audio list --json' | jq -r '.cards[] | select(.id == "Loopback") | .index')
if [[ -n $lb ]]; then
  [[ $(run_opts audio_loop "{\"out\":\"hw:$lb,0\",\"in\":\"hw:$lb,1\"}" 600) == passed ]] && grep -q 'THD+N' "$LOG-job-audio_loop.txt" \
    && pass "dzwiek: petla wyjscie -> wejscie zaliczona" || fail "dzwiek: petla wyjscie -> wejscie"
  name=$(curl "${auth[@]}" "http://$GUEST/api/results" | jq -r '[.[] | select(.name | startswith("audio-petla"))][0].name')
  curl "${auth[@]}" "http://$GUEST/api/results/$name" > "$LOG-audio-loop.json"
  jq -e '(.quality | length) == 2 and .quality[0].thdn_percent < 0.1 and (.response | length) >= 10 and (.channels[0].input == 1)' "$LOG-audio-loop.json" >/dev/null \
    && pass "dzwiek: wyniki petli w pliku JSON" || fail "dzwiek: plik wynikow petli"
  out=$(ssh_guest "APTESTER_AUDIO_INJECT=dropout aptester-audio-test loop --out=hw:$lb,0 --in=hw:$lb,1"); rc=$?
  echo "$out" > "$LOG-audio-dropout.txt"
  [[ $rc == 1 ]] && grep -q 'trzaski lub przerwy' <<< "$out" && pass "dzwiek: przerwy w dzwieku wykryte" || fail "dzwiek: przerwy (kod $rc)"
  out=$(ssh_guest "APTESTER_AUDIO_INJECT=distortion aptester-audio-test loop --out=hw:$lb,0 --in=hw:$lb,1"); rc=$?
  echo "$out" > "$LOG-audio-distortion.txt"
  [[ $rc == 1 ]] && grep -q 'znieksztalcenia THD+N' <<< "$out" && pass "dzwiek: znieksztalcenia wykryte" || fail "dzwiek: znieksztalcenia (kod $rc)"
  out=$(ssh_guest "APTESTER_AUDIO_INJECT=swap aptester-audio-test loop --out=hw:$lb,0 --in=hw:$lb,1"); rc=$?
  grep -q 'kanaly zamienione' <<< "$out" && pass "dzwiek: zamiana kanalow wykryta" || fail "dzwiek: zamiana kanalow"
else
  fail "dzwiek: snd-aloop nie utworzyl karty"
fi
if [[ $ARCH == i386 ]]; then
  grep -q 'ICH\|AC97\|Intel 82801AA' "$LOG-audio-list.txt" && pass "archeo: karta AC97" || fail "archeo: karta AC97"
  if [[ $MODE != uefi ]]; then
    [[ $(run_job audio_isa "" 240) == passed ]] && grep -q 'Wykryto' "$LOG-job-audio_isa.txt" \
      && pass "archeo: Sound Blaster 16 na ISA wykryty i gra" || fail "archeo: karta ISA"
  fi
fi

if [[ $MODE == gpu || $MODE == gui ]]; then
  echo; echo "--- Grafika 2D (aptester-gfx2d) ---"
  [[ $(run_job gpu2d_info "" 300) == passed ]] && grep -q 'PODLACZONY' "$LOG-job-gpu2d_info.txt" \
    && pass "2D: wyjscie z monitorem i tryby" || fail "2D: informacje o wyjsciach"
  id=$(curl "${auth[@]}" -H 'X-APTester: 1' -d '{"test":"gpu2d_patterns","options":{"seconds":"4"}}' "http://$GUEST/api/jobs" | jq -r .id)
  for _ in $(seq 1 100); do
    curl "${auth[@]}" "http://$GUEST/api/jobs" | jq -r --arg i "$id" '.[] | select(.id == $i) | .output' | grep -q '  1\. Pasy' && break
    sleep 2
  done
  sleep 3
  monitor "screendump $LOG-gpu2d-bars.ppm"
  for _ in $(seq 1 100); do
    status=$(curl "${auth[@]}" "http://$GUEST/api/jobs" | jq -r --arg i "$id" '.[] | select(.id == $i) | .status')
    [[ $status != running ]] && break
    sleep 3
  done
  curl "${auth[@]}" "http://$GUEST/api/jobs" | jq -r --arg i "$id" '.[] | select(.id == $i) | .output' > "$LOG-job-gpu2d_patterns.txt"
  [[ $status == passed ]] && grep -q 'Ruchomy pas' "$LOG-job-gpu2d_patterns.txt" && pass "2D: obrazy testowe" || fail "2D: obrazy testowe ($status)"
  python3 -I -c '
import sys
d = open(sys.argv[1], "rb").read().split(b"\n", 3)[3]
colors = {d[i:i + 3] for i in range(0, len(d) - 3, 3 * 7)}
sys.exit(0 if len(colors) >= 8 else 1)
' "$LOG-gpu2d-bars.ppm" && pass "2D: pasy kolorow na monitorze" || fail "2D: obraz na monitorze"
  [[ $(run_opts gpu2d_bench '{"seconds":"1"}' 300) == passed ]] && grep -q 'Zapis do bufora ramki' "$LOG-job-gpu2d_bench.txt" \
    && pass "2D: wydajnosc bufora ramki" || fail "2D: wydajnosc bufora ramki"
  [[ $(run_opts gpu2d_vram '{"mb":"16"}' 300) == passed ]] && grep -q 'Nie wykryto bledow' "$LOG-job-gpu2d_vram.txt" \
    && pass "2D: pamiec przez bufory ramki" || fail "2D: pamiec przez bufory ramki"
  out=$(ssh_guest 'aptester-gfx2d vram --mb 16 --inject-bit 5'); rc=$?
  echo "$out" > "$LOG-gpu2d-vram-fault.txt"
  [[ $rc == 1 ]] && grep -q 'Bity z bledami (w slowie 32-bitowym): 5' <<< "$out" && pass "2D: uszkodzony bit pamieci wskazany" || fail "2D: symulowany blad pamieci (kod $rc)"
  [[ $(run_job bench_gpu2d "" 300) == passed ]] && grep -q '2D: ' "$LOG-job-bench_gpu2d.txt" && pass "benchmark grafiki 2D" || fail "benchmark grafiki 2D"
  [[ $(ssh_guest 'cat /sys/class/tty/tty0/active') == "$([[ $MODE == gui ]] && echo tty7 || echo tty1)" ]] \
    && pass "2D: po tescie monitor wraca na swoja konsole" || fail "2D: konsola po tescie"
fi

echo; echo "--- Netconsole ---"
timeout 25 tcpdump -i br0 -n -A -c 1 'udp port 6666 and greater 40' 2>/dev/null > "$LOG-netconsole.txt" &
TCPDUMP=$!
sleep 3
ssh_guest 'echo "aptester-netconsole-probe" > /dev/kmsg'
wait $TCPDUMP
grep -q 'aptester-netconsole-probe' "$LOG-netconsole.txt" && pass "netconsole: komunikat jadra w sieci" || fail "netconsole"

echo; echo "--- Tryb bezpieczny GPU ---"
if [[ $MODE != gui ]]; then
  ssh_guest 'grep -q "modprobe.blacklist=amdgpu" /proc/cmdline' && pass "domyslny start blokuje sterowniki GPU" || fail "domyslny start blokuje sterowniki GPU"
fi
if [[ $MODE == secureboot ]]; then
  ssh_guest 'dmesg | grep -qi "secure boot enabled"' && pass "Secure Boot aktywny w jadrze" || fail "Secure Boot aktywny w jadrze"
fi

echo; echo "--- Bezpieczenstwo dyskow ---"
[[ -z $(ssh_guest "findmnt -rno TARGET,SOURCE | grep nvme") ]] && pass "dysk nie jest zamontowany" || fail "dysk zamontowany"

if [[ $MODE == bios ]]; then
  echo; echo "--- Zasilanie ---"
  curl "${auth[@]}" -H 'X-APTester: 1' -d '{"action":"poweroff"}' "http://$GUEST/api/power" >/dev/null && pass "panel: polecenie wylaczenia" || fail "panel: polecenie wylaczenia"
  for _ in $(seq 1 60); do kill -0 $QEMU 2>/dev/null || break; sleep 3; done
  kill -0 $QEMU 2>/dev/null && fail "komputer nie wylaczyl sie" || pass "komputer wylaczony"
fi

echo
if ((failures)); then echo "WYNIK ($MODE): $failures niezaliczonych"; exit 1; fi
echo "WYNIK ($MODE): wszystko zaliczone"
