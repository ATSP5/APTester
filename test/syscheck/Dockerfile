# Srodowisko testu aptester-system-check: te same narzedzia co w obrazie APTester oraz niezalezne narzedzia do
# sprawdzenia wynikow (sgdisk -v, hivexget) i budowania obrazow testowych (mkntfs, wimlib, xorriso).
# BASE=debian:bookworm-slim sprawdza Pythona 3.11 i narzedzia z Debiana 12 (wersja archeo).
ARG BASE=debian:trixie-slim
FROM $BASE
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      python3 ntfs-3g dosfstools e2fsprogs wimtools syslinux-common squashfs-tools xorriso fdisk gdisk \
      libhivex-bin util-linux mount kmod udev dpkg-dev xz-utils efibootmgr lvm2 xfsprogs btrfs-progs \
 && mkdir -p /opt/debs && cd /opt/debs && apt-get download coreutils \
 && rm -rf /var/lib/apt/lists/*
