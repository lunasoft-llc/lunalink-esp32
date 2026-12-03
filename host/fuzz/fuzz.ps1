# Runs the libFuzzer harnesses in Docker. Usage (repo root): powershell -File host/fuzz/fuzz.ps1 [-Seconds 60] [-Harness frame,msg]
# The corpus and any crash inputs stay in the ll-fuzz-out volume (docker run -v ll-fuzz-out:/tmp/ll-fuzz ... to inspect).
param([int]$Seconds = 60, [string[]]$Harness = @())
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
docker build -q -t ll-fuzz "$root/host/fuzz" | Out-Null
docker run --rm -v "${root}:/src" -v ll-fuzz-out:/tmp/ll-fuzz ll-fuzz sh /src/host/fuzz/run-fuzz.sh $Seconds @Harness
exit $LASTEXITCODE
