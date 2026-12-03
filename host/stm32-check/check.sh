#!/bin/sh
# Compile check of the STM32 port with arm-none-eabi-gcc against minimal stub headers. Nothing is linked or run:
# the port is COMPILE-TESTED ONLY. Used inside the ll-stm32-check container (repo mounted at /src).
set -e
SRC=${SRC:-/src}
CORE=$SRC/components/lunalink
STUBS=$SRC/host/stm32-check/stubs
OUT=${OUT:-/tmp/ll-stm32}
mkdir -p "$OUT"
MCU=${MCU:-"-mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16"}
WARN="-Wall -Wextra -Werror"
INC="-I$CORE/include -I$CORE/third_party/mpack -I$CORE/third_party/lz4 -I$CORE/port/stm32/include -I$STUBS"
DEFS="-DMPACK_EXTENSIONS=0 -DMPACK_STDIO=0"
CC="arm-none-eabi-gcc $MCU -Os -ffunction-sections -fdata-sections -std=gnu11"

echo "== core (portable C, Cortex-M4)"
for f in $CORE/src/*.c; do $CC $WARN $INC $DEFS -c "$f" -o "$OUT/$(basename "$f" .c).o"; done
for f in $CORE/third_party/mpack/mpack.c $CORE/third_party/lz4/lz4.c; do
  $CC -Wall $INC $DEFS -c "$f" -o "$OUT/$(basename "$f" .c).o"   # vendored: warnings visible, never fatal
done

echo "== STM32 port: transport and clock, flash store"
$CC $WARN $INC $DEFS -c $CORE/port/stm32/ll_stm32_transport.c -o "$OUT/ll_stm32_transport.o"
$CC $WARN $INC $DEFS -c $CORE/port/stm32/ll_flash_store.c -o "$OUT/ll_flash_store.o"

echo "== STM32 port: HAL flash glue (F4 and L4 stubs)"
$CC $WARN $INC $DEFS -DLL_STM32_FAMILY_F4 -c $CORE/port/stm32/ll_stm32_flash_hal.c -o "$OUT/ll_stm32_flash_hal_f4.o"
$CC $WARN $INC $DEFS -DLL_STM32_FAMILY_L4 -c $CORE/port/stm32/ll_stm32_flash_hal.c -o "$OUT/ll_stm32_flash_hal_l4.o"

echo "== STM32 port: TLS 1.3 over mbedTLS (real mbedTLS headers)"
# only the mbedtls and psa header directories of the distribution, so that the glibc headers stay out
mkdir -p "$OUT/mbed-inc" && ln -sfn /usr/include/mbedtls "$OUT/mbed-inc/mbedtls" && ln -sfn /usr/include/psa "$OUT/mbed-inc/psa"
$CC $WARN $INC -I"$OUT/mbed-inc" $DEFS -DLL_STM32_TLS -c $CORE/port/stm32/ll_stm32_tls.c -o "$OUT/ll_stm32_tls.o"

echo "== Cortex-M7 (double precision FPU) core and port"
M7="-mcpu=cortex-m7 -mthumb -mfloat-abi=hard -mfpu=fpv5-d16"
for f in $CORE/src/ll_session.c $CORE/src/ll_dq.c $CORE/port/stm32/ll_stm32_transport.c $CORE/port/stm32/ll_flash_store.c; do
  arm-none-eabi-gcc $M7 -Os -std=gnu11 $WARN $INC $DEFS -c "$f" -o "$OUT/m7_$(basename "$f" .c).o"
done

echo "== sizes of the Cortex-M4 objects (text = flash, data and bss = RAM; static, without the application)"
cd "$OUT"
arm-none-eabi-size ll_*.o mpack.o lz4.o | sed 's/^/  /'
echo "STM32 compile check: OK"
