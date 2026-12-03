#!/bin/bash
# Builds the demo firmware in the espressif/idf image (run inside the container, repo mounted at /src).
# Usage: esp-build.sh <build-dir> [extra sdkconfig lines...]
set -e
. $IDF_PATH/export.sh >/dev/null 2>&1
BUILD=$1; shift
rm -rf /work && mkdir -p /work && cp -r /src/components /work/components && cd /work/components/lunalink/examples/demo
rm -rf build sdkconfig managed_components
if printf '%s
' "$@" | grep -q 'CONFIG_LL_USE_TLS=y'; then
  # Throwaway certificates, only for the size measurement build.
  mkdir -p main/certs && cd main/certs
  openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout ca.key -out ca.pem -days 2 -subj "/CN=ll-test-ca" 2>/dev/null
  openssl req -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout client.key -out client.csr -subj "/CN=esp32-demo-node" 2>/dev/null
  openssl x509 -req -in client.csr -CA ca.pem -CAkey ca.key -CAcreateserial -out client.pem -days 2 2>/dev/null
  rm -f ca.key client.csr ca.srl; cd ../..
fi
: > sdkconfig.extra
for line in "$@"; do echo "$line" >> sdkconfig.extra; done
idf.py -B /work/$BUILD -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.extra" build 2>&1 | tail -${TAIL:-25}
idf.py -B /work/$BUILD size 2>&1 | tail -30
