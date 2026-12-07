# Testuje zbudowane ISO w QEMU (wymaga Docker Desktop). Logi trafiaja do dist\test-logs.
#   .\test.ps1                    tryb BIOS
#   .\test.ps1 -Mode uefi
#   .\test.ps1 -Mode secureboot
#   .\test.ps1 -Mode gpu          BIOS + karta graficzna
#   .\test.ps1 -Mode direct       BIOS + kabel wprost, bez DHCP
#   .\test.ps1 -Mode gui          BIOS + karta graficzna + pozycja menu "pelna grafika"
#   .\test.ps1 -Arch i386 ...     wersja archeo: 32-bitowy procesor, start z CD-ROM, dysk IDE, karty ISA
#   .\test.ps1 -Cpu pentium3,-pae inny model procesora QEMU (logi z przyrostkiem -cpu-...)
#   .\test.ps1 -Vga cirrus        inna karta graficzna QEMU (logi z przyrostkiem -vga-...)
#   .\test.ps1 -Diag skrypt.sh    zamiast testow: start systemu i skrypt przez SSH (wynik w test-<tryb>-diag.txt)
param(
    [ValidateSet("bios", "uefi", "secureboot", "gpu", "direct", "gui")]
    [string]$Mode = "bios",
    [ValidateSet("amd64", "i386")]
    [string]$Arch = "amd64",
    [string]$Password = "aptester",
    [string]$Cpu = "",
    [string]$Diag = "",
    [string]$Vga = ""
)

# Docker pisze postep na stderr, wiec o bledzie decyduje $LASTEXITCODE, a nie strumien bledow.
$ErrorActionPreference = "Continue"
$root = $PSScriptRoot
$pattern = if ($Arch -eq "i386") { "*-archeo-i386.iso" } else { "*-amd64.iso" }
$iso = Get-ChildItem "$root\dist\$pattern" | Sort-Object LastWriteTime | Select-Object -Last 1
if (-not $iso) { throw "Brak ISO ($pattern) w dist\. Najpierw uruchom .\build.ps1 -Arch $Arch" }
New-Item -ItemType Directory -Force "$root\dist\test-logs" | Out-Null

docker build -q -t aptester-test "$root\test" | Out-Null
if ($LASTEXITCODE -ne 0) { throw "Nie udalo sie zbudowac obrazu testowego." }

$diagArgs = @()
if ($Diag) {
    $diagFile = (Resolve-Path $Diag).Path
    $diagArgs = @("-e", "DIAG=1", "-v", "${diagFile}:/diag.sh:ro")
}

docker run --rm --privileged @diagArgs `
    -e "ISO=/iso/$($iso.Name)" -e "PASSWORD=$Password" -e "ARCH=$Arch" -e "QEMU_CPU=$Cpu" -e "QEMU_VGA=$Vga" `
    -v "${root}\dist:/iso:ro" `
    -v "${root}\test:/test:ro" `
    -v "${root}\dist\test-logs:/out" `
    aptester-test `
    bash -c "tr -d '\r' < /test/run-tests.sh > /tmp/run.sh && tr -d '\r' < /test/wsd-probe.py > /tmp/wsd-probe.py && tr -d '\r' < /test/serial-check.py > /tmp/serial-check.py && bash /tmp/run.sh $Mode"
exit $LASTEXITCODE
