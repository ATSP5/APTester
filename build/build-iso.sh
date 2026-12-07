#!/bin/bash
# Buduje hybrydowy obraz ISO (BIOS + UEFI + Secure Boot, CD i pendrive).
# Uruchamiany w kontenerze: /src = projekt (tylko odczyt), /out = wynik.
#   APTESTER_ARCH=amd64  wersja glowna: x86-64, Debian 13
#   APTESTER_ARCH=i386   wersja archeo: 32-bitowy x86 (i686), Debian 12, BIOS i UEFI 32-bit
set -euo pipefail

SRC=/src
OUT=/out
export WORK=/work
ROOT=$WORK/rootfs
ISO=$WORK/iso
export APTESTER_ARCH=${APTESTER_ARCH:-amd64}
COMPONENTS="main contrib non-free non-free-firmware"
case $APTESTER_ARCH in
  amd64) SUITE=trixie ;;
  i386) SUITE=bookworm ;;
  *) echo "nieznana architektura: $APTESTER_ARCH" >&2; exit 2 ;;
esac

export APTESTER_VERSION=$(tr -d '\r\n' < "$SRC/VERSION")
export APTESTER_PASSWORD=${APTESTER_PASSWORD:-aptester}

rm -rf "$WORK"
mkdir -p "$WORK" "$ISO/live" "$ISO/boot/grub" "$ISO/.disk" "$ISO/EFI/boot" "$OUT"

echo "==> Przygotowanie plikow nakladki ($APTESTER_ARCH)"
# Pliki moga pochodzic z NTFS: uprawnienia i konce linii ustawiamy jawnie.
cp -r --no-preserve=mode,ownership "$SRC/rootfs" "$WORK/overlay"
find "$WORK/overlay" -type f -exec sed -i 's/\r$//' {} +

echo "==> Kompilacja narzedzi z src/"
# Bez -march: kod ma dzialac na kazdym procesorze danej architektury (i386: od i686), a instrukcje
# wybiera sam podczas pracy. Bez wektoryzacji: obliczenia referencyjne maja zostac zwyklym kodem,
# niezaleznym od badanych instrukcji.
CFLAGS="-O2 -static -fno-tree-vectorize"
for f in aptester-isa aptester-ramtest aptester-gpu3d aptester-audio aptester-gfx2d; do
  tr -d '\r' < "$SRC/src/$f.c" > "$WORK/$f.c"
done
gcc $CFLAGS -o "$WORK/overlay/usr/local/sbin/aptester-isa" "$WORK/aptester-isa.c"
gcc $CFLAGS -pthread -o "$WORK/overlay/usr/local/sbin/aptester-ramtest" "$WORK/aptester-ramtest.c"
# Dynamicznie: sterowniki OpenGL (Mesa), okna (SDL), dzwiek (ALSA) i KMS (libdrm) sa bibliotekami systemu.
if [[ $APTESTER_ARCH == i386 ]]; then
  SDL_FLAGS="-DAPTESTER_SDL2 $(pkg-config --cflags --libs sdl2)"
else
  SDL_FLAGS="$(pkg-config --cflags --libs sdl3)"
fi
gcc -O2 -o "$WORK/overlay/usr/local/sbin/aptester-gpu3d" "$WORK/aptester-gpu3d.c" $SDL_FLAGS -lOpenGL -lm -pthread
gcc -O2 -o "$WORK/overlay/usr/local/sbin/aptester-audio" "$WORK/aptester-audio.c" -lasound -lm -pthread
gcc -O2 -o "$WORK/overlay/usr/local/sbin/aptester-gfx2d" "$WORK/aptester-gfx2d.c" $(pkg-config --cflags --libs libdrm) -lm
chmod 755 "$WORK"/overlay/usr/local/sbin/* "$WORK/overlay/usr/local/lib/aptester/panel.py"
tr -d '\r' < "$SRC/build/customize.sh" > "$WORK/customize.sh"
chmod 755 "$WORK/customize.sh"
# Lista pakietow: "nazwa [amd64]" albo "nazwa [i386]" tylko dla jednej architektury.
PACKAGES=$(tr -d '\r' < "$SRC/build/packages.list" | sed 's/#.*//' | awk -v a="$APTESTER_ARCH" '
  NF == 0 { next }
  NF == 1 { print $1; next }
  { if ($2 == "[" a "]") print $1 }' | xargs | tr ' ' ',')

echo "==> Budowanie systemu ($SUITE, $APTESTER_ARCH)"
mmdebstrap --mode=root --variant=minbase --architectures="$APTESTER_ARCH" \
  --include="$PACKAGES" \
  --dpkgopt='path-exclude=/usr/share/doc/*' \
  --dpkgopt='path-include=/usr/share/doc/*/copyright' \
  --dpkgopt='path-exclude=/usr/share/locale/*' \
  --dpkgopt='path-exclude=/usr/share/man/*' \
  --customize-hook="$WORK/customize.sh \"\$1\"" \
  "$SUITE" "$ROOT" \
  "deb http://deb.debian.org/debian $SUITE $COMPONENTS" \
  "deb http://deb.debian.org/debian $SUITE-updates $COMPONENTS" \
  "deb http://security.debian.org/debian-security $SUITE-security $COMPONENTS"

# Ostatnie porzadki: to, co mmdebstrap moglby nadpisac przy koncu pracy.
: > "$ROOT/etc/machine-id"
rm -f "$ROOT/var/lib/dbus/machine-id"
ln -sf ../run/systemd/resolve/stub-resolv.conf "$ROOT/etc/resolv.conf"
rm -rf "$ROOT"/var/lib/apt/lists/* "$ROOT"/var/cache/apt/* "$ROOT"/var/log/*.log

echo "==> Kopiowanie jadra"
newest() { ls -1 $1 2>/dev/null | sort -V | tail -1; }
if [[ $APTESTER_ARCH == i386 ]]; then
  # Jedno jadro z PAE: maja je wszystkie procesory od Pentium Pro. Pentium M ukrywa PAE w CPUID, wiec GRUB dodaje wtedy forcepae.
  cp "$(newest "$ROOT/boot/vmlinuz-*-686-pae")" "$ISO/live/vmlinuz"
  cp "$(newest "$ROOT/boot/initrd.img-*-686-pae")" "$ISO/live/initrd.img"
  cp "$ROOT"/boot/memtest86+ia32.bin "$ROOT"/boot/memtest86+ia32.efi "$ISO/boot/"
else
  cp "$(newest "$ROOT/boot/vmlinuz-*")" "$ISO/live/vmlinuz"
  cp "$(newest "$ROOT/boot/initrd.img-*")" "$ISO/live/initrd.img"
  cp "$ROOT"/boot/memtest86+x64.bin "$ROOT"/boot/memtest86+x64.efi "$ISO/boot/"
fi

echo "==> Kompresja systemu plikow"
# Wersja archeo: xz zamiast zstd. Mniejszy obraz miesci sie na plycie CD, a jadro 6.1 czyta oba.
COMP=(-comp zstd -Xcompression-level 15)
[[ $APTESTER_ARCH == i386 ]] && COMP=(-comp xz -Xbcj x86)
mksquashfs "$ROOT" "$ISO/live/filesystem.squashfs" \
  "${COMP[@]}" -noappend -no-progress -wildcards \
  -e 'boot/vmlinuz-*' 'boot/initrd.img-*' 'boot/memtest86*'
# -e musi byc ostatnie: wszystko po nim to lista wykluczen. Jadro i initrd sa juz w /live obok, w squashfs bylyby zbedne.

echo "==> Konfiguracja GRUB"
GRUBCFG=$SRC/boot/grub.cfg
[[ $APTESTER_ARCH == i386 ]] && GRUBCFG=$SRC/boot/grub-archeo.cfg
tr -d '\r' < "$GRUBCFG" > "$ISO/boot/grub/grub.cfg"
EDITION=""
[[ $APTESTER_ARCH == i386 ]] && EDITION=" archeo (32-bit)"
printf 'APTester %s%s\n' "$APTESTER_VERSION" "$EDITION" > "$ISO/.disk/info"
: > "$ISO/.aptester-id"

# Mala konfiguracja wskazujaca na wlasciwa: podpisany GRUB szuka jej obok siebie.
cat > "$WORK/stub.cfg" <<'EOF'
search --file --set=root /.aptester-id
set prefix=($root)/boot/grub
configfile $prefix/grub.cfg
EOF

echo "==> Rozruch BIOS"
grub-mkimage -O i386-pc -p /boot/grub -o "$WORK/core.img" \
  biosdisk iso9660 part_msdos part_gpt normal configfile search search_fs_file \
  linux linux16 serial terminal echo test sleep reboot halt cpuid
cat /usr/lib/grub/i386-pc/cdboot.img "$WORK/core.img" > "$WORK/bios.img"
# Rufus w trybie ISO wgrywa wlasny rdzen GRUB i laduje moduly z /boot/grub/i386-pc.
# Bez nich start BIOS konczy sie bledem "normal.mod not found" i "grub rescue>".
# Z tego katalogu pozycja "grafika VESA" laduje tez moduly trybu graficznego (vbe).
mkdir -p "$ISO/boot/grub/i386-pc"
cp /usr/lib/grub/i386-pc/*.mod /usr/lib/grub/i386-pc/*.lst "$ISO/boot/grub/i386-pc/"

echo "==> Rozruch UEFI (z podpisami Secure Boot)"
if [[ $APTESTER_ARCH == i386 ]]; then
  # UEFI 32-bit: tablety i netbooki z Atomem (Bay Trail, Cherry Trail) maja 32-bitowy firmware.
  SHIM=/opt/efi/usr/lib/shim/shimia32.efi.signed
  MM=/opt/efi/usr/lib/shim/mmia32.efi.signed
  GRUBEFI=/opt/efi/usr/lib/grub/i386-efi-signed/gcdia32.efi.signed
  EFI_BOOT=bootia32.efi EFI_MM=mmia32.efi EFI_GRUB=grubia32.efi
else
  SHIM=/opt/efi/usr/lib/shim/shimx64.efi.signed
  MM=/opt/efi/usr/lib/shim/mmx64.efi.signed
  GRUBEFI=/opt/efi/usr/lib/grub/x86_64-efi-signed/gcdx64.efi.signed
  EFI_BOOT=bootx64.efi EFI_MM=mmx64.efi EFI_GRUB=grubx64.efi
fi
cp "$SHIM" "$ISO/EFI/boot/$EFI_BOOT"
cp "$MM" "$ISO/EFI/boot/$EFI_MM"
cp "$GRUBEFI" "$ISO/EFI/boot/$EFI_GRUB"
cp "$WORK/stub.cfg" "$ISO/EFI/boot/grub.cfg"

EFIIMG=$WORK/efiboot.img
mkfs.vfat -C -n APTESTEREFI "$EFIIMG" 8192 >/dev/null
mmd -i "$EFIIMG" ::/EFI ::/EFI/boot ::/EFI/debian ::/boot ::/boot/grub
mcopy -i "$EFIIMG" "$SHIM" ::/EFI/boot/$EFI_BOOT
mcopy -i "$EFIIMG" "$MM" ::/EFI/boot/$EFI_MM
mcopy -i "$EFIIMG" "$GRUBEFI" ::/EFI/boot/$EFI_GRUB
for target in ::/EFI/boot/grub.cfg ::/EFI/debian/grub.cfg ::/boot/grub/grub.cfg; do
  mcopy -i "$EFIIMG" "$WORK/stub.cfg" "$target"
done

echo "==> Skladanie ISO"
if [[ $APTESTER_ARCH == i386 ]]; then
  NAME="aptester-$APTESTER_VERSION-archeo-i386.iso"
else
  NAME="aptester-$APTESTER_VERSION-amd64.iso"
fi
xorriso -as mkisofs -iso-level 3 -full-iso9660-filenames -joliet -joliet-long \
  -volid APTESTER \
  -eltorito-boot boot/grub/bios.img -no-emul-boot -boot-load-size 4 -boot-info-table \
  --eltorito-catalog boot/grub/boot.cat --grub2-boot-info \
  --grub2-mbr /usr/lib/grub/i386-pc/boot_hybrid.img \
  -eltorito-alt-boot -e EFI/efiboot.img -no-emul-boot \
  -append_partition 2 0xef "$EFIIMG" -appended_part_as_gpt \
  -output "$WORK/$NAME" \
  -graft-points "$ISO" \
  /boot/grub/bios.img="$WORK/bios.img" \
  /EFI/efiboot.img="$EFIIMG"

cp "$WORK/$NAME" "$OUT/$NAME"
(cd "$OUT" && sha256sum "$NAME" > "$NAME.sha256")
SIZE_MB=$(( $(stat -c %s "$OUT/$NAME") / 1048576 ))
echo "==> Gotowe: $NAME (${SIZE_MB} MB)"
if [[ $APTESTER_ARCH == i386 ]] && ((SIZE_MB > 700)); then
  echo "UWAGA: obraz ma ponad 700 MB i nie zmiesci sie na plycie CD-R (wystarczy DVD albo pendrive)."
fi
