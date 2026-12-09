# Contributing to APTester

Thank you for your interest in APTester. Bug reports, hardware test results and code changes are all welcome. Issues and pull requests can be written in English or Polish.

## Reporting a problem

Open an issue on GitHub and include:

- the APTester version (the `VERSION` file, or the ISO name) and the edition: main (`amd64`) or archeo (`i386`);
- the boot menu entry you used (default, full graphics, VESA, safe mode, load into RAM);
- the hardware: motherboard, CPU, graphics card, disk, or the virtual machine and its settings;
- what you did, what you expected and what happened;
- the full report, if you can get it: **Status → Download full report** (*Stan → Pobierz pełny raport*). Remove anything you do not want to publish (serial numbers, MAC addresses, network names) before attaching it.

If the computer hangs, kernel messages captured with `ncat -ul 6666` on another computer, or from the COM port, are the most useful thing you can attach.

### Hardware results are especially valuable

Most of the code is tested in QEMU, where faults are simulated. Results from real hardware help the most, in particular (see [TODO.md](TODO.md)):

- the GPU tests and 3D scenes on real AMD, Intel and NVIDIA (`nouveau`/NVK) cards;
- the AVX-512, GFNI, VPCLMULQDQ and AVX-VNNI instruction groups on a CPU that has them;
- the archeo edition on real 32-bit computers and old graphics and sound cards.

A report saying "this test passed on this hardware" is useful too.

### Security issues

Please do not report security issues in a public issue. Use GitHub's private vulnerability reporting (**Security → Report a vulnerability**) instead. Keep in mind the known, documented limitations in the *Security* section of the [README](README.md#security) (default password, plain HTTP, no firewall): they are by design for a short-lived diagnostic system on a trusted network.

## Development setup

You need:

- Windows with PowerShell (the build and test scripts are `.ps1`);
- Docker Desktop: the ISO is built and the QEMU tests run inside containers;
- Python 3 (`py -3`) for `test-syscheck.ps1`, which collects sample Windows files from your computer.

Build the image:

```powershell
.\build.ps1                 # main edition
.\build.ps1 -Arch i386      # archeo edition
.\build.ps1 -Arch all       # both
```

The ISO is written to `dist\`, which is not tracked by git.

## Project layout

| Path | Contents |
|---|---|
| `build.ps1`, `build/` | image build (Dockerfiles, `build-iso.sh`, `customize.sh`) and the package list `build/packages.list` |
| `boot/` | GRUB boot menus for the main and archeo editions |
| `rootfs/` | files copied verbatim into the system: systemd units, configuration, the web panel (`usr/local/lib/aptester/index.html`, `panel.py`) and test scripts (`usr/local/sbin/aptester-*`) |
| `rootfs/usr/local/lib/aptester/syscheck/` | Python package behind `aptester-system-check` |
| `src/` | C tools compiled during the build |
| `test.ps1`, `test/` | QEMU tests of the built ISO |
| `test-syscheck.ps1`, `test/syscheck/` | system check and repair tests on disk images |

## Making changes

1. Fork the repository and create a branch from `main`.
2. Keep each pull request focused on one change.
3. Build the ISO and run the tests that cover your change (see below).
4. Update the documentation: [README.md](README.md) (English) and [README.pl.md](README.pl.md) (Polish). If you cannot write one of the languages, say so in the pull request and the maintainer will translate.
5. Leave `VERSION` unchanged: the maintainer sets it when preparing a release.

### Testing

Run the tests that match what you changed. Logs go to `dist\test-logs`.

| Changed area | Run |
|---|---|
| boot, services, network, panel, COM port, Wi-Fi | `.\test.ps1 -Mode bios`, `uefi`, `secureboot`, `direct` |
| GPU tests, 2D/3D graphics | `.\test.ps1 -Mode gpu` and `.\test.ps1 -Mode gui` |
| anything in the archeo edition, C tools, CPU/RAM tests | the same modes with `-Arch i386` as well |
| `syscheck/`, `aptester-system-check` | `.\test-syscheck.ps1` and `.\test-syscheck.ps1 -Debian12` |

Mention in the pull request which modes you ran and their results. If you tested on real hardware, describe the hardware.

The tests simulate faults (bad instruction results, flipped RAM bits, VRAM errors, disk media errors, audio dropouts). When you add a new check, add a simulated fault for it to the tests too, so the detection path is exercised and not only the passing path.

### Code guidelines

- **Never write to disks without explicit consent.** Tests and checks must be read-only. Anything that writes (such as `aptester-system-check repair --mode=auto`) must ask for confirmation in the panel and back up what it replaces.
- **Support both editions.** The main edition is Debian 13 on x86-64; the archeo edition is Debian 12 on i686 with Python 3.11 and older libraries. Do not use features that one of them lacks without a fallback, and guard CPU-specific code (SSE2, `CLFLUSH`, 64-bit operands) at run time.
- **Prefer a clear error to a false `OK`.** If a test cannot check something (no driver, virtual hardware, unsupported card), report that instead of passing.
- **Shell scripts** use Bash and `source /usr/local/lib/aptester/common.sh` for shared helpers.
- **Python** uses only the standard library and packages listed in `build/packages.list`.
- **C tools** must build with the compiler and libraries of both editions; they are compiled during the image build.
- **New packages** go into `build/packages.list`. Check that they exist in both Debian 12 (i386) and Debian 13 (amd64), or handle the difference.
- **Line endings:** all files in the repository use LF. Files under `rootfs/` and `build/` are executed on Linux, so CRLF would break them.
- **Language:** the user interface and test reports are in Polish, and existing code comments are in Polish without diacritics. New comments may be in English or Polish; keep user-facing strings in Polish to stay consistent, or note in the pull request that they need translating.

### Commit messages

Write a short summary line describing what changed and why, in English or Polish. Add details in the body if the change is not obvious.

## License

By contributing, you agree that your contributions are licensed under the [GNU General Public License v3.0](LICENSE), the same license as the project.
