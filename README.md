# APTester

**English** | [Polski](README.pl.md)

A bootable Linux system (Debian 13) for diagnosing PC hardware. It runs from a USB stick, installs nothing on the computer, and can be operated over the network, even when the monitor shows no picture.

> **Language note.** The web panel, console messages and test reports are in Polish. In this README, panel labels are given in English followed by the original Polish label in italics, e.g. **Status** (*Stan*), so you can find them on screen.

## Building

Requires Docker Desktop.

```powershell
.\build.ps1                      # default password: aptester
.\build.ps1 -Password "mine"     # custom password
```

Output: `dist\aptester-<version>-amd64.iso`.

The archeo edition for 32-bit computers (see [Archeo edition](#archeo-edition-32-bit)):

```powershell
.\build.ps1 -Arch i386          # dist\aptester-<version>-archeo-i386.iso
.\build.ps1 -Arch all           # both editions
```

## Writing to a USB stick

The USB stick will be completely overwritten.

- **Rufus:** select the ISO and, when asked for the write mode, choose **DD**.
- **balenaEtcher:** select the ISO and the USB stick.
- **Linux:** `sudo dd if=aptester-*.iso of=/dev/sdX bs=4M status=progress conv=fsync`

The image boots in BIOS and UEFI mode, including with Secure Boot enabled.

### Virtual machine

The main edition is 64-bit. In VirtualBox, set the type to `Other/Unknown (64-bit)` or `Debian (64-bit)`, and `Debian (32-bit)` for the archeo edition. For network scanners to see the machine, set the network adapter to **Bridged**: in NAT mode it is hidden from the network.

## Usage

1. Connect the computer with an Ethernet cable to the network or directly to a laptop.
2. Boot the computer from the USB stick. The menu picks the default entry after 5 seconds.
3. Find the computer in a network scanner or open `http://aptester.local/`.

If the monitor works, it also shows the IP address and the computer name.

### Logging in

| Field | Value |
|---|---|
| User | `root` |
| Password | `aptester` (or the one set with `.\build.ps1 -Password`) |

The same credentials work in the web panel, SSH and the browser terminal. The browser warns that the connection is not private when you log in, because the panel uses unencrypted HTTP.

### Step-by-step diagnosis

1. **Check the Status tab** (*Stan*). Go through the list of components, starting with `AWARIA` (failure) and `UWAGA` (warning) entries.
2. **Run tests in the Tests tab** (*Testy*). Results are shown live, and a test can be stopped. Disk tests run on the disk selected from the list.
3. **Check the details.** The Details tab (*Szczegóły*) shows, among other things, the hardware inventory, SMART data, sensors and kernel errors.
4. **Save the results.** The **Download full report** button (*Pobierz pełny raport*) in the Status tab saves a JSON file with the hardware state, test results and logs. Results are lost when the computer is switched off, because the system writes nothing to the disks.
5. **Shut down.** Use the buttons in the **Access** tab (*Dostęp*) or type `poweroff` or `reboot` in the console.

### Boot menu entries

| Entry | On the monitor | GPU drivers |
|---|---|---|
| **Network + safe GPU mode** (default) | computer status and a console | loaded only by the GPU test |
| **Full graphics** | web panel without login, with a terminal; **Terminal → Switch to console** (*Przełącz na konsolę*) shows the console, and `chvt 7` returns to the panel | loaded at boot |
| **VESA graphics** | like the default, but with VESA (BIOS) or GOP (UEFI) graphics mode from boot: a picture for 2D tests on cards without a driver | not loaded |
| **Safe mode** | computer status and a console; boots with `nomodeset`, without APIC, IOMMU and PCIe power saving | do not work because of `nomodeset` |
| **Load into RAM** | like the default, but the USB stick can be removed after boot | loaded only by the GPU test |
| **Memtest86+** | separate RAM test, without Linux and without network; may not start with Secure Boot | not applicable |

If the interface fails to start in full graphics mode, the console stays on the monitor and network access keeps working.

### Console

You can type commands directly on the monitor below the computer status, over SSH, in the panel's **Terminal** tab, or on a COM port.

### COM port

| Parameter | Value |
|---|---|
| Settings | 115200 8N1, no flow control |
| Motherboard ports | all detected (`ttyS*`) |
| USB converters | `ttyUSB*` and `ttyACM*`, e.g. FTDI, CP210x, CH340, PL2303, including ones plugged in after boot |
| Login | automatic, no password |

On the other computer, use e.g. PuTTY (Serial mode, 115200). Press Enter after connecting. `ttyS0` also shows kernel messages, which can interleave with the commands you type. `dmesg -n 1` turns them off, but it also turns off netconsole.

Connecting two computers through COM ports requires a null-modem cable.

### Wi-Fi

In the console or on a COM port, type `wifi`, choose a network, enter the password and choose DHCP or a static address. You can do the same in the panel's **Network** tab (*Sieć*).

Without the menu:

```bash
wifi status
wifi scan
echo 'password' | wifi connect "Network name"
echo 'password' | wifi connect "Network name" --ip 192.168.1.50/24 --gateway 192.168.1.1 --dns 192.168.1.1
wifi disconnect
```

- Settings last until the computer is switched off and must be entered after every boot.
- Without a monitor, network or COM port, there is no way to enter the password. Such a computer needs a USB-Ethernet adapter.
- Netconsole usually does not work over Wi-Fi, so kernel messages may not reach the network after a kernel hang.

Component statuses:

| Status | Meaning |
|---|---|
| `OK` | no problem detected |
| `UWAGA` (warning) | worth checking, e.g. high temperature, errors in the log or a degraded PCIe link |
| `AWARIA` (failure) | a serious fault was detected, e.g. SMART reports a failure or a card does not respond |
| `INFO` | not rated, e.g. the disk does not provide SMART data |

`OK` only means that this quick check found no problem. Only the tests put load on the hardware.

The **Monitor** tab shows live per-thread load, clock speeds, CPU power (if there is a sensor), RAM, disks, network, graphics cards, temperatures and fans.

Tests in the panel:

| Test | What it does | Duration |
|---|---|---|
| CPU: full test<br>*CPU: pełny test* | instructions on every thread, then load; temperature, clock speed, thermal throttling, MCE errors | approx. 5 min |
| CPU: instructions on every thread<br>*CPU: instrukcje na każdym wątku* | runs each instruction group and compares the result with a reference calculation | approx. 1 min |
| RAM: quick load<br>*RAM: szybkie obciążenie* | loads 80% of memory and verifies the data | 2 min |
| RAM: full test with error addresses<br>*RAM: pełny test z adresami błędów* | 10 patterns in 2 passes; physical addresses, faulty bits, a hint about the module | minutes to hours |
| GPU 2D: outputs, monitors and modes<br>*GPU 2D: wyjścia, monitory i tryby* | connectors, connection state, monitor name from EDID, display modes | a few seconds |
| GPU 2D: test patterns on the monitor<br>*GPU 2D: obrazy testowe na monitorze* | bars, solid colours, gradients, 1 px checkerboard, grid with a border, moving bar | approx. 1 min |
| GPU 2D: framebuffer and refresh<br>*GPU 2D: bufor ramki i odświeżanie* | write, read and copy in video memory, fills, full redraw, measured refresh rate and dropped frames | approx. 30 s |
| GPU 2D: memory through framebuffers<br>*GPU 2D: pamięć przez bufory ramki* | patterns in display buffers, offsets and error bits; VRAM also on old cards without Vulkan | seconds to minutes |
| GPU 3D: driver and rendering<br>*GPU 3D: sterownik i renderowanie* | loads the driver and runs `glmark2` | a few minutes |
| GPU: VRAM<br>*GPU: pamięć VRAM* | `memtest_vulkan`: writes and reads card memory, error addresses and bits | 6 min per card |
| GPU 3D: load<br>*GPU 3D: obciążenie* | long rendering run; temperature, power, driver errors | 10 min |
| GPU 3D: scenes down to 1 FPS<br>*GPU 3D: sceny do 1 FPS* | scenes on the monitor from a cube to thousands of objects, with chosen settings; FPS, GPU load, VRAM, temperatures, vertices | from a few to tens of minutes |
| Audio: cards, codecs and jacks<br>*Dźwięk: karty, kodeki i gniazda* | cards, codecs, playback and capture devices, formats, jack state, HDMI monitors with audio, codec errors | a few seconds |
| Audio: outputs<br>*Dźwięk: wyjścia* | a signal on each channel of each output in turn; card errors, dropouts, card clock | a few seconds per channel |
| Audio: inputs<br>*Dźwięk: wejścia* | level, noise, DC offset, 50/60 Hz hum, clipping, digital silence, stuck bits | a few seconds per input |
| Audio: loopback quality<br>*Dźwięk: jakość w pętli* | output → cable → input: THD, THD+N, SNR, frequency response, crosstalk, swapped channels, clicks, latency | approx. 15 s |
| Audio: PC speaker<br>*Dźwięk: głośniczek systemowy* | 5 tones on the PC speaker | 3 s |
| Disk: SMART self-test<br>*Dysk: autotest SMART* | short or extended disk self-test | from a few minutes to hours |
| Disk: read speed<br>*Dysk: prędkość odczytu* | measures sequential reads | 30 s |
| Disk: read load<br>*Dysk: obciążenie odczytem* | random reads with a deep queue; latency and I/O errors | 2 min |
| Disk: surface scan<br>*Dysk: skan powierzchni* | reads the whole disk and lists bad LBAs | depends on the disk, up to hours |
| System: check disk, boot and files<br>*System: kontrola dysku, rozruchu i plików* | partition table, boot sectors, file systems, BIOS/UEFI boot and system files of Windows 10/11, Debian and Ubuntu; read-only | from 1 to over ten minutes |
| System: repair from installation media<br>*System: naprawa z nośnika instalacyjnego* | a plan or an automatic repair: copies missing and damaged files from the media, restores boot sectors and boot files | a few minutes |
| System: find installation media<br>*System: wyszukaj nośniki instalacyjne* | looks for USB sticks, discs and ISO files with Windows, Debian and Ubuntu | over ten seconds |
| LAN: link, errors, packet loss<br>*LAN: łącze, błędy, utrata pakietów* | link speed, NIC self-test, packet loss, error counters, load through `iperf3` | approx. 1 min |
| Benchmarks: CPU, RAM, GPU 3D and VRAM, 2D graphics, disk, LAN<br>*Benchmarki* | numerical results for comparison | from 1 to several minutes |

### Checking and repairing the installed system

The **System** group in the panel checks the installed operating system without booting it. It supports Windows 10, Windows 11, Debian and Ubuntu. Select the disk with the system and run **System: check** (*System: kontrola*). The check writes nothing.

What it checks:

- **Partition table.** MBR and extended partitions (EBR), GPT with CRC32 checksums of the header and entries and the backup copy at the end of the disk, MBR boot code.
- **Boot sectors.** NTFS (BPB, the copy at the end of the volume, the "hidden sectors" field, the kind of boot code) and FAT32 (copy in sector 6, FSInfo). A file system with a destroyed sector 0 is recognised from its copy.
- **File systems.** `ntfsfix -n`, `fsck.fat -n`, `e2fsck -n`, `xfs_repair -n`, `btrfs check`, all without writing.
- **Windows.** Registry hives (structure, checksums), critical system files and boot-start drivers from the registry. Each file is compared against the system's own signature catalogs (`CatRoot`), so even a single changed byte is detected. The **Full** level (*Pełna*) checks all files in `System32`.
- **Windows boot.** Files on the EFI partition (`bootmgfw.efi`, `bootx64.efi`), the BCD and whether it points to the right partition, `bootmgr` and MBR code for BIOS, UEFI NVRAM entries.
- **Debian and Ubuntu.** MD5 sums of files from essential and boot packages from the `dpkg` database (**Full** level: all packages), library links, kernel, initrd, `modules.dep`, `grub.cfg` (UUIDs and kernels), GRUB in the MBR and on the EFI partition, `/etc/fstab`. Documentation and translations excluded by dpkg `path-exclude` rules are skipped.

The result lists every damaged or missing file by name, with the reason.

**Repair.** Connect installation media for the same system: a USB stick, a disc, or a disk with an ISO file (in the root directory or up to two levels below). Run **System: find media** (*System: wyszukaj nośniki*), then **System: repair** (*System: naprawa*). Modes:

- **Automatic** (*automatyczny*). Finds the missing and damaged files on the media, copies them to the disk, then checks the system again.
- **Plan only** (*tylko plan*). Shows what would be done, without writing.

What it repairs:

- Restores the GPT from its backup and NTFS/FAT32 boot sectors from their copies.
- Fixes the "hidden sectors" field and writes standard MBR code.
- Runs the file system repair.
- Copies Windows files from the media's `install.wim`/`install.esd` or from the `WinSxS` of the system being repaired.
  - A file is written to the disk only if its hash is in the repaired system's signature catalogs, i.e. it is exactly the version the system expects.
  - A different version is copied only after you allow it in the settings.
- Restores the registry from `RegBack` and boot files from `Windows\Boot` (like `bcdboot`, without the BCD).
- Restores Debian and Ubuntu package files from `.deb` files on the media or in `/var/cache/apt/archives` (same version, matching MD5 sum), or from the squashfs image of live media.
- Runs `update-initramfs`, `update-grub` and `grub-install` when needed.

Every replaced file is first backed up: to `APTester-backup` on the Windows partition, or to `/var/backups/aptester` on Linux.

When something cannot be repaired, the result shows **BRAK NAPRAWY** (no repair) and a **Co dalej** (what next) summary with a specific command. Examples:

- The media does not contain the file in this version.
- The BCD is damaged. It cannot be rebuilt from Linux, so the message gives the `bcdboot` command.
- The NTFS boot code template is missing. The message gives the `bootsect /nt60` command.

Windows that was shut down with Fast Startup (hibernation) can be checked, but repairing it requires permission to remove the hibernation state. Without that permission, the result asks you to shut Windows down fully (`shutdown /s /t 0`).

From the console:

```bash
aptester-system-check scan /dev/sda --level=full
aptester-system-check repair /dev/sda --mode=plan
aptester-system-check repair /dev/sda --mode=auto --media=auto --scope=all
aptester-system-check media
```

The component status also shows disk wear, power-on hours, data written, the number of populated memory slots and the ECC counters of each module.

In a virtual machine, some results say nothing about real hardware. The GPU test fails there when the virtual card has no hardware 3D, and disks usually have no real SMART data.

### Finding the faulty component

**RAM.** Run **RAM: full test with error addresses**. The result gives physical addresses, the numbers of faulty bits, and whether the same address fails on different cores. From this it distinguishes damaged cells from timing, voltage or core problems.

The module can be identified in software only in three cases: the memory has ECC, a single module is installed, or the BIOS reports the address ranges of the modules. Otherwise the program describes the procedure: leave one module in and repeat the test for each module in turn. The test does not cover memory used by the system itself, so an error-free result is worth confirming in Memtest86+ from the boot menu.

**VRAM.** Run **GPU: VRAM**. The result gives address ranges and bits with errors. Fixed addresses usually point to a damaged memory chip, changing ones to overheating, overclocking or power delivery. The chip number on the card cannot be determined, and the test covers only memory allocated by the driver, usually most of the VRAM. Cards without a Vulkan driver get an error saying so, not an OK result.

**CPU instructions.** The list of supported instructions is in **Details → CPU instructions** (*Szczegóły → Instrukcje procesora*). The test runs about 50 groups, including x87, SSE, AVX, AVX2, AVX-512, FMA, BMI, AES, SHA and RDRAND. The result names the thread and core on which an instruction gives a wrong result or is rejected. The test does not run every instruction, only representatives of each group, so a rare defect in a single instruction can slip through.

The AVX-512, GFNI, VPCLMULQDQ and AVX-VNNI groups have not been verified on a CPU that has these instructions. If a wrong result appears on all threads at once, the test marks them as `NIEPEWNE` (uncertain) and excludes them from the result, because it may be a bug in the test itself. An error on only some threads, or a CPU exception, is a regular `BLAD` (error).

**Disks.** The surface scan lists bad LBAs. The tests do not measure writes, because that would require overwriting data.

**LAN.** The test works fully with a second computer running `iperf3 -s`: enter its address in the panel. Without it, the test checks the link, packet loss and counters. **LAN speed from this browser** (*Prędkość LAN z tej przeglądarki*) needs nothing on the other side, but gives only a lower bound.

### 2D and 3D graphics

The graphics tests are split into two groups because they check different things:

- **2D graphics** is the picture on the monitor and video memory: connectors, EDID, modes, colour accuracy, sharpness, geometry, refresh rate and framebuffer throughput. It works on any card that produces a picture: through the card's driver (KMS) or through VESA or UEFI mode. It does not need OpenGL, so it can also check a card with a damaged 3D engine or an old card without a 3D driver.
- **3D graphics** is rendering through OpenGL and Vulkan: `glmark2`, load, 3D scenes and VRAM through Vulkan.

In the 2D test you choose whether to load the card's driver or stay with the firmware picture. For cards without a KMS driver (old S3, Matrox, SiS, Trident, 3dfx), boot the **VESA graphics** entry.

Test patterns are shown on the monitor of the computer under test. Space goes to the next one, `Esc` ends, `H` hides the captions. You judge the picture, because the program cannot see the monitor:

| Pattern | What you check |
|---|---|
| colour bars and greyscale | colour purity, a missing colour channel (damaged VGA cable) |
| white, black, red, green, blue | dead and stuck pixels, backlight bleed |
| gradients | banding: a 6-bit panel or 16-bit mode |
| 1, 2 and 4 px checkerboard | sharpness; blur means a non-native resolution or scaling |
| grid, circle and red border | overscan (the whole border must be visible) and geometry, important on CRT monitors |
| moving bar | smearing, ghosting and tearing |

The framebuffer memory test checks real VRAM only on cards with their own memory that is reachable through display buffers (`radeon`, `amdgpu`, `nouveau`, `mgag200`, `ast`, VESA framebuffer). Integrated cards and `simpledrm` keep buffers in RAM, which the result states clearly. 2D acceleration of old cards (the blitter) is used only by X11 drivers, so it is not measured.

### Audio

The tests work directly on ALSA, without a sound server, so they see every device of the card: analog outputs, headphones, HDMI and DisplayPort, S/PDIF, USB cards, microphones and line inputs. Before a test, the card's mixer is set as follows: outputs on at 0 dB, capture on, no microphone boost and no analog loopback of inputs to outputs.

- **Outputs:** each channel plays a different pitch, so you can tell which one is playing by ear. You can also choose a voice saying the channel name, a sweep or pink noise. The program detects card errors, stream dropouts and clock deviation, but whether the sound is audible is for you to judge.
- **Inputs:** with nothing connected, an input should give quiet noise. Digital silence (all zeros) points to muting or a non-working codec, and a stuck sample bit points to a damaged converter.
- **Loopback quality:** connect the output (green) to the line input (blue) with a 3.5 mm stereo jack cable. The program measures distortion, noise, the 20 Hz – 20 kHz frequency response, crosstalk and swapped channels, clicks and dropouts, and the clock difference between cards. The results go to a JSON file and to the full report. The "speaker → microphone" variant only checks that sound arrives, because the result depends on the speakers and the room.

| Cable loopback result | Good card | `UWAGA` | `AWARIA` |
|---|---|---|---|
| THD+N | below 0.01% | above 0.01% | above 10% |
| SNR | above 80 dB | below 60 dB | below 40 dB |
| frequency response deviation, 100 Hz – 10 kHz | below 1 dB | above 3 dB | above 6 dB |
| clicks and dropouts | 0 | | 1 or more |

The microphone input has a different sensitivity and is often mono, so results with it will be worse. Bluetooth is not supported.

### 3D scenes on the monitor

The **GPU: 3D scenes down to 1 FPS** test draws an increasingly demanding lit scene on the monitor of the computer under test: a cube, a teapot, a skull, and then more and more copies of them (2, 4, 8 and so on). Each stage lasts the configured time. The test ends when the average FPS of a stage drops to 1, after the time limit, or when stopped.

Before starting, you choose in the panel:

| Setting | Values | Mode |
|---|---|---|
| Rendering | rasterisation, rasterisation + ray tracing, path tracing | all |
| Resolution and render scale | as the screen, up to 3840×2160; scale 50–200%, above 100% is SSAA | all |
| MSAA anti-aliasing | off, 2×–16× | rasterisation, ray tracing |
| Tessellation | off, 2–64 (curved PN triangles with surface displacement) | rasterisation, ray tracing |
| Shadows | 1024–8192 shadow map with filtering up to 7×7 | rasterisation |
| Ambient occlusion | SSAO with 8–64 samples; in ray tracing mode RTAO with 1–16 rays | rasterisation, ray tracing |
| Point lights | 0–32 | all |
| Samples per pixel, bounces | 1–16 samples, 1–8 bounces; ray-traced shadows and mirror reflections | ray tracing, path tracing |
| Mesh density, stage duration, time limit | | all |

Ray and path tracing run in OpenGL 4.3 compute shaders with a two-level BVH, so they work on any card with OpenGL 4.3, including ones without RT cores. They therefore do not measure the performance of the RT cores themselves. In these modes the cost grows slowly with the number of objects, so when the next stage lowers FPS by less than 30%, the test doubles the samples per pixel (option "More samples when FPS does not drop", *Więcej próbek, gdy FPS nie spada*). A card with OpenGL 3.3 runs the test in rasterisation only, without tessellation.

Display:

- **Default mode:** full screen through KMS, on free console 8. After the test the monitor returns to console 1.
- **Full graphics:** a window above the panel on the monitor. After the test the panel returns.
- **No monitor:** the test renders off-screen and keeps measuring. The result then includes a note that there was no picture.

The monitor shows the stage, the number of vertices and triangles, FPS, GPU frame time, load, VRAM, temperatures, power and clock speed. `Esc` on the keyboard of the computer under test stops the test, `H` hides the captions. FPS counts rendering only: the picture is sent to the monitor at most 30 times per second and without vertical sync, so the monitor does not limit the result.

Measurements come from the driver's `sysfs`: load and VRAM are reported by `amdgpu`, temperatures and power by the card's `hwmon` sensors, and clock speed by `amdgpu` and `i915`. When the driver does not report load, the test estimates it from GPU busy time (OpenGL timer queries) and marks it as an estimate. When it does not report VRAM, the test reads it from the `GL_NVX_gpu_memory_info` extension, if the card has it.

After the test, the job card has **Download JSON** and **Download CSV** buttons (*Pobierz JSON*, *Pobierz CSV*). The JSON file contains all settings, the card and driver, the number of vertices and triangles of each stage (including the count measured by the GPU after tessellation), FPS, frame times, load, VRAM, temperatures, power and samples every 0.5 s. The CSV contains the samples only. The results also go to the full report, but only until the computer is switched off.

A card overheating above 105 °C ends the test with an error. A test in a virtual machine without hardware 3D ends with a note about software rendering.

### Benchmarks

The results are for comparing computers with each other and before and after a repair. The program has no database of reference results. `glmark2` numbers for NVIDIA cards do not reflect performance with the vendor's driver.

### How the computer appears on the network

The name is `APTESTER-XXXXXX`, where `XXXXXX` is the end of the network card's MAC address.

| Mechanism | Used by | What you see |
|---|---|---|
| Hostname sent in DHCP | router, Fing, nmap (through the router's DNS) | `APTESTER-XXXXXX` |
| NetBIOS | Advanced IP Scanner, Angry IP Scanner, `nmap --script nbstat` | `APTESTER-XXXXXX` |
| mDNS | browser, Fing, `avahi-browse` | `aptester.local` (another computer: `aptester-2.local`) |
| WS-Discovery | Network in Windows Explorer | `APTESTER-XXXXXX` |
| LLMNR | `ping APTESTER-XXXXXX` on Windows | IP address |
| HTTP page title | `nmap --script http-title` | `APTester - diagnostyka PC` |

Without a DHCP server, e.g. with a cable directly to a laptop, the system assigns itself a `169.254.x.x` address. `http://aptester.local/` works then.

### Access

| Service | Address |
|---|---|
| Web panel: status, tests, reports | `http://<ip>/` |
| SSH | `ssh root@<ip>` |
| Browser terminal | `http://<ip>:7681/` |
| Network test | `iperf3 -c <ip>` |
| Kernel messages (UDP, broadcast) | `ncat -ul 6666` on a computer in the same network |
| Serial port | `ttyS0`, 115200 8N1 |

In the default mode the monitor shows the computer status and a console. `Ctrl+Alt+F2` opens a second console and `Ctrl+Alt+F1` returns to the first. In VirtualBox use the host key: `Right Ctrl+F2` and `Right Ctrl+F1`. In full graphics these shortcuts do not work: use the **Terminal** tab. Kernel messages are visible on console 12 (`chvt 12`), through netconsole or in the **Details** tab.

SSH keys are generated at every boot, so your SSH client may warn that the key has changed. For a one-off connection: `ssh -o StrictHostKeyChecking=no -o UserKnownHostsFile=NUL root@<ip>` (on Linux `/dev/null`).

## Faulty graphics card

In the default boot entry, GPU drivers (`amdgpu`, `radeon`, `nouveau`, `i915`, `xe`) are not loaded automatically, so a faulty card should not hang the boot. The boot menu is text-based and selects an entry by itself.

Run the test from the panel: **Tests → GPU**. It checks whether the card responds on the PCI bus, loads the driver, looks through kernel errors and runs the `glmark2` rendering test.

If the card hangs the kernel during the test, the panel stops responding. The last messages may then still arrive through netconsole, so it is worth running `ncat -ul 6666` before the test.

NVIDIA cards use the open-source `nouveau` driver: `glmark2` results do not reflect performance with the vendor's driver, and some newer cards may not work fully. The VRAM test works on them only if Vulkan (NVK) supports the card.

### Limitations the system cannot work around

- **The motherboard may not start without a working GPU.** Many boards stop at POST before booting from the USB stick, usually signalling it with a beep or an LED. Removing the faulty card and using integrated graphics helps, as does a BIOS option such as "Halt on: No errors", if available.
- **The boot order must be set in advance.** Without a picture you cannot select the USB stick in the menu, so USB should be set as the first boot device before the card fails, or using another card.
- **The network works only once the system has booted.** A failure before the network services start is visible only on the monitor or on the serial port.
- **Wi-Fi has to be configured manually.** Entering the password needs a monitor or a COM port. Without them, use a USB-Ethernet adapter.

## Archeo edition (32-bit)

A separate image, `aptester-<version>-archeo-i386.iso`, for computers with a 32-bit CPU. It also works on newer computers, but the main edition is better there.

| | Main edition | Archeo edition |
|---|---|---|
| CPU | x86-64 | i686 with CMOV and later: Pentium Pro, II, III, 4, M, Atom, Athlon, VIA C3/C7 |
| System | Debian 13 | Debian 12 (Debian 13 no longer has a 32-bit edition), kernel 6.1 with PAE |
| Boot | BIOS, 64-bit UEFI, Secure Boot | BIOS (CD or USB stick), 32-bit UEFI (Atom tablets and netbooks) |
| Memtest86+ | 64-bit | 32-bit |
| Panel on the monitor | Chromium | Firefox ESR, requires SSE2 and approx. 400 MiB RAM; without them the console stays on the monitor |
| VRAM | `memtest_vulkan` and framebuffers | framebuffers only (`memtest_vulkan` has no 32-bit build) |
| Audio | PCI, HD Audio, USB | as main, plus ISA cards (Sound Blaster and compatibles) |

The other tests, the panel, network access, COM port and Wi-Fi work the same. Differences:

- The kernel requires PAE, which every CPU since the Pentium Pro has. The Pentium M has PAE but does not report it: GRUB then adds the `forcepae` parameter. The few CPUs without PAE, e.g. Transmeta Crusoe and AMD Geode, will not boot.
- **CPU instructions:** 32-bit mode has no instructions with 64-bit operands, so the test runs their 32-bit equivalents (e.g. `CMPXCHG8B` instead of `CMPXCHG16B`). Groups for old CPUs are added: CMOV and 3DNow!.
- **RAM:** a single 32-bit process addresses about 3 GiB, so the test splits memory above 2 GiB into several regions checked in parallel. CPUs without SSE2 have no `CLFLUSH`: re-reading an error then goes through the cache.
- **3D graphics:** Mesa in Debian 12 has no hardware 3D for Radeon 7000–9200 (R100/R200) and GeForce 2/4. Check such cards with the 2D tests; 3D is software-rendered on them. Hardware 3D is available on, among others, Radeon 9500 and newer (`r300`), Intel GMA 900–3150 and newer, and GeForce FX and newer (`nouveau`). 3D scenes require OpenGL 3.3; cards with OpenGL 2.x run the **GPU 3D: driver and rendering** test (`glmark2`, OpenGL ES 2.0).
- **ISA cards:** the **Audio: detect ISA cards** test (*Dźwięk: wykryj karty ISA*) loads drivers for Plug and Play cards, then probes for a Sound Blaster at the usual settings (0x220/0x240, IRQ 5/7, DMA 1). A detected card then works in the other audio tests. Load cards with other jumper settings manually, e.g. `modprobe snd-sb8 port=0x220 irq=5 dma8=1`.
- **Full graphics:** Firefox starts in a Wayland compositor (cage), but wlroots 0.15 from Debian 12 requires the "PRIME import" feature from the card's driver. It is missing in, among others, `bochs-drm` (the std card in QEMU), `ast` (server cards) and `vboxvideo` (VirtualBox). On such cards the system falls back to X11 (Xorg + matchbox) with the same panel. When both fail, the console stays on the monitor and the panel is available over the network.
- **Safe mode** additionally disables ACPI and the local APIC, which helps on old boards with a buggy BIOS.
- Old computers often cannot boot from USB. Burn the ISO to a CD-R then, or to a DVD if the image does not fit.

## Tools

| Area | Tools |
|---|---|
| Hardware | `lspci`, `lsusb`, `dmidecode`, `lshw`, `hwinfo`, `inxi`, `lsscsi`, `cpuid`, `i2c-tools` |
| CPU and RAM | `aptester-isa`, `aptester-ram-test`, `stress-ng`, `memtester`, Memtest86+ (in the menu, without network), `msr-tools` |
| Hardware errors | `rasdaemon`, `edac-utils`, `dmesg` |
| Sensors | `lm-sensors` |
| Disks | `smartctl`, `nvme`, `hdparm`, `sdparm`, `fio`, `badblocks` |
| System on disk | `aptester-system-check`, `ntfs-3g`, `ntfsfix`, `wimlib-imagex`, `fsck.fat`, `e2fsck`, `xfs_repair`, `btrfs`, `sgdisk`, `efibootmgr`, `unsquashfs` |
| GPU 2D | `aptester-gfx2d` |
| GPU 3D | `aptester-gpu3d`, `memtest_vulkan` (not in archeo), `glmark2-es2-drm`, `glxinfo`, `vulkaninfo` |
| Audio | `aptester-audio`, `aptester-audio-test`, `speaker-test`, `aplay`, `arecord`, `amixer` |
| Network | `ethtool`, `iperf3`, `ncat`, `tcpdump`, `mtr`, `curl` |
| Benchmarks | `aptester-bench`, `sysbench`, `7z`, `mbw`, `fio`, `iperf3`, `glmark2-es2-drm` |

Tests from the panel write nothing to the disks, and the system does not mount them automatically. The only exception is **System: repair** in automatic mode. The panel asks for confirmation before writing, and replaced files are backed up first. In the terminal you have full root privileges, so commands such as `badblocks -w` or `dd` can destroy data.

## Security

The system is meant for short sessions on a trusted network.

- The default password is publicly known. Build the image with your own password before using it on a shared network.
- The panel and terminal use unencrypted HTTP, so the password and data can be sniffed on the same network. Use SSH for sensitive work.
- The panel's home page is public but contains no data. Data and tests require login.
- Kernel messages are broadcast on the local network without authentication.
- Physical access means full privileges: the monitor, keyboard and COM port give a root console without a password, and the panel password is shown on the monitor and in the console.
- The image has no firewall.
- The password is stored in the image in plain text, so anyone with the ISO or the USB stick can read it.

## Tests

```powershell
.\test.ps1 -Mode bios        # no GPU, as a USB stick, with nmap and nmblookup
.\test.ps1 -Mode uefi
.\test.ps1 -Mode secureboot
.\test.ps1 -Mode gpu         # with a QEMU graphics card
.\test.ps1 -Mode direct      # without a DHCP server
.\test.ps1 -Mode gui         # "full graphics" entry, monitor screenshot in dist\test-logs
```

With `-Arch i386` the same modes test the archeo edition on an emulated Pentium III class computer (with graphics: Atom N270): boot from CD-ROM, IDE disk, USB 1.1, RTL8139 network card, Cirrus Logic graphics card in `gpu` mode, Sound Blaster 16 (ISA), AC97 and HD Audio. Logs have the `test-archeo-` prefix.

```powershell
.\test.ps1 -Arch i386 -Mode bios
.\test.ps1 -Arch i386 -Mode gpu
```

Additional options:

```powershell
.\test.ps1 -Arch i386 -Mode gui -Vga cirrus           # a different QEMU graphics card (cirrus, std, virtio...)
.\test.ps1 -Arch i386 -Mode bios -Cpu pentium3,-pae   # a different CPU, e.g. without the PAE flag (forcepae)
.\test.ps1 -Mode gui -Diag script.sh                  # instead of the tests: boot the system and run a script over SSH
```

Logs from `-Vga` and `-Cpu` get the `-vga-<card>` / `-cpu-<model>` suffix, and the `-Diag` output goes to `test-<mode>-diag.txt`.

The `bios` mode also tests the COM port, a USB converter and Wi-Fi on simulated radio cards.

The tests also check fault detection on simulated faults: wrong instruction results, a faulty RAM bit, VRAM and framebuffer memory errors, disk media errors, and dropouts, distortion and swapped channels in the audio loopback (the `snd-aloop` virtual cable).

The tests run in QEMU inside a container and need no USB stick. Logs go to `dist\test-logs`.

System checking and repair is covered by a separate test on disk images in a container, without building the ISO:

```powershell
.\test-syscheck.ps1
.\test-syscheck.ps1 -Debian12    # Debian 12 and Python 3.11, as in the archeo edition
```

The QEMU tests (`.\test.ps1`) also test checking and repair on the built ISO. They create EFI and NTFS partitions on the virtual machine's disk, destroy the primary GPT and the NTFS boot sector, and then repair them from the panel.

The test builds disks with Windows (UEFI/GPT and BIOS/MBR) and Debian, damages them and repairs them from ISO images stored on another disk. Among other things, it damages the GPT, boot sectors, the registry, `ntdll.dll`, boot-start drivers, `bootmgfw.efi`, `ls` and `cat`, and simulates hibernation. Real Windows files and signature catalogs are copied (read-only) from the computer running the test. They stay in `dist\syscheck-fixture` and never go into the repository. Logs go to `dist\test-logs\syscheck`.

## Project structure

| Path | Contents |
|---|---|
| `build.ps1`, `build/` | image build and package list (`build/packages.list`) |
| `boot/grub.cfg` | boot menu |
| `rootfs/` | files copied into the system: services, configuration, web panel, test scripts |
| `src/` | C tools compiled during the build: instruction test, RAM test, 3D scenes (`aptester-gpu3d`), 2D graphics (`aptester-gfx2d`) and audio (`aptester-audio`) |
| `build/Dockerfile.i386`, `boot/grub-archeo.cfg` | build and boot menu of the archeo edition |
| `test.ps1`, `test/` | QEMU tests |
| `rootfs/usr/local/lib/aptester/syscheck/` | system check and repair (`aptester-system-check`): partition table and boot sectors, Authenticode hashes and Windows signature catalogs, registry and BCD reader, `dpkg` packages, installation media |
| `test-syscheck.ps1`, `test/syscheck/` | system check and repair test on disk images |

## Contributing

Bug reports and changes are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md).

## License

APTester is free software licensed under the [GNU General Public License v3.0](LICENSE). The ISO image also contains Debian packages, GRUB, Memtest86+ and other programs, which are covered by their own licenses.
