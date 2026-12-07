# Test aptester-system-check (kontrola i naprawa systemu) na obrazach dyskow w kontenerze, bez budowania ISO.
# Wymaga Docker Desktop i Windowsa: probka prawdziwych plikow systemowych i katalogow podpisow pochodzi z tego
# komputera (tylko odczyt) i zostaje w dist\syscheck-fixture. Logi: dist\test-logs\syscheck.
#   .\test-syscheck.ps1
#   .\test-syscheck.ps1 -Debian12    to samo na Debianie 12 (Python 3.11 i narzedzia wersji archeo)
param([switch]$Debian12)
$ErrorActionPreference = "Continue"
$root = $PSScriptRoot
$fixture = "$root\dist\syscheck-fixture"
$logs = "$root\dist\test-logs\syscheck" + $(if ($Debian12) { "-bookworm" } else { "" })
$base = if ($Debian12) { "debian:bookworm-slim" } else { "debian:trixie-slim" }
$image = if ($Debian12) { "aptester-syscheck-test-bookworm" } else { "aptester-syscheck-test" }
New-Item -ItemType Directory -Force $logs | Out-Null

if (-not (Test-Path "$fixture\version.txt")) {
    py -3 -B "$root\test\syscheck\make-fixture.py" $fixture
    if ($LASTEXITCODE -ne 0) { throw "Nie udalo sie zebrac plikow Windows do testu." }
}
docker build -q --build-arg BASE=$base -t $image "$root\test\syscheck" | Out-Null
if ($LASTEXITCODE -ne 0) { throw "Nie udalo sie zbudowac obrazu testowego." }
docker run --rm --privileged `
    -v "${root}:/src:ro" -v "${fixture}:/fixture:ro" -v "${logs}:/out" `
    $image `
    bash -c "tr -d '\r' < /src/test/syscheck/run.sh > /tmp/run.sh && bash /tmp/run.sh"
exit $LASTEXITCODE
