#!/bin/bash
# Test aptester-system-check na obrazach dyskow z symulowanymi usterkami (w kontenerze, bez QEMU).
#   /src      projekt (tylko odczyt)
#   /fixture  prawdziwe pliki Windows z komputera testujacego (make-fixture.py)
#   /out      logi
# Scenariusze: Windows UEFI (GPT + ESP), Windows BIOS (MBR), Debian (GPT + ext4). Kazdy: kontrola zdrowego
# systemu, usterki, plan naprawy (bez zapisu), naprawa automatyczna z nosnika ISO, kontrola wyniku narzedziami
# niezaleznymi od testowanego programu (sgdisk -v, cmp, md5sum, hivexget).
set -u
PASS=0
FAIL=0
pass() { echo "  [OK] $1"; PASS=$((PASS + 1)); }
fail() { echo "  [BLAD] $1"; FAIL=$((FAIL + 1)); }
check() { if eval "$2"; then pass "$1"; else fail "$1"; fi; }

mount -t devtmpfs devtmpfs /dev 2>/dev/null
# Urzadzenia petli sa wspolne dla calej maszyny Dockera: odlaczamy tylko wlasne, takze po przerwaniu.
cleanup() { for img in /tmp/work/*.img; do losetup -j "$img" -O NAME -n 2>/dev/null | xargs -r -n1 losetup -d; done; }
trap cleanup EXIT
export APTESTER_RESULTS_DIR=/tmp/results APTESTER_SYSCHECK_DIR=/tmp/syscheck
# Nosniki tylko z obrazow testu: bez montowania dyskow maszyny Dockera.
export APTESTER_MEDIA_DEVICES="^/dev/loop[0-9]+p"
mkdir -p /usr/local/lib/aptester /tmp/results /out
cp -r /src/rootfs/usr/local/lib/aptester/syscheck /usr/local/lib/aptester/
tr -d '\r' < /src/rootfs/usr/local/sbin/aptester-system-check > /usr/local/sbin/aptester-system-check
find /usr/local/lib/aptester/syscheck -name '*.py' -exec sed -i 's/\r$//' {} +
chmod 755 /usr/local/sbin/aptester-system-check
SC=/usr/local/sbin/aptester-system-check
HG="python3 /src/test/syscheck/hivegen.py"
W=/tmp/work
mkdir -p $W
VERSION=$(cat /fixture/version.txt)
BUILD=$(cut -d. -f3 <<< "$VERSION")
UBR=$(cut -d. -f4 <<< "$VERSION")
CATROOT='Windows/System32/CatRoot/{F750E6C3-38EE-11D1-85E5-00C04FC295EE}'

sc() {  # nazwa logu, argumenty; zwraca wiersz WYNIK
  "$SC" "${@:2}" > "/out/$1.txt" 2>&1
  grep -a '^WYNIK:' "/out/$1.txt" | tail -n 1
}
has() { grep -aqE "$2" "/out/$1.txt"; }

# --- nosnik: dysk z plikami ISO Windows i Debiana (jak pendrive z obrazami) ---
echo "== Przygotowanie nosnikow"
mkdir -p $W/winiso/sources $W/debiso/.disk $W/debiso/pool/main/c/coreutils $W/debiso/dists
wimlib-imagex capture /fixture $W/winiso/sources/install.wim "Windows 11 Pro" --flags=Professional >/dev/null
# Naglowek obrazu musi podawac kompilacje i edycje: wimlib ustawia je z rejestru, ktorego w /fixture nie ma.
wimlib-imagex info $W/winiso/sources/install.wim 1 --image-property "WINDOWS/VERSION/BUILD=$BUILD" \
  --image-property "WINDOWS/VERSION/SPBUILD=$UBR" --image-property "WINDOWS/EDITIONID=Professional" \
  --image-property "WINDOWS/ARCH=9" >/dev/null
cp /opt/debs/coreutils_*.deb $W/debiso/pool/main/c/coreutils/
echo "Debian GNU/Linux 13 \"Trixie\" - Official amd64 DVD" > $W/debiso/.disk/info
xorriso -as mkisofs -quiet -V WIN11 -o $W/win.iso $W/winiso 2>/dev/null
xorriso -as mkisofs -quiet -V DEBIAN -J -r -o $W/deb.iso $W/debiso 2>/dev/null
truncate -s 800M $W/media.img
printf 'label: gpt\ntype=linux\n' | sfdisk -q $W/media.img
MEDIA=$(losetup -fP --show $W/media.img)
mkfs.ext4 -q -L NOSNIKI ${MEDIA}p1
mkdir -p /mnt/m && mount ${MEDIA}p1 /mnt/m && mkdir -p /mnt/m/obrazy "/mnt/m/Windows ISO/11" && cp $W/win.iso "/mnt/m/Windows ISO/11/" && cp $W/deb.iso /mnt/m/obrazy/ && umount /mnt/m
"$SC" media --fresh > /out/media.txt 2>&1
check "media: wykryto ISO Windows na innym dysku (folder Windows ISO, 2 poziomy)" "grep -q 'Windows ISO/11/win.iso.*windows' /out/media.txt"
check "media: wykryto ISO Debiana na innym dysku" "grep -q 'obrazy/deb.iso.*debian' /out/media.txt"
check "media: opis kompilacji z install.wim" "grep -q \"kompilacja $BUILD\" /out/media.txt"

# --- Windows UEFI: GPT, ESP, MSR, NTFS ---
echo "== Windows UEFI (GPT)"
truncate -s 1200M $W/win.img
sfdisk -q $W/win.img <<EOF
label: gpt
size=100M, type=uefi
size=16M, type=E3C9E316-0B5C-4DB8-817D-F92DF00215AE
type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7
EOF
D=$(losetup -fP --show $W/win.img)
mkfs.fat -F32 -n SYSTEM ${D}p1 >/dev/null
mkntfs -Q -L Windows ${D}p3 >/dev/null 2>&1
PARTUUID=$(blkid -s PARTUUID -o value ${D}p3)
mkdir -p /mnt/w /mnt/e
mount -t ntfs-3g ${D}p3 /mnt/w
cp -r /fixture/Windows /mnt/w/
mkdir -p /mnt/w/Windows/System32/config
$HG system /mnt/w/Windows/System32/config/SYSTEM
$HG software /mnt/w/Windows/System32/config/SOFTWARE $BUILD $UBR
for h in SAM SECURITY DEFAULT; do $HG system /mnt/w/Windows/System32/config/$h; done
umount /mnt/w
mount ${D}p1 /mnt/e
mkdir -p /mnt/e/EFI/Microsoft/Boot /mnt/e/EFI/Boot
cp -r /fixture/Windows/Boot/EFI/. /mnt/e/EFI/Microsoft/Boot/
cp /fixture/Windows/Boot/EFI/bootmgfw.efi /mnt/e/EFI/Boot/bootx64.efi
$HG bcd /mnt/e/EFI/Microsoft/Boot/BCD efi "$PARTUUID"
umount /mnt/e

r=$(sc win-uefi-ok scan $D)
check "Windows UEFI: zdrowy system bez bledow ($r)" "[[ '$r' != 'WYNIK: BLAD' ]]"
check "Windows UEFI: rozpoznana wersja (Windows 11 po numerze kompilacji)" "has win-uefi-ok 'Windows 11 Pro.*kompilacja $BUILD'"
check "Windows UEFI: sterowniki startowe z rejestru" "has win-uefi-ok 'sterowniki startowe w rejestrze: 3'"
check "Windows UEFI: BCD wskazuje partycje" "has win-uefi-ok 'BCD poprawny.*wskazuje partycję'"
check "Windows UEFI: nic nie zamontowane po tescie" "! findmnt -rno SOURCE | grep -q $D"

# Usterki: zmieniony bajt w ntdll.dll, brak disk.sys, brak bootmgfw.efi, zamazany glowny naglowek GPT.
mount -t ntfs-3g ${D}p3 /mnt/w
cp /mnt/w/Windows/System32/ntdll.dll $W/ntdll.good
printf '\xAA' | dd of=/mnt/w/Windows/System32/ntdll.dll bs=1 seek=300000 conv=notrunc 2>/dev/null
rm /mnt/w/Windows/System32/drivers/disk.sys
umount /mnt/w
mount ${D}p1 /mnt/e && rm /mnt/e/EFI/Microsoft/Boot/bootmgfw.efi && umount /mnt/e
dd if=/dev/zero of=$D bs=512 seek=1 count=1 conv=notrunc 2>/dev/null
sync
r=$(sc win-uefi-bad scan $D)
check "Windows UEFI: usterki wykryte ($r)" "[[ '$r' == 'WYNIK: BLAD' ]]"
check "Windows UEFI: uszkodzony glowny GPT" "has win-uefi-bad 'główny nagłówek uszkodzony'"
check "Windows UEFI: ntdll.dll niezgodny z podpisem" "has win-uefi-bad 'ntdll.dll: treść niezgodna z podpisem'"
check "Windows UEFI: brak disk.sys (sterownik startowy)" "has win-uefi-bad 'drivers/disk.sys: brak pliku'"
check "Windows UEFI: brak bootmgfw.efi" "has win-uefi-bad 'bootmgfw.efi'"

md5_before=$(md5sum < $W/win.img)
r=$(sc win-uefi-plan repair $D --mode=plan --media=auto)
check "Windows UEFI: plan naprawy niczego nie zapisuje" "[[ \"$md5_before\" == \"\$(md5sum < $W/win.img)\" ]]"
check "Windows UEFI: plan zawiera odtworzenie GPT" "has win-uefi-plan 'odtworzenie głównej tablicy GPT'"
check "Windows UEFI: plan zawiera ntdll.dll z nosnika lub WinSxS" "has win-uefi-plan 'ntdll.dll: zastąpienie plikiem'"

r=$(sc win-uefi-repair repair $D --mode=auto --media=auto)
check "Windows UEFI: naprawa automatyczna zakonczona bez bledow ($r)" "[[ '$r' != 'WYNIK: BLAD' ]]"
check "Windows UEFI: GPT poprawny wg sgdisk" "sgdisk -v $D 2>&1 | grep -q 'No problems found'"
mount -t ntfs-3g -o ro ${D}p3 /mnt/w
check "Windows UEFI: ntdll.dll przywrocony bajt w bajt" "cmp -s /mnt/w/Windows/System32/ntdll.dll $W/ntdll.good"
check "Windows UEFI: disk.sys przywrocony" "cmp -s /mnt/w/Windows/System32/drivers/disk.sys /fixture/Windows/System32/drivers/disk.sys"
check "Windows UEFI: kopia uszkodzonego pliku w APTester-backup" "ls /mnt/w/APTester-backup/*/Windows/System32/ntdll.dll >/dev/null 2>&1"
umount /mnt/w
mount -o ro ${D}p1 /mnt/e
check "Windows UEFI: bootmgfw.efi przywrocony" "cmp -s /mnt/e/EFI/Microsoft/Boot/bootmgfw.efi /fixture/Windows/Boot/EFI/bootmgfw.efi"
umount /mnt/e

# Brak BCD: naprawa z Linuksa niemozliwa, ma byc komunikat z poleceniem bcdboot.
mount ${D}p1 /mnt/e && rm /mnt/e/EFI/Microsoft/Boot/BCD && umount /mnt/e
r=$(sc win-uefi-nobcd repair $D --mode=auto --media=none)
check "Windows UEFI bez BCD: wynik BLAD ($r)" "[[ '$r' == 'WYNIK: BLAD' ]]"
check "Windows UEFI bez BCD: komunikat z bcdboot" "has win-uefi-nobcd 'BRAK NAPRAWY.*bcdboot C:.Windows'"
check "Windows UEFI bez BCD: podsumowanie co dalej" "has win-uefi-nobcd 'Co dalej'"

# Sektory rozruchowe: zniszczony sektor 0 NTFS i FAT32 (ESP) wracaja z kopii zapasowych.
mount ${D}p1 /mnt/e && $HG bcd /mnt/e/EFI/Microsoft/Boot/BCD efi "$PARTUUID" && umount /mnt/e
dd if=${D}p3 of=$W/ntfs-vbr.good bs=512 count=1 2>/dev/null
# Bufory jadra calego dysku z dobra trescia: zapis ponizej idzie przez partycje (osobne bufory), a kontrola czyta przez
# dysk i musi zobaczyc nowa tresc (tak wyszlo na prawdziwym dysku w QEMU).
dd if=$D of=/dev/null bs=1M count=200 2>/dev/null
dd if=/dev/zero of=${D}p3 bs=512 count=1 conv=notrunc 2>/dev/null
dd if=/dev/zero of=${D}p1 bs=512 count=1 conv=notrunc 2>/dev/null
r=$(sc win-vbr-bad scan $D)
check "sektory: zniszczony sektor NTFS wykryty" "has win-vbr-bad 'sektor rozruchowy NTFS uszkodzony'"
check "sektory: zniszczony sektor FAT32 wykryty" "has win-vbr-bad 'sektor rozruchowy FAT32 uszkodzony'"
r=$(sc win-vbr-repair repair $D --mode=auto --media=none --scope=boot)
check "sektory: NTFS odtworzony z kopii na koncu woluminu" "cmp -s <(dd if=${D}p3 bs=512 count=1 2>/dev/null) $W/ntfs-vbr.good"
check "sektory: FAT32 odtworzony z kopii (fsck.fat bez bledow)" "fsck.fat -n ${D}p1 >/dev/null 2>&1"
check "sektory: po naprawie bez bledow ($r)" "[[ '$r' != 'WYNIK: BLAD' ]]"

# Zniszczony glowny GPT i sektor NTFS naraz: jadro nie widzi wtedy partycji (zapasowego GPT samo nie uzywa).
# Naprawa najpierw odtwarza tablice, potem w drugim przebiegu sektor rozruchowy.
dd if=/dev/zero of=${D}p3 bs=512 count=1 conv=notrunc 2>/dev/null
dd if=/dev/zero of=$D bs=512 seek=1 count=1 conv=notrunc 2>/dev/null
sync; losetup -d $D; D=$(losetup -fP --show $W/win.img)
check "GPT+NTFS: jadro nie widzi partycji (jak na prawdziwym dysku)" "[[ ! -e ${D}p3 ]]"
r=$(sc win-gpt-vbr-bad scan $D)
check "GPT+NTFS: oba uszkodzenia wykryte" "has win-gpt-vbr-bad 'główny nagłówek uszkodzony' && has win-gpt-vbr-bad 'sektor rozruchowy NTFS uszkodzony'"
r=$(sc win-gpt-vbr-repair repair $D --mode=auto --media=none --scope=boot)
check "GPT+NTFS: naprawa w dwoch przebiegach ($r)" "has win-gpt-vbr-repair 'drugi przebieg' && [[ '$r' != 'WYNIK: BLAD' ]]"
check "GPT+NTFS: GPT poprawny wg sgdisk, NTFS odtworzony" "sgdisk -v $D | grep -q 'No problems found' && cmp -s <(dd if=${D}p3 bs=512 count=1 2>/dev/null) $W/ntfs-vbr.good"

# Rejestr: uszkodzony SYSTEM z poprawna kopia RegBack.
mount -t ntfs-3g ${D}p3 /mnt/w
mkdir -p /mnt/w/Windows/System32/config/RegBack
cp /mnt/w/Windows/System32/config/SYSTEM /mnt/w/Windows/System32/config/RegBack/SYSTEM
dd if=/dev/urandom of=/mnt/w/Windows/System32/config/SYSTEM bs=1 seek=4200 count=64 conv=notrunc 2>/dev/null
umount /mnt/w
r=$(sc win-hive-repair repair $D --mode=auto --media=none --scope=files)
check "rejestr: uszkodzenie SYSTEM wykryte" "has win-hive-repair 'rejestr SYSTEM: uszkodzon'"
check "rejestr: SYSTEM przywrocony z RegBack (hivexget)" "mount -t ntfs-3g -o ro ${D}p3 /mnt/w && hivexget /mnt/w/Windows/System32/config/SYSTEM '\Select' Current | grep -q 1; R=\$?; umount /mnt/w; [[ \$R == 0 ]]"

# Hibernacja (szybkie uruchamianie): bez zgody brak zapisu i komunikat, ze zgoda naprawa przechodzi.
mount -t ntfs-3g ${D}p3 /mnt/w
{ printf 'hibr'; head -c 65532 /dev/zero; } > /mnt/w/hiberfil.sys
printf '\x11' | dd of=/mnt/w/Windows/System32/kernel32.dll bs=1 seek=100000 conv=notrunc 2>/dev/null
umount /mnt/w
r=$(sc win-hiber-keep repair $D --mode=auto --media=auto --scope=files)
check "hibernacja: wykryta" "has win-hiber-keep 'szybkim uruchamianiem albo hibernacją'"
check "hibernacja: bez zgody naprawa pliku nieudana z komunikatem" "has win-hiber-keep 'NIEUDANE.*hibernacji'"
r=$(sc win-hiber-remove repair $D --mode=auto --media=auto --scope=files --hiberfile=remove)
check "hibernacja: ze zgoda kernel32.dll naprawiony ($r)" "has win-hiber-remove 'NAPRAWA.*kernel32.dll' && [[ '$r' != 'WYNIK: BLAD' ]]"
r=$(sc win-uefi-full scan $D --level=full)
check "Windows: pelna kontrola bez bledow ($r)" "[[ '$r' != 'WYNIK: BLAD' ]]"

# Plik z nosnika w innej wersji (nie z katalogow systemu): bez zgody nie jest kopiowany.
mount -t ntfs-3g ${D}p3 /mnt/w
printf '\x55' | dd of=/mnt/w/Windows/System32/hal.dll bs=1 seek=4000 conv=notrunc 2>/dev/null
rm -f "/mnt/w/$CATROOT"/*
for i in $(seq 1 60); do echo x > "/mnt/w/$CATROOT/dummy$i.cat"; done
umount /mnt/w
r=$(sc win-uefi-unverified repair $D --mode=auto --media=auto --scope=files)
check "Windows: bez katalogow podpisow plik z nosnika nie jest kopiowany" "has win-uefi-unverified 'BRAK NAPRAWY'"
losetup -d $D

# --- Windows BIOS: MBR, jedna partycja NTFS ---
echo "== Windows BIOS (MBR)"
truncate -s 900M $W/winb.img
printf 'label: dos\nlabel-id: 0x1a2b3c4d\ntype=7, bootable\n' | sfdisk -q $W/winb.img
D=$(losetup -fP --show $W/winb.img)
mkntfs -Q -L Windows ${D}p1 >/dev/null 2>&1
START=$(cat /sys/block/$(basename $D)/$(basename $D)p1/start)
mount -t ntfs-3g ${D}p1 /mnt/w
cp -r /fixture/Windows /mnt/w/
mkdir -p /mnt/w/Windows/System32/config /mnt/w/Boot
$HG system /mnt/w/Windows/System32/config/SYSTEM
$HG software /mnt/w/Windows/System32/config/SOFTWARE $BUILD $UBR
for h in SAM SECURITY DEFAULT; do $HG system /mnt/w/Windows/System32/config/$h; done
cp /fixture/Windows/Boot/PCAT/bootmgr /mnt/w/bootmgr
$HG bcd /mnt/w/Boot/BCD bios "4d3c2b1a:$((START * 512))"
umount /mnt/w
# Usterki: MBR bez kodu, zle "hidden sectors" (jak po przeniesieniu partycji), brak bootmgr.
dd if=/dev/zero of=$D bs=440 count=1 conv=notrunc 2>/dev/null
printf '\x3f\x00\x00\x00' | dd of=${D}p1 bs=1 seek=28 conv=notrunc 2>/dev/null
mount -t ntfs-3g ${D}p1 /mnt/w && rm /mnt/w/bootmgr && umount /mnt/w
r=$(sc win-bios-bad scan $D)
check "Windows BIOS: usterki wykryte ($r)" "[[ '$r' == 'WYNIK: BLAD' ]]"
check "Windows BIOS: pusty kod MBR" "has win-bios-bad 'kod MBR: brak kodu rozruchowego'"
check "Windows BIOS: hidden sectors" "has win-bios-bad 'hidden sectors.{1,3} = 63'"
check "Windows BIOS: brak bootmgr" "has win-bios-bad 'brak pliku bootmgr'"
check "Windows BIOS: BCD z podpisem dysku i przesunieciem" "has win-bios-bad 'BCD poprawny.*wskazuje partycję'"
r=$(sc win-bios-repair repair $D --mode=auto --media=none)
check "Windows BIOS: kod MBR zapisany" "dd if=$D bs=440 count=1 2>/dev/null | grep -aq 'Missing operating system'"
check "Windows BIOS: hidden sectors poprawione" "[[ \$(dd if=${D}p1 bs=1 skip=28 count=4 2>/dev/null | od -An -tu4 | tr -d ' ') == $START ]]"
check "Windows BIOS: tablica partycji i podpis dysku bez zmian" "sfdisk -d $D | grep -q 'label-id: 0x1a2b3c4d' && sfdisk -d $D | grep -q 'bootable'"
mount -t ntfs-3g -o ro ${D}p1 /mnt/w
check "Windows BIOS: bootmgr przywrocony z Windows\\Boot\\PCAT" "cmp -s /mnt/w/bootmgr /fixture/Windows/Boot/PCAT/bootmgr"
umount /mnt/w
# mkntfs nie zapisuje kodu BOOTMGR, a innego woluminu Windows nie ma: komunikat z bootsect.
check "Windows BIOS: brak kodu BOOTMGR w woluminie -> komunikat bootsect" "has win-bios-repair 'BRAK NAPRAWY.*bootsect /nt60'"
check "Windows BIOS: wynik BLAD z powodu kodu woluminu ($r)" "[[ '$r' == 'WYNIK: BLAD' ]]"
losetup -d $D

# --- Debian: GPT, ESP, ext4 (kopia systemu kontenera z baza dpkg) ---
echo "== Debian (GPT, ext4)"
truncate -s 1500M $W/deb.img
sfdisk -q $W/deb.img <<EOF
label: gpt
size=64M, type=uefi
type=linux
EOF
D=$(losetup -fP --show $W/deb.img)
mkfs.fat -F32 ${D}p1 >/dev/null
mkfs.ext4 -q -L root ${D}p2
mkdir -p /mnt/l
mount ${D}p2 /mnt/l
tar -C / --exclude=./proc --exclude=./sys --exclude=./dev --exclude=./tmp --exclude=./src --exclude=./fixture \
  --exclude=./out --exclude=./mnt --exclude=./run --exclude=./opt -cf - . | tar -C /mnt/l -xf -
mkdir -p /mnt/l/proc /mnt/l/sys /mnt/l/dev /mnt/l/tmp /mnt/l/run /mnt/l/boot/efi /mnt/l/boot/grub
ROOTUUID=$(blkid -s UUID -o value ${D}p2)
ESPUUID=$(blkid -s UUID -o value ${D}p1)
printf 'UUID=%s / ext4 errors=remount-ro 0 1\nUUID=%s /boot/efi vfat umask=0077 0 1\n' $ROOTUUID $ESPUUID > /mnt/l/etc/fstab
# Jadro: sztuczny pakiet z suma MD5, jak w prawdziwym systemie.
K=6.12.0-test-amd64
head -c 3000000 /dev/urandom > /mnt/l/boot/vmlinuz-$K
head -c 3000000 /dev/urandom | gzip -1 > /mnt/l/boot/initrd.img-$K
mkdir -p /mnt/l/lib/modules/$K && : > /mnt/l/lib/modules/$K/modules.dep
printf '\nPackage: linux-image-%s\nStatus: install ok installed\nPriority: optional\nArchitecture: amd64\nVersion: 6.12.0-1\n' $K >> /mnt/l/var/lib/dpkg/status
(cd /mnt/l && md5sum boot/vmlinuz-$K) > /mnt/l/var/lib/dpkg/info/linux-image-$K.md5sums
echo /boot/vmlinuz-$K > /mnt/l/var/lib/dpkg/info/linux-image-$K.list
printf 'menuentry "Debian" {\n  search --no-floppy --fs-uuid --set=root %s\n  linux /boot/vmlinuz-%s root=UUID=%s ro\n  initrd /boot/initrd.img-%s\n}\n' \
  $ROOTUUID $K $ROOTUUID $K > /mnt/l/boot/grub/grub.cfg
umount /mnt/l
r=$(sc deb-ok scan $D)
check "Debian: zdrowy system bez bledow ($r)" "[[ '$r' != 'WYNIK: BLAD' ]]"
check "Debian: rozpoznany system" "has deb-ok 'Debian GNU/Linux 1[23]'"
check "Debian: sprawdzone pliki pakietow" "has deb-ok 'sprawdzono [0-9]+ plików z [0-9]+ pakietów.*: uszkodzone lub brakujące 0'"
check "Debian: jadro kompletne" "has deb-ok 'jądro $K: vmlinuz, initrd.img i moduły obecne'"
check "Debian: grub.cfg poprawny" "has deb-ok 'grub.cfg: wpisów jądra 1'"
r=$(sc deb-full scan $D --level=full)
check "Debian: pelna kontrola bez bledow ($r)" "[[ '$r' != 'WYNIK: BLAD' ]]"

mount ${D}p2 /mnt/l
LS_MD5=$(md5sum < /mnt/l/usr/bin/ls)
printf '\x00\x00' | dd of=/mnt/l/usr/bin/ls bs=1 seek=5000 conv=notrunc 2>/dev/null
rm /mnt/l/usr/bin/cat
sed -i "s/$ROOTUUID ro/0000-dead ro/" /mnt/l/boot/grub/grub.cfg
umount /mnt/l
r=$(sc deb-bad scan $D)
check "Debian: usterki wykryte ($r)" "[[ '$r' == 'WYNIK: BLAD' ]]"
check "Debian: ls z niezgodna suma" "has deb-bad '(/usr)?/bin/ls: suma MD5 niezgodna'"
check "Debian: brak cat" "has deb-bad '(/usr)?/bin/cat: brak pliku'"
check "Debian: grub.cfg z nieistniejacym UUID" "has deb-bad 'grub.cfg wskazuje nieistniejące UUID'"
r=$(sc deb-repair repair $D --mode=auto --media=auto --scope=files)
check "Debian: naprawa plikow z ISO na innym dysku ($r)" "[[ '$r' != 'WYNIK: BLAD' ]] || has deb-repair 'grub'"
mount -o ro ${D}p2 /mnt/l
check "Debian: ls przywrocony (MD5)" "[[ \"\$(md5sum < /mnt/l/usr/bin/ls)\" == \"$LS_MD5\" ]]"
check "Debian: cat przywrocony z uprawnieniami" "[[ -x /mnt/l/usr/bin/cat ]] && [[ \$(stat -c %U /mnt/l/usr/bin/cat) == root ]]"
check "Debian: kopia uszkodzonego ls w /var/backups" "ls /mnt/l/var/backups/aptester-*/{usr/,}bin/ls 2>/dev/null | grep -q ."
umount /mnt/l
# Brak pakietu na nosniku: komunikat z apt install --reinstall.
mount ${D}p2 /mnt/l && rm /mnt/l/usr/bin/grep && umount /mnt/l
r=$(sc deb-nosrc repair $D --mode=auto --media=none --scope=files)
check "Debian: brak zrodla -> komunikat apt --reinstall" "has deb-nosrc 'BRAK NAPRAWY.*apt install --reinstall grep'"
# Uszkodzony system plikow: e2fsck w kontroli i naprawie.
debugfs -w -R "clri /etc/hostname" ${D}p2 >/dev/null 2>&1
r=$(sc deb-fs scan $D)
check "Debian: e2fsck wykrywa uszkodzenie systemu plikow" "has deb-fs 'e2fsck znalazł błędy'"
r=$(sc deb-fs-repair repair $D --mode=auto --scope=fs --media=none)
check "Debian: e2fsck naprawia system plikow" "e2fsck -fn ${D}p2 >/dev/null 2>&1"
losetup -d $D
losetup -d $MEDIA

echo
echo "Zaliczone: $PASS, niezaliczone: $FAIL"
cp /tmp/results/*.json /out/ 2>/dev/null
exit $((FAIL > 0))
