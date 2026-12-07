#!/bin/bash
# Uruchamiany przez mmdebstrap na gotowym drzewie systemu. $1 = katalog root.
set -euo pipefail
R=$1

cp -r "$WORK/overlay/." "$R/"
install -m 755 /opt/ttyd "$R/usr/local/bin/ttyd"
# memtest_vulkan jest tylko 64-bitowy: w wersji archeo VRAM sprawdza aptester-gfx2d przez bufory ramki.
if [[ -f /opt/memtest_vulkan ]]; then install -m 755 /opt/memtest_vulkan "$R/usr/local/bin/memtest_vulkan"; fi

printf 'root:%s\n' "$APTESTER_PASSWORD" | chroot "$R" chpasswd
install -d -m 700 "$R/etc/aptester"
printf '%s' "$APTESTER_PASSWORD" > "$R/etc/aptester/password"
chmod 600 "$R/etc/aptester/password"
printf '%s\n' "$APTESTER_VERSION" > "$R/etc/aptester/version"
printf '%s\n' "${APTESTER_ARCH:-amd64}" > "$R/etc/aptester/arch"

chroot "$R" systemctl enable \
  systemd-networkd systemd-resolved ssh avahi-daemon nmbd wsdd2 rasdaemon \
  aptester-hostname aptester-panel aptester-ttyd aptester-ttyd-local aptester-iperf \
  aptester-netconsole aptester-sensors aptester-dashboard aptester-serial aptester-gui getty@tty2

# Uzytkownik bez hasla, tylko do uruchamiania przegladarki na monitorze.
chroot "$R" useradd --create-home --shell /usr/sbin/nologin --groups video,render,input kiosk

chroot "$R" systemctl mask \
  getty@tty1 smbd samba-ad-dc systemd-networkd-wait-online wpa_supplicant \
  apt-daily.timer apt-daily-upgrade.timer

# Generator SSH przez vsock jest tu zbedny, a na sprzecie bez vsock zapisuje blad do dziennika jadra.
mkdir -p "$R/etc/systemd/system-generators"
ln -sf /dev/null "$R/etc/systemd/system-generators/systemd-ssh-generator"

# Klucze SSH musza byc inne na kazdym uruchomieniu, a nie wspolne dla obrazu.
rm -f "$R"/etc/ssh/ssh_host_*

chroot "$R" update-initramfs -u -k all
