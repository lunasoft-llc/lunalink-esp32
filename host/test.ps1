# Runs the host test suite in Docker. Usage (repo root): powershell -File host/test.ps1
$root = Split-Path $PSScriptRoot -Parent
docker build -q -t ll-host "$root/host" | Out-Null
docker run --rm -v "${root}:/src" -w /src ll-host sh host/run-tests.sh
exit $LASTEXITCODE
