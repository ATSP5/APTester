# TODO

Stan na 2026-11-10. Wersja 1.3.0: jak 1.2.0 oraz test "GPU: sceny 3D do 1 FPS".

## Stan

ISO: `dist\aptester-1.3.0-amd64.iso`, zbudowane 2026-11-10.
SHA-256: `12c32c839e08e79cf1949dfbe8320108cb6a74c023dd9d84b0ba618dd692ba01`

Testy QEMU na tym ISO (`.\test.ps1 -Mode ...`):

| Tryb | Wynik |
|---|---|
| `gpu` | zaliczone: 80, niezaliczone: 0 |
| `gui` | zaliczone: 86, niezaliczone: 0 |
| `bios`, `uefi`, `secureboot`, `direct` | nie uruchomione na 1.3.0 (zmiany ich nie dotycza; ostatnio zaliczone na 1.2.0) |

## Do zrobienia

- [ ] Wersja 1.3.0: test "GPU: sceny 3D do 1 FPS" (`src/aptester-gpu3d.c`). Sprawdzony na llvmpipe w kontenerze i w QEMU; trzeba go sprawdzic na prawdziwych kartach AMD, Intel i NVIDIA (nouveau): obraz przez KMS i w pelnej grafice, czujniki, teselacja, sledzenie promieni, zachowanie przy 1 FPS (limity czasu sterownika).
- [ ] Sceny 3D: przy kilku kartach obraz i renderowanie idzie przez karte z podlaczonym monitorem. Wybor innej karty nie jest dodany.
- [ ] Sprawdzic ISO na prawdziwym komputerze: panel, Monitor, testy i benchmarki.
- [ ] Sprawdzic test VRAM na prawdziwych kartach AMD i Intel oraz na karcie NVIDIA (dziala tylko przez NVK).
- [ ] Sprawdzic AVX-512, GFNI, VPCLMULQDQ i AVX-VNNI na procesorze, ktory je ma. Blad na wszystkich watkach daje na razie status `NIEPEWNE` i nie wplywa na wynik.

## Znane ograniczenia

- Testy QEMU dzialaja przez emulacje TCG, bez karty fizycznej. Usterki RAM, VRAM, dysku i instrukcji sa w nich symulowane. Potwierdzaja logike programu, a nie dzialanie na sprzecie.
- Testy QEMU: przy limicie pamieci kontenera 4000 MB proces QEMU zostal zabity w trybie `gui` (`secureboot` przeszedl), a przy 4600 MB `gui` przeszedl. Dokladne szczytowe zuzycie nie jest zmierzone.
- RAM: bez ECC, pojedynczej kosci albo zakresow adresow z SMBIOS program nie wskaze konkretnej kosci. Trzeba wtedy testowac kosci pojedynczo. Pamieci zajetej przez system test nie sprawdza (do tego Memtest86+).
- VRAM: test wymaga sterownika Vulkan, obejmuje tylko pamiec przydzielona przez sterownik i nie wskazuje konkretnego ukladu. `memtest_vulkan` odrzuca 256 MB jako zbyt maly obszar, a dokladny minimalny rozmiar nie jest sprawdzony.
- Instrukcje: test obejmuje przedstawicieli grup, a nie kazda instrukcje osobno.
- Dyski: testy i benchmarki tylko odczytuja dane.
- Benchmarki nie maja bazy wynikow wzorcowych.
- Sterownik wlasnosciowy NVIDIA nie jest dodany.
- Sceny 3D: sledzenie promieni dziala w shaderach OpenGL 4.3, nie na rdzeniach RT (te wymagalyby Vulkan Ray Tracing). Obciazenie GPU z sysfs podaje tylko amdgpu, dla innych kart jest szacowane z zapytan czasowych OpenGL.

## Wersja 1.4.0 (w toku, 2026-11-10) - NIEZBUDOWANA, NIEPRZETESTOWANA W QEMU

Zrobione w kodzie:
- Test dzwieku: `src/aptester-audio.c` (ALSA: spis, mikser, wyjscia, wejscia, petla THD/THD+N/SNR/pasmo/przesluch/trzaski, PC speaker), `rootfs/usr/local/sbin/aptester-audio-test` (panel, karty ISA). Analiza petli sprawdzona w kontenerze na wtyczkach plikowych ALSA, z symulowanymi usterkami (distortion, dropout, noise, swap) - wykrywa wszystkie.
- Grafika 2D: `src/aptester-gfx2d.c` (KMS i fbdev: info/EDID, obrazy testowe, bufor ramki i vsync, pamiec przez bufory ramki), akcje `2d-*` w `aptester-gpu-test`, benchmark `gpu2d`. Tylko skompilowane, nieuruchomione na obrazie.
- Panel: grupy Grafika 2D / Grafika 3D / Dzwiek, dynamiczne listy urzadzen audio, pozycja "Dzwiek" w Stanie, sekcje Szczegolow, wersja archeo w naglowku.
- Wersja archeo i386 (Debian 12): `build/Dockerfile.i386`, `build.ps1 -Arch i386|all`, `build-iso.sh` z APTESTER_ARCH, `boot/grub-archeo.cfg` (jadro PAE/bez PAE, Memtest ia32, UEFI 32-bit, VESA), znaczniki `[amd64]`/`[i386]` w packages.list, Firefox ESR zamiast Chromium.
- Przeniesienie na 32 bity: aptester-isa (32-bitowe odpowiedniki + nowe grupy CMOV, 3DNow!, CMPXCHG8B), aptester-ramtest (CLFLUSH opcjonalny, --threads), aptester-ram-test (podzial pamieci >2 GiB na procesy), aptester-gpu3d (SDL2/SDL3). Skompilowane i uruchomione w kontenerze i386 i amd64.
- Pozycja menu "grafika VESA" takze w wersji glownej.

Do zrobienia:
- [ ] Dokonczyc `test/run-tests.sh` dla ARCH=i386: zmienna DISK (sda zamiast nvme0n1) w testach dysku i stanu, wybor grup ISA (bez AVX2, inject "MMX:wrong" / "SSE:ill"), pominiecie testow memtest_vulkan, sprawdzenie firefox zamiast chromium w trybie gui, lista narzedzi. Uruchomienie QEMU (sekcja startu) jest juz przerobione.
- [ ] Dodac do run-tests.sh testy dzwieku (HDA, snd-aloop w petli, wstrzykniete usterki przez APTESTER_AUDIO_INJECT, beep, ISA sb16 w archeo) i 2D (bochs/cirrus: info, wzory + zrzut ekranu, bench, vram z --inject-bit).
- [ ] `.\build.ps1 -Arch all`, potem testy QEMU obu wersji; sprawdzic rozmiar ISO archeo (cel: < 700 MB na CD).
- [ ] README: test dzwieku, grafika 2D/3D, wersja archeo (wymagania: i686 z CMOV, Firefox od SSE2 i ~400 MiB RAM, brak memtest_vulkan, Debian 12).

### Stan na koniec dnia 2026-11-10
ISO zbudowane: aptester-1.4.0-amd64.iso (779 MB), aptester-1.4.0-archeo-i386.iso (564 MB, jedno jadro PAE, wyklucznie initrd z squashfs naprawione).
Testy QEMU: glowna gpu 100/100; archeo bios 94/94; archeo gpu 94 + 18 bledow skryptu (SSH za pozno) - skrypt poprawiony, powtorka do zrobienia; archeo gui, archeo uefi, glowna gui i bios - do uruchomienia. Start z forcepae niesprawdzony.
Notatka: C:\Users\Adam\Desktop\APTester-notatka-2026-11-10.txt

### Stan na 2026-11-16
ISO przebudowane 2026-11-16 (poprawki ponizej):
- `aptester-1.4.0-amd64.iso` (780 MB), SHA-256 `0aa92676b08435e4f20d972ff2967a919dd9ee9462f9290c8f80ce46a6a89e3e`
- `aptester-1.4.0-archeo-i386.iso` (565 MB, miesci sie na CD-R), SHA-256 `82125a61951e37cce4b6ae3296da9819d0d56062d8b93ed4e2a1157c88bc6f14`

Testy QEMU na ISO z 2026-11-10 (przed przebudowa):

| Wersja / tryb | Wynik |
|---|---|
| archeo `gpu` | 100/100 (rasdaemon tym razem przeszedl) |
| archeo `bios -Cpu pentium3,-pae` | 95/95: GRUB dodal `forcepae`, jadro "PAE forced!", system wstal |
| archeo `uefi` (UEFI 32-bit) | 79 + 1 niezaliczony: rasdaemon nieaktywny ("Can't open trace_clock") |
| archeo `gui` | 106 + 1 niezaliczony; w rzeczywistosci pelna grafika NIE dzialala (patrz nizej) |

Znalezione i poprawione:
- [x] Archeo: pelna grafika nie startowala. cage/libseat: "Could not activate session: Permission denied" - logind z systemd 252 (Debian 12) wymaga do aktywacji sesji uprawnienia polkit `org.freedesktop.login1.chvt` (systemd 257 w wersji glownej nie). Dodane: `polkitd [i386]` w packages.list i regula `rootfs/etc/polkit-1/rules.d/50-aptester-kiosk.rules`. Monitor zostawal na komunikatach startu; scena 3D szla przez KMS zamiast Wayland (tak samo juz 2026-11-10).
- [x] Testy nie wychwycily tego: "przegladarka dziala" lapalo wiersz polecen samego cage. Teraz sprawdzany jest proces potomny cage, a zrzut monitora musi pokazywac jasny panel (nowy test "monitor pokazuje panel").
- [x] rasdaemon: start przed zamontowaniem tracefs konczy sie kodem 0 i usluga zostaje nieaktywna. Drop-in `rootfs/etc/systemd/system/rasdaemon.service.d/aptester.conf` (After= montowan debugfs/tracefs + czekanie na trace_clock do 60 s).
- [x] test/run-tests.sh: archeo `uefi` nie startowal (CD i dysk na tym samym porcie AHCI q35) - osobne porty ide.0/ide.1.
- [x] test.ps1 `-Cpu <model>` (np. `pentium3,-pae`), logi z przyrostkiem `-cpu-...`; test archeo sprawdza obecnosc/brak `forcepae`.
- [x] Diagnostyka w tescie: przy bledzie sceny 3D przez Wayland zapis `test-<tryb>-gpu3d-wayland.txt`.

Do zrobienia:
- [ ] Testy QEMU na przebudowanych ISO: archeo `gui` (sprawdzic poprawke polkit: "przegladarka dziala", "monitor pokazuje panel", "sceny 3D: pelny ekran przez wayland"), archeo `uefi`, `gpu`, `bios`; glowna `gui`, `bios`, `gpu`. Proba 2026-11-16 przerwana przez brak pamieci RAM (VirtualBox ~17 GB). Testy gui potrzebuja kilku GB wolnej pamieci; uruchamiac co najwyzej dwa naraz.
- [ ] Gdy cage nie moze uruchomic grafiki, nie konczy sie (wisi proces potomny libseat), wiec zapasowy start bez akceleracji w `aptester-gui` sie nie wlacza. Do rozwazenia: limit czasu na pojawienie sie gniazda Wayland.
- [ ] Prawdziwy sprzet: dzwiek w petli kablem, obrazy 2D na monitorze, stary komputer z plyty CD (takze Pentium M z forcepae).

### Stan na 2026-11-19 (praca przerwana 17:57)
ISO przebudowane 2026-11-19 17:25:
- `aptester-1.4.0-amd64.iso` (780 MB), SHA-256 `f6fee4058857559119ef36626e724f93e878e59cb848ba7c0df74c90a1c720c5`
- `aptester-1.4.0-archeo-i386.iso` (569 MB, miesci sie na CD-R), SHA-256 `28b7e163c49c47431745ca00fe55f4a376f7020de28242e584159dbbbd2b7d24`

Zrobione:
- [x] Archeo: wlroots 0.15.1 wymaga od sterownika DRM "PRIME import" (brak w bochs-drm/QEMU std, ast, vboxvideo). Zapasowy start przez X11: `aptester-gui` -> `xinit` + `aptester-x11-session` (matchbox-window-manager), `rootfs/etc/X11/xorg.conf.d/00-aptester.conf`; pakiety xserver-xorg-core, xserver-xorg-input-libinput, xinit, xauth, matchbox-window-manager `[i386]`.
- [x] Archeo: `xwayland [i386]` - cage 0.1.4 bez Xwayland konczy sie bledem "Cannot create XWayland server" na kazdej karcie.
- [x] `aptester-gui`: zapasowy cage bez `exec` (cage czekal w wait4 na potomka sd-pam i wisial) - stary punkt "cage nie konczy sie" rozwiazany.
- [x] rasdaemon: drop-in czeka na `/sys/kernel/debug/tracing/trace_clock`, Restart=on-success, max 5 prob.
- [x] `aptester-bench ram`: `mbw` mial stale 2 x 512 MiB; na archeo z przegladarka OOM-killer zawieszal system. Teraz rozmiar tablicy = 1/4 MemAvailable (8-512 MiB).
- [x] test.ps1: opcje `-Vga <karta>` i `-Diag <skrypt.sh>`.

Testy QEMU na ISO z 17:25:

| Wersja / tryb | Wynik |
|---|---|
| archeo `gui` (karta std, X11) | 108/108 |
| archeo `gui -Vga cirrus` (Wayland) | 103 + 5 niezaliczonych - wszystkie przez segfaulty (nizej); benchmark RAM juz przechodzi |
| archeo `uefi` (2026-11-24) | 79/79 |
| archeo `gpu` (2026-11-24) | 101/101 (rasdaemon OK; wczesniejszy blad trace_clock byl losowy) |
| archeo `bios` (2026-11-25) | 95/95 (1. przebieg: 94 + 1 - skanowanie Wi-Fi, losowo; test poprawiony, nizej) |
| glowna `gui` (2026-11-25) | 107/107 |
| glowna `bios` (2026-11-25) | 94/94 |
| glowna `gpu` (2026-11-25) | 100/100 |
| glowna `gui -Vga cirrus` (2026-11-25) | 107/107, 0 segfaultow (Wayland) |

Na ISO z 2026-11-19 14:02 (bez poprawek mbw/xwayland) zaliczone: archeo `gui -Vga virtio`, archeo `uefi`.

Do zrobienia:
- [x] Testy na ISO z 17:25: wszystkie tryby archeo i glownej zaliczone (tabela wyzej, wyniki w `dist\test-logs\out-*.txt`).
- [x] `test/run-tests.sh` (Wi-Fi): skanowanie do 3 prob co 5 s (hostapd pod wolna emulacja moze jeszcze nie nadawac); przy bledzie wypisuje odpowiedz panelu, log hostapd i `iw dev`. Poprawka testu, ISO bez zmian.
- [ ] DO DECYZJI - segfaulty przy karcie cirrus + pelna grafika (tylko archeo): losowe procesy (bash, smartctl/libc, aptester-gpu3d), losowe adresy; 3 przebiegi: 664 (X11) / 0 (przerwany przez OOM) / 3 (Wayland). Archeo na kartach std i virtio oraz tryb `gpu` na cirrus (bez kompozytora): 0. Wersja glowna `gui -Vga cirrus`: 0 segfaultow, 107/107 -> nie sama emulacja cirrus w QEMU, tylko cos w archeo (jadro 6.1, i386, wlroots 0.15/Xorg z Debiana 12) - dokladnie nie potwierdzone. Sterownik `cirrus` jadra obsluguje tylko karte emulowana przez QEMU, wiec dotyczy to wylacznie maszyn wirtualnych, nie prawdziwych kart Cirrus Logic. Mozliwosci: (a) zostawic jako znane ograniczenie (README), (b) w `aptester-gui` w archeo nie startowac pelnej grafiki na sterowniku cirrus (konsola + panel przez siec) - wymaga przebudowy ISO archeo i dostosowania testu `gui -Vga cirrus`. Logi: `dist\test-logs\test-archeo-gui-vga-cirrus-serial.log`, `dist\test-logs\iso-2026-11-19-1400\`, `dist\test-logs\iso-2026-11-19-1640\`, `dist\test-logs\out-glowna-gui-vga-cirrus.txt`.
- [x] README: zapasowa grafika X11 w archeo, ograniczenie PRIME, opcje `-Vga`/`-Cpu`/`-Diag` (2026-11-25).

## Kontrola i naprawa systemu (2026-12-07) - wersja 1.5.0

Zrobione: `rootfs/usr/local/sbin/aptester-system-check`, `rootfs/usr/local/lib/aptester/syscheck/`, grupa "System" w panelu (kontrola, naprawa, nosniki), pakiety w `build/packages.list`, README.
Test na obrazach dyskow w kontenerze (`.\test-syscheck.ps1`, `.\test-syscheck.ps1 -Debian12`): 69/69 na Debianie 13 i 12. Logi w `dist\test-logs\syscheck`, `dist\test-logs\syscheck-bookworm`.

ISO 1.5.0 (zbudowane 2026-12-07):

| Plik | Rozmiar | SHA-256 |
|---|---|---|
| `aptester-1.5.0-amd64.iso` | 793 MB | `d07326809a50600141dd0033a12eff1f86b49d2d456823abfd99612d93bd30cf` |
| `aptester-1.5.0-archeo-i386.iso` | 580 MB (miesci sie na CD) | `bbf537f9e20afbc6c989d0521acb9410ebab219e9c81190346f63e97ebc5b45c` |

Testy QEMU (`.\test.ps1`), wszystko zaliczone: glowna `bios`, `uefi`, `gpu`, `gui`, `secureboot`, `direct`; archeo `bios`, `uefi`, `gpu`, `gui`. Logi `dist\test-logs\out-1.5.0-*.txt`.

Poprawki znalezione w QEMU (testy w kontenerze ich nie pokazaly):
- Jadro nie uzywa zapasowego GPT: przy zniszczonym glownym naglowku partycje nie maja urzadzen /dev. Sektory rozruchowe sprawdzane sa wtedy przez odczyt z dysku, a naprawa idzie w dwoch przebiegach (tablica partycji, ponowna kontrola, reszta).
- Dysk i partycje maja osobne bufory jadra: `Disk.flush()` (BLKFLSBUF) przy otwarciu, po kazdym zapisie i po ponownym odczycie tablicy.
- Test QEMU: sektor NTFS niszczony przed GPT (po zapisie GPT udev usuwa partycje i `dd` tworzyl zwykly plik w /dev).

Do zrobienia:
- [ ] Sprawdzic na prawdziwych dyskach z Windows 10 i 11 (UEFI i BIOS), Ubuntu i Debianem, z prawdziwymi nosnikami (ISO Microsoft z UDF, install.esd z Media Creation Tool, ISO Ubuntu live z squashfs) i z BitLockerem (system tylko wykrywa i zglasza, nie odszyfrowuje).
- [ ] Format blobu urzadzenia w BCD (elementy 11000001/21000001: GUID partycji przy GPT, podpis dysku + przesuniecie przy MBR) jest przyjety z dokumentacji nieoficjalnej i sprawdzony tylko na BCD z `Windows\Boot\DVD` oraz na wygenerowanych w tescie. Potwierdzic na BCD z zainstalowanych systemow.
- [ ] Windows 10: test uzywa plikow z Windows 11 22H2 tego komputera; sciezki plikow i katalogow podpisow Windows 10 nie sa sprawdzone na prawdziwym systemie.
- [ ] Wpis NVRAM (efibootmgr) i grub-install w chroot sa sprawdzone tylko w planie, nie na prawdziwym firmware.

Znane ograniczenia:
- BCD nie da sie odtworzyc z Linuksa: przy uszkodzonym BCD wynik podaje `bcdboot C:\Windows` z nosnika Windows.
- Kod rozruchowy woluminu NTFS (BIOS) kopiowany jest tylko z innego woluminu NTFS z kodem BOOTMGR; bez wzorca wynik podaje `bootsect /nt60`.
- Pliki Windows w innej wersji niz zapisana w katalogach podpisow systemu kopiowane sa tylko za zgoda (ustawienie "pliki spoza katalogow podpisow").
