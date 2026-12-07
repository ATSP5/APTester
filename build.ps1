# Buduje obraz ISO (wymaga Docker Desktop).
#   .\build.ps1                      wersja glowna: dist\aptester-<wersja>-amd64.iso
#   .\build.ps1 -Arch i386           wersja archeo (32-bit): dist\aptester-<wersja>-archeo-i386.iso
#   .\build.ps1 -Arch all            obie wersje
#   .\build.ps1 -Password "moje-haslo"
param(
    [string]$Password = "aptester",
    [ValidateSet("amd64", "i386", "all")]
    [string]$Arch = "amd64"
)

# Docker pisze postep na stderr, wiec o bledzie decyduje $LASTEXITCODE, a nie strumien bledow.
$ErrorActionPreference = "Continue"
$root = $PSScriptRoot
New-Item -ItemType Directory -Force "$root\dist" | Out-Null
$targets = if ($Arch -eq "all") { @("amd64", "i386") } else { @($Arch) }

foreach ($target in $targets) {
    if ($target -eq "i386") {
        # Kontener 32-bitowy: Debian 12 i386, uruchamiany natywnie na procesorze 64-bitowym.
        $image = "aptester-builder-i386"
        docker build --platform linux/386 -t $image -f "$root\build\Dockerfile.i386" "$root\build"
        $platform = @("--platform", "linux/386")
    } else {
        $image = "aptester-builder"
        docker build -t $image "$root\build"
        $platform = @()
    }
    if ($LASTEXITCODE -ne 0) { throw "Nie udalo sie zbudowac obrazu Dockera ($target)." }

    docker run --rm --privileged @platform `
        -e "APTESTER_PASSWORD=$Password" -e "APTESTER_ARCH=$target" `
        -v "${root}:/src:ro" `
        -v "${root}\dist:/out" `
        $image `
        bash -c "tr -d '\r' < /src/build/build-iso.sh | bash"
    if ($LASTEXITCODE -ne 0) { throw "Budowanie ISO nie powiodlo sie ($target)." }
}

Get-ChildItem "$root\dist\*.iso" | Sort-Object LastWriteTime | Select-Object Name, @{ n = "MB"; e = { [int]($_.Length / 1MB) } }
