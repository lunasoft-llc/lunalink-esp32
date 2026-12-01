# End-to-end check of the C node against a real LunaLink 1.1.3 master, both in Docker.
# Usage (repo root): powershell -File interop/run-interop.ps1
$ErrorActionPreference = 'Continue'  # native stderr must not abort; exit codes are checked explicitly
$root = Split-Path $PSScriptRoot -Parent
$net = 'll-interop'

Write-Host '== build and test the C node'
docker build -q -t ll-host "$root/host" | Out-Null
docker run --rm -v "${root}:/src" -w /src ll-host sh host/run-tests.sh | Select-Object -Last 3
if ($LASTEXITCODE -ne 0) { throw 'host tests failed' }

Write-Host '== publish the master harness (restored on Windows, runs in Linux)'
dotnet publish "$root/interop/MasterHarness" -c Release -r linux-x64 --self-contained false -o "$root/interop/MasterHarness/bin/linux" -v q | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'harness publish failed' }

docker rm -f ll-master ll-node 2>$null | Out-Null
docker volume rm ll-node-state 2>$null | Out-Null
docker network inspect $net 2>$null | Out-Null
if ($LASTEXITCODE -ne 0) { docker network create $net | Out-Null }

Write-Host '== start master and node'
docker run -d --name ll-master --network $net -e SCADA_DATA_DIR=/tmp/lunalink -v "$root/interop/MasterHarness/bin/linux:/app" -w /app `
  mcr.microsoft.com/dotnet/runtime:10.0 dotnet MasterHarness.dll | Out-Null
Start-Sleep -Seconds 2
docker run -d --name ll-node --network $net -v "${root}:/src" -v ll-node-state:/state `
  -e LL_HOST=ll-master -e LL_STATE_DIR=/state ll-host /src/build-host/demo_host | Out-Null

$restarted = $false
$deadline = (Get-Date).AddMinutes(4)
while ((Get-Date) -lt $deadline) {
  $log = (docker logs ll-master 2>&1) -join "`n"
  if (-not $restarted -and $log -cmatch '(?m)^RESTART_NODE') {
    Write-Host '== restarting node'
    docker restart -t 2 ll-node | Out-Null
    $restarted = $true
  }
  if ($log -cmatch '(?m)^(ALL PASSED|\d+ FAILED)\s*$') { break }   # -cmatch: "Failed" in a PASS line must not match
  Start-Sleep -Milliseconds 500
}

Write-Host '== master'
docker logs ll-master 2>&1 | Where-Object { $_ -match "\S" }
Write-Host '== node (last lines)'
docker logs ll-node 2>&1 | Select-Object -Last 8
$code = [int](docker wait ll-master)
docker rm -f ll-master ll-node 2>$null | Out-Null
exit $code
