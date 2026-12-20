#!/bin/bash

# Resolve the esp32 project dir. CMake runs this from the build/ subdir, so step
# up when needed. Match any host path ending in /tzpuPico/esp32 (native Windows/
# Linux/macOS) or the /project Docker mount — not a hardcoded dev path.
PRJDIR=${PWD}
if [[ "${PWD}" != */tzpuPico/esp32 ]]; then
    PRJDIR=$(dirname "${PWD}")
fi
if [[ "${PRJDIR}" != */tzpuPico/esp32 ]] && [[ "${PRJDIR}" != "/project" ]]; then
    echo "Wrong run directory (${PRJDIR})! Should be <project>/tzpuPico/esp32"
    exit 1
fi
RELEASEDIR=${PRJDIR}/release
VERSION=$(perl -e "$(echo "print $(cat ${PRJDIR}/version.txt)-0.00")")

mkdir -p ${RELEASEDIR}

# main.bin must be the USB NCM only image (no WiFi radio). Refuse to publish a
# WiFi build under that name; the WiFi images exist only as named variants.
if grep -q '^#define CONFIG_IF_WIFI_ENABLED 1' ${PRJDIR}/build/config/sdkconfig.h; then
    echo "build/main.bin has WiFi enabled (CONFIG_IF_WIFI_ENABLED in sdkconfig). main.bin must be NCM only, not published!"
    exit 1
fi
cp ${PRJDIR}/build/main.bin ${RELEASEDIR}/tzpuPico_esp32_fw_v${VERSION}.bin

# Filepacks are only generated when a change occurs. make_filepack.sh writes
# them to PRJDIR (not the build/ dir this script runs from), so look there.
if ls ${PRJDIR}/filepack*gz >/dev/null 2>&1; then
    cp ${PRJDIR}/filepack*gz ${RELEASEDIR}/
fi
