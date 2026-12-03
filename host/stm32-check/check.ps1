# Compile check of the STM32 port in Docker (arm-none-eabi-gcc, stub headers). Compile-only: nothing runs.
# Usage (repo root): powershell -File host/stm32-check/check.ps1
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
docker build -q -t ll-stm32-check "$root/host/stm32-check" | Out-Null
docker run --rm -v "${root}:/src" ll-stm32-check sh /src/host/stm32-check/check.sh
exit $LASTEXITCODE
