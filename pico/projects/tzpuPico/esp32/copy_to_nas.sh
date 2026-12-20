#!/bin/bash -x

ROOTDIR=/dvlp/Projects/pico/projects/tzpuPico
PRJDIR=${PWD}
if [[ "${PWD}" = "/srv${ROOTDIR}/esp32" ]]; then
    ROOTDIR=/srv/dvlp/Projects/pico/projects/tzpuPico
fi
if [[ "${PWD}" != "${ROOTDIR}/esp32" ]]; then
    PRJDIR=$(dirname ${PWD})
fi
if [[ "${PRJDIR}" != "${ROOTDIR}/esp32" ]] && [[ "${PRJDIR}" != "/project" ]]; then
    echo "Wrong run directory (${PRJDIR})! Should be <project>/esp32"
    exit -1
fi
SRVDIR=/srv2/build

# main.bin must be the USB NCM only image (no WiFi radio). Refuse to publish a
# WiFi build under that name; the WiFi images exist only as named variants.
if grep -q '^#define CONFIG_IF_WIFI_ENABLED 1' ${PRJDIR}/build/config/sdkconfig.h; then
    echo "build/main.bin has WiFi enabled (CONFIG_IF_WIFI_ENABLED in sdkconfig). main.bin must be NCM only, not published!"
    exit 1
fi
VERSION=$(perl -e "$(echo "print $(cat ${PRJDIR}/version.txt)-0.01")")

cp ${PRJDIR}/build/main.bin ${SRVDIR}/tzpuPico_esp32_fw_v${VERSION}.bin
cp ${PRJDIR}/build/main.bin ${SRVDIR}/main.bin
cp ${PRJDIR}/build/main.bin ${SRVDIR}/sd_card.bin
cp ${PRJDIR}/build/bootloader/bootloader.bin ${SRVDIR}/esp32_bootloader.bin
cp ${PRJDIR}/filepack*gz ${SRVDIR}/

# Network-mode variants built by make_variants.sh: a versioned copy plus a fixed
# name (main_<mode>.bin) alongside main.bin. main.bin above is the same NCM only
# image as main_ncm_only.bin; the WiFi images only ever carry their mode in the
# name. Skipped if a variant wasn't built
# (e.g. TZPU_NO_VARIANTS was set).
for MODE in ncm_only wifi_and_ncm wifi_only; do
    if [[ -f ${PRJDIR}/build_variants/${MODE}/main.bin ]]; then
        cp ${PRJDIR}/build_variants/${MODE}/main.bin ${SRVDIR}/tzpuPico_esp32_fw_${MODE}_v${VERSION}.bin
        cp ${PRJDIR}/build_variants/${MODE}/main.bin ${SRVDIR}/main_${MODE}.bin
    else
        echo "Variant ${MODE} not built, not copied."
    fi
done
