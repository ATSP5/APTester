# APTester

[English](README.md) | **Polski**

Bootowalny system (Linux, Debian 13) do diagnozy podzespołów PC. Działa z pendrive'a, niczego nie instaluje na komputerze i można go obsługiwać przez sieć, także gdy monitor nie pokazuje obrazu.

## Budowanie

Wymagany Docker Desktop.

```powershell
.\build.ps1                      # hasło domyślne: aptester
.\build.ps1 -Password "moje"     # własne hasło
```

Wynik: `dist\aptester-<wersja>-amd64.iso`.

Wersja archeo dla komputerów 32-bitowych (opis w rozdziale [Wersja archeo](#wersja-archeo-32-bit)):

```powershell
.\build.ps1 -Arch i386          # dist\aptester-<wersja>-archeo-i386.iso
.\build.ps1 -Arch all           # obie wersje
```

## Wgrywanie na pendrive

Pendrive zostanie w całości nadpisany.

- **Rufus:** wybierz ISO, a gdy program zapyta o tryb zapisu, wybierz **DD**.
- **balenaEtcher:** wybierz ISO i pendrive.
- **Linux:** `sudo dd if=aptester-*.iso of=/dev/sdX bs=4M status=progress conv=fsync`

Obraz uruchamia się w trybie BIOS i UEFI, także przy włączonym Secure Boot.

### Maszyna wirtualna

Wersja główna jest 64-bitowa. W VirtualBox ustaw typ `Other/Unknown (64-bit)` albo `Debian (64-bit)`, a dla wersji archeo `Debian (32-bit)`. Aby skanery w sieci widziały maszynę, ustaw kartę sieciową na **mostkowaną**: w trybie NAT jest ona ukryta przed siecią.

## Użycie

1. Podłącz komputer kablem Ethernet do sieci lub wprost do laptopa.
2. Uruchom komputer z pendrive'a. Menu wybierze domyślną pozycję po 5 sekundach.
3. Znajdź komputer w skanerze sieci albo otwórz `http://aptester.local/`.

Adres IP i nazwę komputera zobaczysz też na jego monitorze, jeśli działa.

### Logowanie

| Pole | Wartość |
|---|---|
| Użytkownik | `root` |
| Hasło | `aptester` (lub ustawione przez `.\build.ps1 -Password`) |

Te same dane działają w panelu WWW, SSH i terminalu w przeglądarce. Przeglądarka pokaże przy logowaniu ostrzeżenie o braku prywatności, bo panel używa HTTP bez szyfrowania.

### Diagnoza krok po kroku

1. **Sprawdź zakładkę Stan.** Przejrzyj listę podzespołów i zacznij od pozycji `AWARIA` i `UWAGA`.
2. **Uruchom testy w zakładce Testy.** Wyniki widać na bieżąco, a test można przerwać. Testy dysku działają na dysku wybranym z listy.
3. **Sprawdź szczegóły.** Zakładka Szczegóły pokazuje m.in. spis sprzętu, dane SMART, czujniki i błędy jądra.
4. **Zapisz wyniki.** Przycisk **Pobierz pełny raport** w zakładce Stan zapisuje plik JSON ze stanem sprzętu, wynikami testów i dziennikami. Po wyłączeniu komputera wyniki znikają, bo system niczego nie zapisuje na dyskach.
5. **Wyłącz komputer.** Użyj przycisków w zakładce **Dostęp** albo wpisz `poweroff` lub `reboot` w konsoli.

### Pozycje menu startowego

| Pozycja | Na monitorze | Sterowniki GPU |
|---|---|---|
| **Sieć + bezpieczny tryb GPU** (domyślna) | stan komputera i konsola | ładowane dopiero przez test GPU |
| **Pełna grafika** | panel WWW bez logowania, z terminalem; **Terminal → Przełącz na konsolę** pokazuje konsolę, a `chvt 7` wraca do panelu | ładowane od startu |
| **Grafika VESA** | jak domyślna, ale z trybem graficznym VESA (BIOS) lub GOP (UEFI) od startu: obraz dla testów 2D na kartach bez sterownika | nieładowane |
| **Tryb awaryjny** | stan komputera i konsola; start z `nomodeset`, bez APIC, IOMMU i oszczędzania energii PCIe | nie działają przez `nomodeset` |
| **Wczytaj do RAM** | jak domyślna, ale pendrive można wyjąć po starcie | ładowane dopiero przez test GPU |
| **Memtest86+** | osobny test RAM, bez Linuksa i bez sieci; przy Secure Boot może się nie uruchomić | nie dotyczy |

Jeśli w pełnej grafice interfejs nie wystartuje, na monitorze zostaje konsola, a dostęp przez sieć dalej działa.

### Konsola

Polecenia wpiszesz od razu na monitorze, pod stanem komputera, w SSH, w zakładce **Terminal** panelu albo na porcie COM.

### Port COM

| Parametr | Wartość |
|---|---|
| Parametry | 115200 8N1, bez kontroli przepływu |
| Porty na płycie | wszystkie wykryte (`ttyS*`) |
| Konwertery USB | `ttyUSB*` i `ttyACM*`, np. FTDI, CP210x, CH340, PL2303, także podłączone po starcie |
| Logowanie | automatyczne, bez hasła |

Na drugim komputerze użyj np. PuTTY (tryb Serial, 115200). Po połączeniu naciśnij Enter. Na `ttyS0` widać też komunikaty jądra, które mogą przeplatać się z wpisywanymi poleceniami. Wyłączysz je poleceniem `dmesg -n 1`, ale wyłączy to także netconsole.

Połączenie dwóch komputerów przez port COM wymaga kabla null-modem.

### Wi-Fi

W konsoli lub na porcie COM wpisz `wifi`, wybierz sieć, podaj hasło i wybierz DHCP albo stały adres. To samo zrobisz w zakładce **Sieć** panelu.

Bez menu:

```bash
wifi status
wifi scan
echo 'haslo' | wifi connect "Nazwa sieci"
echo 'haslo' | wifi connect "Nazwa sieci" --ip 192.168.1.50/24 --gateway 192.168.1.1 --dns 192.168.1.1
wifi disconnect
```

- Ustawienia działają do wyłączenia komputera i trzeba je podać po każdym starcie.
- Hasła nie da się podać bez monitora, sieci i portu COM. Taki komputer wymaga przejściówki USB-Ethernet.
- Przy Wi-Fi netconsole zwykle nie działa, więc po zawieszeniu jądra komunikaty mogą nie dotrzeć przez sieć.

Statusy podzespołów:

| Status | Znaczenie |
|---|---|
| `OK` | nie wykryto problemu |
| `UWAGA` | warto sprawdzić, np. wysoka temperatura, błędy w dzienniku albo ograniczone łącze PCIe |
| `AWARIA` | wykryto poważny błąd, np. SMART zgłasza awarię albo karta nie odpowiada |
| `INFO` | brak oceny, np. dysk nie udostępnia danych SMART |

Status `OK` oznacza tylko, że ta szybka kontrola nie znalazła problemu. Dopiero testy obciążają sprzęt.

Zakładka **Monitor** pokazuje na żywo obciążenie każdego wątku, taktowanie, moc procesora (jeśli jest czujnik), RAM, dyski, sieć, karty graficzne, temperatury i wentylatory.

Testy w panelu:

| Test | Co robi | Czas |
|---|---|---|
| CPU: pełny test | instrukcje na każdym wątku, potem obciążenie; temperatura, taktowanie, ograniczenia termiczne, błędy MCE | ok. 5 min |
| CPU: instrukcje na każdym wątku | wykonuje każdą grupę instrukcji i porównuje wynik z obliczeniem referencyjnym | ok. 1 min |
| RAM: szybkie obciążenie | obciąża 80% pamięci i weryfikuje dane | 2 min |
| RAM: pełny test z adresami błędów | 10 wzorców w 2 przebiegach; adresy fizyczne, uszkodzone bity, wskazówka o kości | minuty do godzin |
| GPU 2D: wyjścia, monitory i tryby | złącza, stan podłączenia, nazwa monitora z EDID, tryby obrazu | kilka sekund |
| GPU 2D: obrazy testowe na monitorze | pasy, pełne kolory, gradienty, szachownica 1 px, siatka z ramką, ruchomy pas | ok. 1 min |
| GPU 2D: bufor ramki i odświeżanie | zapis, odczyt i kopiowanie w pamięci obrazu, wypełnianie, pełne przerysowanie, zmierzone odświeżanie i opuszczone klatki | ok. 30 s |
| GPU 2D: pamięć przez bufory ramki | wzorce w buforach obrazu, przesunięcia i bity błędów; VRAM także starych kart bez Vulkana | sekundy do minut |
| GPU 3D: sterownik i renderowanie | ładuje sterownik i uruchamia `glmark2` | kilka minut |
| GPU: pamięć VRAM | `memtest_vulkan`: zapis i odczyt pamięci karty, adresy i bity błędów | 6 min na kartę |
| GPU 3D: obciążenie | długie renderowanie; temperatura, moc, błędy sterownika | 10 min |
| GPU 3D: sceny do 1 FPS | sceny na monitorze od sześcianu do tysięcy obiektów, z wybranymi ustawieniami; FPS, obciążenie GPU, VRAM, temperatury, wierzchołki | od kilku do kilkudziesięciu minut |
| Dźwięk: karty, kodeki i gniazda | karty, kodeki, urządzenia odtwarzania i nagrywania, formaty, stan gniazd, monitory HDMI z dźwiękiem, błędy kodeka | kilka sekund |
| Dźwięk: wyjścia | sygnał kolejno na każdym kanale każdego wyjścia; błędy karty, przerwy, zegar karty | kilka sekund na kanał |
| Dźwięk: wejścia | poziom, szum, składowa stała, przydźwięk 50/60 Hz, przester, cyfrowa cisza, zablokowane bity | kilka sekund na wejście |
| Dźwięk: jakość w pętli | wyjście → kabel → wejście: THD, THD+N, SNR, pasmo, przesłuch, zamiana kanałów, trzaski, opóźnienie | ok. 15 s |
| Dźwięk: głośniczek systemowy | 5 tonów na PC speakerze | 3 s |
| Dysk: autotest SMART | krótki lub pełny autotest dysku | od kilku minut do godzin |
| Dysk: prędkość odczytu | mierzy odczyt sekwencyjny | 30 s |
| Dysk: obciążenie odczytem | losowy odczyt z dużą kolejką; opóźnienia i błędy I/O | 2 min |
| Dysk: skan powierzchni | czyta cały dysk i podaje numery uszkodzonych LBA | zależnie od dysku, nawet godziny |
| System: kontrola dysku, rozruchu i plików | tablica partycji, sektory rozruchowe, systemy plików, rozruch BIOS/UEFI i pliki systemowe Windows 10/11, Debiana i Ubuntu; bez zapisu | od 1 do kilkunastu minut |
| System: naprawa z nośnika instalacyjnego | plan albo naprawa automatyczna: kopiuje brakujące i uszkodzone pliki z nośnika, odtwarza sektory rozruchowe i pliki rozruchowe | kilka minut |
| System: wyszukaj nośniki instalacyjne | szuka pendrive'ów, płyt i plików ISO z Windows, Debianem i Ubuntu | kilkanaście sekund |
| LAN: łącze, błędy, utrata pakietów | prędkość łącza, autotest karty, utrata pakietów, liczniki błędów, obciążenie przez `iperf3` | ok. 1 min |
| Benchmarki: CPU, RAM, GPU 3D i VRAM, grafika 2D, dysk, LAN | wyniki liczbowe do porównań | od 1 do kilku minut |

### Kontrola i naprawa systemu na dysku

Grupa **System** w panelu sprawdza zainstalowany system bez jego uruchamiania. Obsługuje Windows 10, Windows 11, Debiana i Ubuntu. Wybierz dysk z systemem i uruchom **System: kontrola**. Kontrola niczego nie zapisuje.

Co sprawdza:

- **Tablica partycji.** MBR i rozszerzone (EBR), GPT z sumami CRC32 nagłówka i wpisów oraz kopią zapasową na końcu dysku, kod rozruchowy w MBR.
- **Sektory rozruchowe.** NTFS (BPB, kopia na końcu woluminu, pole „hidden sectors”, rodzaj kodu rozruchowego) i FAT32 (kopia w sektorze 6, FSInfo). System plików ze zniszczonym sektorem 0 rozpoznaje po kopii.
- **Systemy plików.** `ntfsfix -n`, `fsck.fat -n`, `e2fsck -n`, `xfs_repair -n`, `btrfs check`, wszystko bez zapisu.
- **Windows.** Pliki rejestru (budowa, sumy kontrolne), krytyczne pliki systemowe i sterowniki startowe z rejestru. Każdy plik porównuje z katalogami podpisów (`CatRoot`) samego systemu, więc wykrywa zmianę choćby jednego bajtu. Poziom **Pełna** sprawdza wszystkie pliki z `System32`.
- **Rozruch Windows.** Pliki na partycji EFI (`bootmgfw.efi`, `bootx64.efi`), BCD i to, czy wskazuje właściwą partycję, `bootmgr` i kod MBR przy BIOS, wpisy NVRAM UEFI.
- **Debian i Ubuntu.** Sumy MD5 plików pakietów podstawowych i rozruchowych z bazy `dpkg` (poziom **Pełna**: wszystkich pakietów), dowiązania bibliotek, jądro, initrd, `modules.dep`, `grub.cfg` (UUID i jądra), GRUB w MBR i na partycji EFI, `/etc/fstab`. Pomija dokumentację i tłumaczenia wyłączone regułami `path-exclude` dpkg.

Wynik wymienia każdy uszkodzony lub brakujący plik z nazwą i powodem.

**Naprawa.** Podłącz nośnik instalacyjny tego samego systemu: pendrive, płytę albo dysk z plikiem ISO (w katalogu głównym lub do dwóch poziomów niżej). Uruchom **System: wyszukaj nośniki**, a potem **System: naprawa**. Tryby:

- **Automatyczny.** Wyszukuje na nośniku brakujące i uszkodzone pliki i kopiuje je na dysk, a potem ponownie sprawdza system.
- **Tylko plan.** Pokazuje, co zostałoby zrobione, bez zapisu.

Co naprawia:

- Odtwarza GPT z kopii zapasowej i sektory rozruchowe NTFS/FAT32 z ich kopii.
- Poprawia pole „hidden sectors” i zapisuje standardowy kod MBR.
- Uruchamia naprawę systemu plików.
- Kopiuje pliki Windows z `install.wim`/`install.esd` nośnika albo z `WinSxS` naprawianego systemu.
  - Plik trafia na dysk tylko wtedy, gdy jego skrót jest w katalogach podpisów naprawianego systemu, czyli jest to dokładnie ta wersja, której system oczekuje.
  - Inną wersję skopiuje dopiero po zaznaczeniu takiej zgody w ustawieniach.
- Przywraca rejestr z `RegBack` i pliki rozruchowe z `Windows\Boot` (tak jak `bcdboot`, bez BCD).
- Pliki pakietów Debiana i Ubuntu przywraca z plików `.deb` na nośniku lub w `/var/cache/apt/archives` (ta sama wersja, zgodna suma MD5) albo z obrazu squashfs nośnika live.
- W razie potrzeby uruchamia `update-initramfs`, `update-grub` i `grub-install`.

Każdy zastąpiony plik trafia najpierw do kopii: `APTester-backup` na partycji Windows, `/var/backups/aptester` w Linuksie.

Gdy czegoś nie da się naprawić, wynik pokazuje komunikat **BRAK NAPRAWY** i podsumowanie **Co dalej** z konkretnym poleceniem. Przykłady:

- Na nośniku nie ma pliku w tej wersji.
- BCD jest uszkodzony. Z Linuksa nie da się go odtworzyć, więc komunikat podaje polecenie `bcdboot`.
- Brakuje wzorca kodu rozruchowego NTFS. Komunikat podaje polecenie `bootsect /nt60`.

Windows wyłączony z szybkim uruchamianiem (hibernacją) można sprawdzić, ale naprawa wymaga zgody na usunięcie stanu hibernacji. Bez tej zgody wynik prosi o pełne wyłączenie Windows (`shutdown /s /t 0`).

Z konsoli:

```bash
aptester-system-check scan /dev/sda --level=full
aptester-system-check repair /dev/sda --mode=plan
aptester-system-check repair /dev/sda --mode=auto --media=auto --scope=all
aptester-system-check media
```

Stan podzespołów pokazuje też zużycie dysku, liczbę godzin pracy, ilość zapisanych danych, liczbę kości w gniazdach i liczniki ECC każdej kości.

W maszynie wirtualnej część wyników nie mówi nic o prawdziwym sprzęcie. Test GPU kończy się tam błędem, gdy wirtualna karta nie ma sprzętowego 3D, a dyski zwykle nie mają prawdziwych danych SMART.

### Jak znaleźć uszkodzony podzespół

**RAM.** Uruchom **RAM: pełny test z adresami błędów**. Wynik podaje adresy fizyczne, numery uszkodzonych bitów i to, czy ten sam adres zawodzi na różnych rdzeniach. Na tej podstawie odróżnia uszkodzenie komórek od problemu z taktowaniem, napięciem lub rdzeniem.

Kość da się wskazać programowo tylko w trzech przypadkach: pamięć ma ECC, zainstalowana jest jedna kość albo BIOS podaje zakresy adresów kości. W pozostałych program opisuje procedurę: zostaw jedną kość i powtórz test dla każdej kolejno. Test nie sprawdza pamięci zajętej przez sam system, dlatego wynik bez błędów warto potwierdzić w Memtest86+ z menu startowego.

**VRAM.** Uruchom **GPU: pamięć VRAM**. Wynik podaje zakresy adresów i bity z błędami. Stałe adresy wskazują zwykle uszkodzony układ, a zmienne przegrzewanie, podkręcanie lub zasilanie. Numeru układu na karcie nie da się ustalić, a test obejmuje tylko pamięć przydzieloną przez sterownik, zwykle większość VRAM. Karty bez sterownika Vulkan dostają błąd z tym opisem, a nie wynik OK.

**Instrukcje CPU.** Spis obsługiwanych instrukcji jest w **Szczegóły → Instrukcje procesora**. Test wykonuje około 50 grup, m.in. x87, SSE, AVX, AVX2, AVX-512, FMA, BMI, AES, SHA, RDRAND. Wynik wskazuje wątek i rdzeń, na którym instrukcja daje zły wynik albo jest odrzucana. Test nie wykonuje wszystkich instrukcji, tylko przedstawicieli grup, więc rzadka usterka jednej instrukcji może go ominąć.

Grupy AVX-512, GFNI, VPCLMULQDQ i AVX-VNNI nie były sprawdzone na procesorze z tymi instrukcjami. Jeśli zły wynik pojawi się na wszystkich wątkach naraz, test oznaczy je jako `NIEPEWNE` i nie wliczy do wyniku, bo może to być błąd samego testu. Błąd tylko na części wątków albo wyjątek procesora to zwykły `BLAD`.

**Dyski.** Skan powierzchni podaje numery uszkodzonych LBA. Testy nie mierzą zapisu, bo wymagałoby to nadpisania danych.

**LAN.** Test działa w pełni z drugim komputerem, na którym uruchomisz `iperf3 -s`: podaj jego adres w panelu. Bez niego sprawdza łącze, utratę pakietów i liczniki. **Prędkość LAN z tej przeglądarki** nie wymaga niczego po drugiej stronie, ale daje tylko dolną granicę.

### Grafika 2D i 3D

Testy grafiki są podzielone na dwie grupy, bo sprawdzają co innego:

- **Grafika 2D** to obraz na monitorze i pamięć obrazu: złącza, EDID, tryby, wierne kolory, ostrość, geometria, odświeżanie i przepustowość bufora ramki. Działa na każdej karcie, która daje obraz: przez sterownik karty (KMS) albo przez tryb VESA lub UEFI. Nie wymaga OpenGL, więc sprawdzi też kartę z uszkodzonym układem 3D albo starą kartę bez sterownika 3D.
- **Grafika 3D** to renderowanie przez OpenGL i Vulkan: `glmark2`, obciążenie, sceny 3D i VRAM przez Vulkan.

W teście 2D wybierasz, czy załadować sterownik karty, czy zostać przy obrazie z firmware. Dla kart bez sterownika KMS (stare S3, Matrox, SiS, Trident, 3dfx) uruchom komputer z pozycji **Grafika VESA**.

Obrazy testowe pokazują się na monitorze badanego komputera. Spacja przechodzi dalej, `Esc` kończy, `H` ukrywa napisy. Ocena obrazu należy do Ciebie, bo program nie widzi monitora:

| Obraz | Co sprawdzasz |
|---|---|
| pasy kolorów i skala szarości | czystość kolorów, brak kanału koloru (uszkodzony kabel VGA) |
| biały, czarny, czerwony, zielony, niebieski | martwe i świecące piksele, prześwity podświetlenia |
| gradienty | pasy w przejściach: matryca 6-bit albo tryb 16-bit |
| szachownica 1, 2 i 4 px | ostrość; rozmycie oznacza rozdzielczość inną niż natywna albo skalowanie |
| siatka, okrąg i czerwona ramka | overscan (ramka ma być cała widoczna) i geometria, ważna przy monitorach CRT |
| ruchomy pas | smugi, duchy i rozrywanie obrazu |

Test pamięci przez bufory ramki sprawdza prawdziwą VRAM tylko na kartach z własną pamięcią, która jest dostępna przez bufory obrazu (`radeon`, `amdgpu`, `nouveau`, `mgag200`, `ast`, bufor ramki VESA). Karty zintegrowane i `simpledrm` trzymają bufory w RAM, co wynik wyraźnie zaznacza. Przyspieszenia 2D starych kart (blittera) używają tylko sterowniki X11, więc nie jest ono mierzone.

### Dźwięk

Testy działają wprost na ALSA, bez serwera dźwięku, więc widzą każde urządzenie karty: wyjścia analogowe, słuchawki, HDMI i DisplayPort, S/PDIF, karty USB, mikrofony i wejścia liniowe. Przed testem mikser karty jest ustawiany tak: wyjścia włączone na 0 dB, nagrywanie włączone, bez podbicia mikrofonu i bez analogowego przelotu wejść na wyjścia.

- **Wyjścia:** każdy kanał gra inną wysokością dźwięku, więc po samym brzmieniu słychać, który gra. Możesz też wybrać głos z nazwą kanału, przemiatanie albo szum różowy. Program wykrywa błędy karty, przerwy w strumieniu i odchyłkę zegara, ale czy dźwięk słychać, oceniasz słuchem.
- **Wejścia:** z niczym niepodłączonym wejście powinno dawać cichy szum. Cyfrowa cisza (same zera) wskazuje wyciszenie albo niedziałający kodek, a zablokowany bit próbek wskazuje uszkodzony przetwornik.
- **Jakość w pętli:** połącz kablem jack 3,5 mm stereo wyjście (zielone) z wejściem liniowym (niebieskim). Program mierzy zniekształcenia, szum, pasmo 20 Hz – 20 kHz, przesłuch i zamianę kanałów, trzaski i przerwy oraz różnicę zegarów kart. Wyniki trafiają do pliku JSON i do pełnego raportu. Wariant „głośnik → mikrofon” sprawdza tylko, czy dźwięk dociera, bo wynik zależy od głośników i pomieszczenia.

| Wynik pętli kablem | Dobra karta | UWAGA | AWARIA |
|---|---|---|---|
| THD+N | poniżej 0,01% | ponad 0,01% | ponad 10% |
| SNR | ponad 80 dB | poniżej 60 dB | poniżej 40 dB |
| odchylenie pasma 100 Hz – 10 kHz | poniżej 1 dB | ponad 3 dB | ponad 6 dB |
| trzaski i przerwy | 0 | | 1 lub więcej |

Wejście mikrofonowe ma inną czułość i często jest mono, więc z nim wyniki będą gorsze. Bluetooth nie jest obsługiwany.

### Sceny 3D na monitorze

Test **GPU: sceny 3D do 1 FPS** rysuje na monitorze badanego komputera coraz trudniejszą scenę z oświetleniem: sześcian, czajnik, czaszkę, a potem coraz więcej ich kopii (2, 4, 8 i dalej). Każdy etap trwa ustawiony czas. Test kończy się, gdy średni FPS etapu spadnie do 1, po limicie czasu albo po przerwaniu.

Przed startem w panelu wybierasz:

| Ustawienie | Wartości | Tryb |
|---|---|---|
| Renderowanie | rasteryzacja, rasteryzacja + śledzenie promieni, śledzenie ścieżek | wszystkie |
| Rozdzielczość i skala renderowania | jak ekran do 3840×2160; skala 50–200%, powyżej 100% to SSAA | wszystkie |
| Antyaliasing MSAA | wyłączony, 2×–16× | rasteryzacja, promienie |
| Teselacja | wyłączona, 2–64 (krzywe trójkąty PN z przemieszczeniem powierzchni) | rasteryzacja, promienie |
| Cienie | mapa 1024–8192 z wygładzaniem do 7×7 | rasteryzacja |
| Okluzja otoczenia | SSAO 8–64 próbek; w trybie promieni RTAO 1–16 promieni | rasteryzacja, promienie |
| Światła punktowe | 0–32 | wszystkie |
| Próbki na piksel, odbicia | 1–16 próbek, 1–8 odbić; cienie i odbicia lustrzane promieniami | promienie, ścieżki |
| Gęstość siatek, czas etapu, limit czasu | | wszystkie |

Śledzenie promieni i ścieżek działa w shaderach obliczeniowych OpenGL 4.3 z dwupoziomowym BVH, więc na każdej karcie z OpenGL 4.3, także bez rdzeni RT. Nie mierzy więc wydajności samych rdzeni RT. W tych trybach koszt rośnie z liczbą obiektów wolno, dlatego gdy kolejny etap obniża FPS o mniej niż 30%, test podwaja liczbę próbek na piksel (opcja „Więcej próbek, gdy FPS nie spada”). Karta z OpenGL 3.3 przechodzi test w samej rasteryzacji, bez teselacji.

Obraz:

- **Tryb domyślny:** pełny ekran przez KMS, na wolnej konsoli 8. Po teście monitor wraca do konsoli 1.
- **Pełna grafika:** okno nad panelem na monitorze. Po teście wraca panel.
- **Bez monitora:** test renderuje poza ekranem i mierzy dalej. Wynik zawiera wtedy uwagę o braku obrazu.

Na monitorze widać etap, liczbę wierzchołków i trójkątów, FPS, czas klatki na GPU, obciążenie, VRAM, temperatury, moc i taktowanie. `Esc` na klawiaturze badanego komputera przerywa test, `H` ukrywa napisy. FPS liczy tylko renderowanie: obraz trafia na monitor najwyżej 30 razy na sekundę i bez synchronizacji pionowej, więc monitor nie ogranicza wyniku.

Pomiary pochodzą z `sysfs` sterownika: obciążenie i VRAM podaje `amdgpu`, temperatury i moc czujniki `hwmon` karty, a taktowanie `amdgpu` i `i915`. Gdy sterownik nie podaje obciążenia, test szacuje je z czasu pracy GPU (zapytania czasowe OpenGL) i oznacza jako szacunek. Gdy nie podaje VRAM, test odczytuje go z rozszerzenia `GL_NVX_gpu_memory_info`, jeśli karta je ma.

Po teście w karcie zadania są przyciski **Pobierz JSON** i **Pobierz CSV**. Plik JSON zawiera wszystkie ustawienia, kartę i sterownik, liczbę wierzchołków i trójkątów każdego etapu (także zmierzoną przez GPU po teselacji), FPS, czasy klatek, obciążenie, VRAM, temperatury, moc oraz próbki co 0,5 s. CSV zawiera same próbki. Wyniki trafiają też do pełnego raportu, ale tylko do wyłączenia komputera.

Karta przegrzana powyżej 105 °C kończy test z błędem. Test w maszynie wirtualnej bez sprzętowego 3D kończy się uwagą o renderowaniu programowym.

### Benchmarki

Wyniki służą do porównań między komputerami oraz przed i po naprawie. Program nie ma bazy wyników wzorcowych. Liczby z `glmark2` dla kart NVIDIA nie odpowiadają wydajności ze sterownikiem producenta.

### Jak komputer widać w sieci

Nazwa to `APTESTER-XXXXXX`, gdzie `XXXXXX` to końcówka adresu MAC karty sieciowej.

| Mechanizm | Kto z niego korzysta | Co widać |
|---|---|---|
| Nazwa wysyłana w DHCP | router, Fing, nmap (przez DNS routera) | `APTESTER-XXXXXX` |
| NetBIOS | Advanced IP Scanner, Angry IP Scanner, `nmap --script nbstat` | `APTESTER-XXXXXX` |
| mDNS | przeglądarka, Fing, `avahi-browse` | `aptester.local` (kolejny komputer: `aptester-2.local`) |
| WS-Discovery | Sieć w Eksploratorze Windows | `APTESTER-XXXXXX` |
| LLMNR | `ping APTESTER-XXXXXX` w Windows | adres IP |
| Tytuł strony HTTP | `nmap --script http-title` | `APTester - diagnostyka PC` |

Bez serwera DHCP, np. przy kablu wprost do laptopa, system sam przydziela sobie adres `169.254.x.x`. Działa wtedy `http://aptester.local/`.

### Dostęp

| Usługa | Adres |
|---|---|
| Panel WWW: stan, testy, raporty | `http://<ip>/` |
| SSH | `ssh root@<ip>` |
| Terminal w przeglądarce | `http://<ip>:7681/` |
| Test sieci | `iperf3 -c <ip>` |
| Komunikaty jądra (UDP, broadcast) | `ncat -ul 6666` na komputerze w tej samej sieci |
| Port szeregowy | `ttyS0`, 115200 8N1 |

W trybie domyślnym na monitorze widać stan komputera i konsolę. `Ctrl+Alt+F2` otwiera drugą konsolę, a `Ctrl+Alt+F1` wraca do pierwszej. W VirtualBox użyj klawisza gospodarza: `Prawy Ctrl+F2` i `Prawy Ctrl+F1`. W pełnej grafice te skróty nie działają: użyj zakładki **Terminal**. Komunikaty jądra widać na konsoli 12 (`chvt 12`), przez netconsole albo w zakładce **Szczegóły**.

Klucze SSH powstają przy każdym uruchomieniu, więc klient SSH może ostrzegać o zmianie klucza. Na jednorazowe połączenie: `ssh -o StrictHostKeyChecking=no -o UserKnownHostsFile=NUL root@<ip>` (w Linuksie `/dev/null`).

## Uszkodzona karta graficzna

W domyślnej pozycji menu sterowniki GPU (`amdgpu`, `radeon`, `nouveau`, `i915`, `xe`) nie ładują się same, więc uszkodzona karta nie powinna zawiesić startu. Menu rozruchowe jest tekstowe i wybiera się samo.

Test wykonasz z panelu: **Testy → GPU**. Sprawdza on odpowiedź karty na magistrali PCI, ładuje sterownik, przegląda błędy jądra i uruchamia test renderowania `glmark2`.

Jeśli karta zawiesi jądro podczas testu, panel przestanie odpowiadać. Ostatnie komunikaty mogą wtedy dotrzeć przez netconsole, dlatego przed testem warto uruchomić `ncat -ul 6666`.

Dla kart NVIDIA używany jest otwarty sterownik `nouveau`: wyniki `glmark2` nie odpowiadają wydajności ze sterownikiem producenta, a część nowszych kart może nie działać w pełni. Test VRAM działa na nich tylko wtedy, gdy Vulkan (NVK) obsługuje daną kartę.

### Ograniczenia, których system nie obejdzie

- **Płyta główna może nie wystartować bez działającego GPU.** Wiele płyt zatrzymuje się na etapie POST, zanim uruchomi pendrive'a, zwykle sygnalizując to dźwiękiem lub diodą. Wtedy pomaga wyjęcie uszkodzonej karty i użycie grafiki zintegrowanej albo opcja BIOS typu „Halt on: No errors", jeśli jest dostępna.
- **Kolejność rozruchu trzeba ustawić wcześniej.** Bez obrazu nie da się wybrać pendrive'a w menu, więc USB powinno być ustawione jako pierwsze, zanim karta się zepsuje, lub na innej karcie.
- **Sieć działa dopiero po starcie systemu.** Awarię wcześniejszą niż uruchomienie usług sieciowych widać tylko na monitorze lub porcie szeregowym.
- **Wi-Fi trzeba skonfigurować ręcznie.** Do podania hasła potrzebny jest monitor albo port COM. Bez nich użyj przejściówki USB-Ethernet.

## Wersja archeo (32-bit)

Osobny obraz `aptester-<wersja>-archeo-i386.iso` dla komputerów z procesorem 32-bitowym. Działa też na nowszych komputerach, ale tam lepsza jest wersja główna.

| | Wersja główna | Wersja archeo |
|---|---|---|
| Procesor | x86-64 | od i686 z CMOV: Pentium Pro, II, III, 4, M, Atom, Athlon, VIA C3/C7 |
| System | Debian 13 | Debian 12 (Debian 13 nie ma już wersji 32-bitowej), jądro 6.1 z PAE |
| Rozruch | BIOS, UEFI 64-bit, Secure Boot | BIOS (płyta CD lub pendrive), UEFI 32-bit (tablety i netbooki z Atomem) |
| Memtest86+ | 64-bit | 32-bit |
| Panel na monitorze | Chromium | Firefox ESR, wymaga SSE2 i ok. 400 MiB RAM; bez nich na monitorze zostaje konsola |
| VRAM | `memtest_vulkan` i bufory ramki | tylko bufory ramki (`memtest_vulkan` nie ma wersji 32-bitowej) |
| Dźwięk | PCI, HD Audio, USB | jak główna oraz karty ISA (Sound Blaster i zgodne) |

Pozostałe testy, panel, dostęp przez sieć, port COM i Wi-Fi działają tak samo. Różnice:

- Jądro wymaga PAE, które mają wszystkie procesory od Pentium Pro. Pentium M ma PAE, ale go nie zgłasza: GRUB dodaje wtedy parametr `forcepae`. Nie wystartują nieliczne procesory bez PAE, np. Transmeta Crusoe i AMD Geode.
- **Instrukcje CPU:** w trybie 32-bitowym nie ma instrukcji z argumentami 64-bitowymi, więc test wykonuje ich odpowiedniki 32-bitowe (np. `CMPXCHG8B` zamiast `CMPXCHG16B`). Dochodzą grupy dla starych procesorów: CMOV i 3DNow!.
- **RAM:** jeden proces 32-bitowy adresuje około 3 GiB, więc pamięć powyżej 2 GiB test dzieli na kilka obszarów sprawdzanych jednocześnie. Procesory bez SSE2 nie mają `CLFLUSH`: ponowny odczyt błędu idzie wtedy przez pamięć podręczną.
- **Grafika 3D:** Mesa w Debianie 12 nie ma sprzętowego 3D dla Radeonów 7000–9200 (R100/R200) i GeForce 2/4. Takie karty sprawdzisz testami 2D, a 3D renderuje się na nich programowo. Sprzętowe 3D mają m.in. Radeony 9500 i nowsze (`r300`), Intel GMA 900–3150 i nowsze oraz GeForce FX i nowsze (`nouveau`). Sceny 3D wymagają OpenGL 3.3, a karty z OpenGL 2.x przechodzą test **GPU 3D: sterownik i renderowanie** (`glmark2`, OpenGL ES 2.0).
- **Karty ISA:** test **Dźwięk: wykryj karty ISA** ładuje sterowniki kart Plug and Play, a potem sprawdza Sound Blastera pod typowymi ustawieniami (0x220/0x240, IRQ 5/7, DMA 1). Wykryta karta działa potem w pozostałych testach dźwięku. Karty z innymi ustawieniami zworek załadujesz ręcznie, np. `modprobe snd-sb8 port=0x220 irq=5 dma8=1`.
- **Pełna grafika:** Firefox startuje w kompozytorze Wayland (cage), ale wlroots 0.15 z Debiana 12 wymaga od sterownika karty funkcji „PRIME import”. Nie mają jej m.in. `bochs-drm` (karta std w QEMU), `ast` (karty serwerowe) i `vboxvideo` (VirtualBox). Na takich kartach system przechodzi sam na X11 (Xorg + matchbox) z tym samym panelem. Gdy oba sposoby zawiodą, na monitorze zostaje konsola, a panel jest dostępny przez sieć.
- **Tryb awaryjny** wyłącza dodatkowo ACPI i lokalny APIC, co pomaga na starych płytach z błędnym BIOS-em.
- Stare komputery często nie startują z USB. Nagraj wtedy ISO na płytę CD-R, a gdy obraz się na nią nie mieści, na DVD.

## Narzędzia

| Obszar | Narzędzia |
|---|---|
| Sprzęt | `lspci`, `lsusb`, `dmidecode`, `lshw`, `hwinfo`, `inxi`, `lsscsi`, `cpuid`, `i2c-tools` |
| CPU i RAM | `aptester-isa`, `aptester-ram-test`, `stress-ng`, `memtester`, Memtest86+ (w menu, bez sieci), `msr-tools` |
| Błędy sprzętowe | `rasdaemon`, `edac-utils`, `dmesg` |
| Czujniki | `lm-sensors` |
| Dyski | `smartctl`, `nvme`, `hdparm`, `sdparm`, `fio`, `badblocks` |
| System na dysku | `aptester-system-check`, `ntfs-3g`, `ntfsfix`, `wimlib-imagex`, `fsck.fat`, `e2fsck`, `xfs_repair`, `btrfs`, `sgdisk`, `efibootmgr`, `unsquashfs` |
| GPU 2D | `aptester-gfx2d` |
| GPU 3D | `aptester-gpu3d`, `memtest_vulkan` (bez wersji archeo), `glmark2-es2-drm`, `glxinfo`, `vulkaninfo` |
| Dźwięk | `aptester-audio`, `aptester-audio-test`, `speaker-test`, `aplay`, `arecord`, `amixer` |
| Sieć | `ethtool`, `iperf3`, `ncat`, `tcpdump`, `mtr`, `curl` |
| Benchmarki | `aptester-bench`, `sysbench`, `7z`, `mbw`, `fio`, `iperf3`, `glmark2-es2-drm` |

Testy z panelu niczego nie zapisują na dyskach, a system nie montuje ich automatycznie. Jedyny wyjątek to **System: naprawa** w trybie automatycznym. Przed zapisem panel prosi o potwierdzenie, a zastępowane pliki trafiają do kopii. W terminalu masz pełne uprawnienia roota, więc polecenia takie jak `badblocks -w` czy `dd` mogą zniszczyć dane.

## Bezpieczeństwo

System służy do krótkiej pracy w zaufanej sieci.

- Domyślne hasło jest publicznie znane. Przed użyciem w sieci współdzielonej zbuduj obraz z własnym hasłem.
- Panel i terminal używają HTTP bez szyfrowania, więc hasło i dane da się podsłuchać w tej samej sieci. Do wrażliwej pracy używaj SSH.
- Strona główna panelu jest publiczna, ale nie zawiera danych. Dane i testy wymagają logowania.
- Komunikaty jądra są rozgłaszane w sieci lokalnej bez logowania.
- Dostęp fizyczny oznacza pełne uprawnienia: monitor, klawiatura i port COM dają konsolę root bez hasła, a hasło do panelu widać na monitorze i w konsoli.
- Obraz nie ma zapory sieciowej.
- Hasło jest zapisane w obrazie zwykłym tekstem, więc każdy, kto ma ISO lub pendrive, może je odczytać.

## Testy

```powershell
.\test.ps1 -Mode bios        # bez GPU, jako pendrive USB, z nmap i nmblookup
.\test.ps1 -Mode uefi
.\test.ps1 -Mode secureboot
.\test.ps1 -Mode gpu         # z kartą graficzną QEMU
.\test.ps1 -Mode direct      # bez serwera DHCP
.\test.ps1 -Mode gui         # pozycja "pełna grafika", zrzut monitora w dist\test-logs
```

Z `-Arch i386` te same tryby sprawdzają wersję archeo na emulowanym komputerze klasy Pentium III (z grafiką: Atom N270): start z CD-ROM, dysk IDE, USB 1.1, karta RTL8139, karta graficzna Cirrus Logic w trybie `gpu`, dźwięk Sound Blaster 16 (ISA), AC97 i HD Audio. Logi mają przedrostek `test-archeo-`.

```powershell
.\test.ps1 -Arch i386 -Mode bios
.\test.ps1 -Arch i386 -Mode gpu
```

Dodatkowe opcje:

```powershell
.\test.ps1 -Arch i386 -Mode gui -Vga cirrus   # inna karta graficzna QEMU (cirrus, std, virtio...)
.\test.ps1 -Arch i386 -Mode bios -Cpu pentium3,-pae   # inny procesor, np. bez flagi PAE (forcepae)
.\test.ps1 -Mode gui -Diag skrypt.sh          # zamiast testów: start systemu i skrypt przez SSH
```

Logi z `-Vga` i `-Cpu` mają przyrostek `-vga-<karta>` / `-cpu-<model>`, a wynik `-Diag` trafia do `test-<tryb>-diag.txt`.

Tryb `bios` sprawdza też port COM, konwerter USB i Wi-Fi na symulowanych kartach radiowych.

Testy sprawdzają też wykrywanie usterek na symulowanych błędach: złych wynikach instrukcji, uszkodzonym bicie RAM, błędach VRAM i pamięci bufora ramki, błędach nośnika dysku oraz przerwach, zniekształceniach i zamianie kanałów w pętli dźwięku (wirtualny kabel `snd-aloop`).

Testy działają w QEMU w kontenerze i nie wymagają pendrive'a. Logi trafiają do `dist\test-logs`.

Kontrolę i naprawę systemu sprawdza osobny test na obrazach dysków w kontenerze, bez budowania ISO:

```powershell
.\test-syscheck.ps1
.\test-syscheck.ps1 -Debian12    # Debian 12 i Python 3.11, jak w wersji archeo
```

Testy QEMU (`.\test.ps1`) sprawdzają też kontrolę i naprawę na zbudowanym ISO. Na dysku maszyny wirtualnej tworzą partycje EFI i NTFS, niszczą główny GPT i sektor rozruchowy NTFS, a potem naprawiają je z panelu.

Test buduje dyski z Windows (UEFI/GPT i BIOS/MBR) i Debianem, psuje je i naprawia z obrazów ISO zapisanych na innym dysku. Psuje m.in. GPT, sektory rozruchowe, rejestr, `ntdll.dll`, sterowniki startowe, `bootmgfw.efi`, `ls` i `cat`, a także symuluje hibernację. Prawdziwe pliki Windows i katalogi podpisów kopiuje (tylko do odczytu) z komputera, na którym uruchamiasz test. Zostają one w `dist\syscheck-fixture` i nie trafiają do repozytorium. Logi trafiają do `dist\test-logs\syscheck`.

## Struktura projektu

| Ścieżka | Zawartość |
|---|---|
| `build.ps1`, `build/` | budowanie obrazu i lista pakietów (`build/packages.list`) |
| `boot/grub.cfg` | menu rozruchowe |
| `rootfs/` | pliki kopiowane do systemu: usługi, konfiguracja, panel WWW, skrypty testów |
| `src/` | narzędzia w C kompilowane podczas budowania: test instrukcji, test RAM, sceny 3D (`aptester-gpu3d`), grafika 2D (`aptester-gfx2d`) i dźwięk (`aptester-audio`) |
| `build/Dockerfile.i386`, `boot/grub-archeo.cfg` | budowanie i menu startowe wersji archeo |
| `test.ps1`, `test/` | testy w QEMU |
| `rootfs/usr/local/lib/aptester/syscheck/` | kontrola i naprawa systemu (`aptester-system-check`): tablica partycji i sektory rozruchowe, sumy Authenticode i katalogi podpisów Windows, czytnik rejestru i BCD, pakiety `dpkg`, nośniki instalacyjne |
| `test-syscheck.ps1`, `test/syscheck/` | test kontroli i naprawy systemu na obrazach dysków |

## Współpraca

Zgłoszenia błędów i zmiany są mile widziane. Zasady opisuje [CONTRIBUTING.md](CONTRIBUTING.md) (po angielsku; zgłoszenia można pisać po polsku).

## Licencja

APTester jest wolnym oprogramowaniem na licencji [GNU General Public License v3.0](LICENSE). Obraz ISO zawiera też pakiety Debiana, GRUB, Memtest86+ i inne programy, które mają własne licencje.
