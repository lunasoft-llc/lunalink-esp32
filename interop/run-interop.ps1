# End-to-end check of the C node against a real LunaLink master (built from ..\LunaLink), both in Docker.
# Runs three scenarios: legacy (no 2.0 features), rev2 (goodbye, lz4-block, browse, events, master-delta, flash
# outbox) and tls (the same over TLS 1.3 with mutual TLS, a pinned server key and no-crc).
# Usage (repo root): powershell -File interop/run-interop.ps1 [-Scenario legacy|rev2|tls|all]
param([string]$Scenario = 'all')
$ErrorActionPreference = 'Continue'  # native stderr must not abort; exit codes are checked explicitly
$root = Split-Path $PSScriptRoot -Parent
$net = 'll-interop'
$certs = Join-Path ([IO.Path]::GetTempPath()) 'll-interop-certs'   # throwaway, never inside the repository

Write-Host '== build and test the C node'
docker build -q -t ll-host "$root/host" | Out-Null
docker run --rm -v "${root}:/src" -w /src ll-host sh host/run-tests.sh | Select-Object -Last 3
if ($LASTEXITCODE -ne 0) { throw 'host tests failed' }

Write-Host '== publish the master harness (restored on Windows, runs in Linux)'
dotnet publish "$root/interop/MasterHarness" -c Release -r linux-x64 --self-contained false -o "$root/interop/MasterHarness/bin/linux" -v q | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'harness publish failed (is ..\LunaLink buildable?)' }

Write-Host '== generate throwaway certificates (CA, server ll-master, client = node id)'
Remove-Item -Recurse -Force $certs -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $certs | Out-Null
$gen = @'
set -e
cd /certs
k="-newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes"
openssl req -x509 $k -keyout ca.key -out ca.pem -days 2 -subj /CN=ll-interop-ca 2>/dev/null
printf 'subjectAltName=DNS:ll-master\nextendedKeyUsage=serverAuth\n' > server.ext
openssl req $k -keyout server.key -out server.csr -subj /CN=ll-master 2>/dev/null
openssl x509 -req -in server.csr -CA ca.pem -CAkey ca.key -CAcreateserial -extfile server.ext -out server.pem -days 2 2>/dev/null
printf 'subjectAltName=URI:urn:lunalink:node:esp32-demo-node\nextendedKeyUsage=clientAuth\n' > client.ext
openssl req $k -keyout client.key -out client.csr -subj /CN=esp32-demo-node 2>/dev/null
openssl x509 -req -in client.csr -CA ca.pem -CAkey ca.key -CAcreateserial -extfile client.ext -out client.pem -days 2 2>/dev/null
openssl pkcs12 -export -inkey server.key -in server.pem -certfile ca.pem -out server.pfx -passout pass:test
openssl x509 -in server.pem -pubkey -noout | openssl pkey -pubin -outform der | openssl dgst -sha256 -hex | sed 's/.*= //' > server.pin
chmod a+r /certs/*
'@
[IO.File]::WriteAllText((Join-Path $certs 'gen.sh'), ($gen -replace "`r", ""))
docker run --rm -v "${certs}:/certs" ll-host sh /certs/gen.sh
if ($LASTEXITCODE -ne 0) { throw 'certificate generation failed' }
$pin = (Get-Content (Join-Path $certs 'server.pin')).Trim()

docker network inspect $net 2>$null | Out-Null
if ($LASTEXITCODE -ne 0) { docker network create $net | Out-Null }

function Invoke-Scenario([string]$name, [string[]]$nodeEnv, [string[]]$expectInNodeLog) {
  Write-Host ""
  Write-Host "=== scenario: $name"
  docker rm -f ll-master ll-node ll-node-nocert 2>$null | Out-Null
  docker volume rm ll-node-state 2>$null | Out-Null
  $masterArgs = @('-d', '--name', 'll-master', '--network', $net, '-e', "SCENARIO=$name", '-e', 'SCADA_DATA_DIR=/tmp/lunalink',
    '-e', 'CERT_DIR=/certs', '-v', "${certs}:/certs:ro", '-v', "$root/interop/MasterHarness/bin/linux:/app", '-w', '/app')
  docker run @masterArgs mcr.microsoft.com/dotnet/runtime:10.0 dotnet MasterHarness.dll | Out-Null
  Start-Sleep -Seconds 2
  $nodeArgs = @('-d', '--name', 'll-node', '--network', $net, '-v', "${root}:/src", '-v', 'll-node-state:/state', '-v', "${certs}:/certs:ro",
    '-e', 'LL_HOST=ll-master', '-e', 'LL_STATE_DIR=/state')
  foreach ($e in $nodeEnv) { $nodeArgs += @('-e', $e) }
  docker run @nodeArgs ll-host /src/build-host/demo_host | Out-Null
  if ($name -eq 'tls') {
    # a second node that presents no client certificate: the master must refuse it
    docker run -d --name ll-node-nocert --network $net -v "${root}:/src" -v "${certs}:/certs:ro" -e LL_HOST=ll-master -e LL_STATE_DIR=/tmp `
      -e LL_NODE_ID=nocert-node -e LL_TLS=1 -e LL_TLS_CA=/certs/ca.pem -e LL_TLS_SERVER_NAME=ll-master ll-host /src/build-host/demo_host | Out-Null
  }

  $restarted = $false; $stopped = $false
  $deadline = (Get-Date).AddMinutes(4)
  while ((Get-Date) -lt $deadline) {
    $log = (docker logs ll-master 2>&1) -join "`n"
    if (-not $restarted -and $log -cmatch '(?m)^RESTART_NODE') {
      Write-Host '== restarting node'
      docker restart -t 2 ll-node | Out-Null
      $restarted = $true
    }
    if (-not $stopped -and $log -cmatch '(?m)^STOP_NODE') {
      Write-Host '== stopping node (SIGTERM, expects Goodbye)'
      docker stop -t 5 ll-node | Out-Null
      $stopped = $true
    }
    if ($log -cmatch '(?m)^(ALL PASSED|\d+ FAILED)\s*$') { break }   # -cmatch: "Failed" in a PASS line must not match
    Start-Sleep -Milliseconds 500
  }

  Write-Host '== master'
  docker logs ll-master 2>&1 | Where-Object { $_ -match "\S" } | Out-Host
  $nodeLog = (docker logs ll-node 2>&1) -join "`n"
  Write-Host '== node (last lines)'
  docker logs ll-node 2>&1 | Select-Object -Last 8 | Out-Host
  $code = [int](docker wait ll-master)
  # the master cannot see some effects on the node: check them in the node log
  foreach ($pattern in $expectInNodeLog) {
    $ok = $nodeLog -match $pattern
    Write-Host ("{0}  node log has /{1}/" -f ($(if ($ok) { 'PASS' } else { 'FAIL' })), $pattern)
    if (-not $ok) { $code = 1 }
  }
  if ($name -eq 'rev2' -or $name -eq 'tls') {
    $remote = ([regex]::Matches($nodeLog, 'remote value tag=')).Count
    $ok = $remote -ge 12
    Write-Host ("{0}  node applied {1} master-delta values (expected 12 or more)" -f ($(if ($ok) { 'PASS' } else { 'FAIL' })), $remote)
    if (-not $ok) { $code = 1 }
  }
  docker rm -f ll-master ll-node ll-node-nocert 2>$null | Out-Null
  return $code
}

$features = 'LL_FEATURES=goodbye,lz4,browse,events,master-delta,no-crc'
$tlsEnv = @('LL_TLS=1', 'LL_TLS_CA=/certs/ca.pem', 'LL_TLS_CERT=/certs/client.pem', 'LL_TLS_KEY=/certs/client.key',
  'LL_TLS_SERVER_NAME=ll-master', "LL_TLS_PIN=$pin")
$failed = 0
if ($Scenario -in 'all', 'legacy') { $failed += [int](Invoke-Scenario 'legacy' @() @()) }
if ($Scenario -in 'all', 'rev2') {
  $failed += [int](Invoke-Scenario 'rev2' @($features, 'LL_FLASH_OUTBOX=1') @('event acknowledged by harness', 'goodbye sent', 'durable outbox'))
}
if ($Scenario -in 'all', 'tls') {
  $failed += [int](Invoke-Scenario 'tls' (@($features) + $tlsEnv) @('event acknowledged by harness', 'goodbye sent'))
}
Remove-Item -Recurse -Force $certs -ErrorAction SilentlyContinue
Write-Host ""
Write-Host ($(if ($failed -eq 0) { 'INTEROP: all scenarios passed' } else { "INTEROP: $failed scenario(s) failed" }))
exit $(if ($failed -eq 0) { 0 } else { 1 })
