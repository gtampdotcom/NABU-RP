#!/bin/bash
#
# Build the three ESP32 network-mode variants of the firmware alongside the main
# build: USB NCM only, WiFi + USB NCM, and WiFi only. Each variant is the working
# sdkconfig with the matching sdkconfig.mode_<mode> overlay applied on top, built
# in its own directory under build_variants/ so builds stay incremental, and the
# resulting binary is copied into release/ as tzpuPico_esp32_fw_<mode>_v<ver>.bin.
#
# Runs from CMakeLists.txt after the main build, before update_version.sh, so the
# variants embed the same version as the main binary. Set TZPU_NO_VARIANTS=1 to
# skip it for a quick development build.

# Resolve the esp32 project dir. CMake runs this from the build/ subdir, so step
# up when needed (same rule as make_release.sh, including the /project Docker mount).
PRJDIR=${PWD}
if [[ "${PWD}" != */tzpuPico/esp32 ]] && [[ "${PWD}" != "/project" ]]; then
    PRJDIR=$(dirname "${PWD}")
fi
if [[ "${PRJDIR}" != */tzpuPico/esp32 ]] && [[ "${PRJDIR}" != "/project" ]]; then
    echo "Wrong run directory (${PRJDIR})! Should be <project>/tzpuPico/esp32"
    exit 1
fi

if [[ -n "${TZPU_NO_VARIANTS}" ]]; then
    echo "Network-mode variants skipped (TZPU_NO_VARIANTS set)."
    exit 0
fi

VARDIR=${PRJDIR}/build_variants
RELEASEDIR=${PRJDIR}/release
MODES="ncm_only wifi_and_ncm wifi_only"
mkdir -p ${VARDIR} ${RELEASEDIR}

for MODE in ${MODES}; do
    BDIR=${VARDIR}/${MODE}
    OVERLAY=${PRJDIR}/sdkconfig.mode_${MODE}
    mkdir -p ${BDIR}

    # The variant's sdkconfig is regenerated from the working sdkconfig + overlay
    # whenever either changes; otherwise it is kept so the build is incremental.
    if [[ ! -f ${BDIR}/sdkconfig ]] || ! cmp -s ${PRJDIR}/sdkconfig ${BDIR}/sdkconfig.base || [[ ${OVERLAY} -nt ${BDIR}/sdkconfig ]]; then
        cp ${PRJDIR}/sdkconfig ${BDIR}/sdkconfig.base
        rm -f ${BDIR}/sdkconfig
    fi

    echo ""
    echo "Building network-mode variant: ${MODE}"
    idf.py -C ${PRJDIR} -B ${BDIR} \
           -DSDKCONFIG=${BDIR}/sdkconfig \
           -DSDKCONFIG_DEFAULTS="${BDIR}/sdkconfig.base;${OVERLAY}" \
           -DTZPU_VARIANT=${MODE} build
    if [[ $? != 0 ]]; then
        echo "Variant ${MODE} build failure!"
        exit 1
    fi

    # Kconfig can silently drop an overlay setting (unmet dependency, choice
    # conflict), so confirm each mode key really landed in the variant config.
    while read -r LINE; do
        if [[ "${LINE}" =~ ^(CONFIG_[A-Za-z0-9_]+)=y$ ]]; then
            grep -q "^${BASH_REMATCH[1]}=y$" ${BDIR}/sdkconfig && continue
        elif [[ "${LINE}" =~ ^#\ (CONFIG_[A-Za-z0-9_]+)\ is\ not\ set$ ]]; then
            grep -q "^${BASH_REMATCH[1]}=y$" ${BDIR}/sdkconfig || continue
        else
            continue
        fi
        echo "Variant ${MODE}: overlay setting '${LINE}' not honoured in ${BDIR}/sdkconfig!"
        exit 1
    done < ${OVERLAY}

    VERSION=$(sed -n 's/.*"project_version": *"\([^"]*\)".*/\1/p' ${BDIR}/project_description.json)
    cp ${BDIR}/main.bin ${RELEASEDIR}/tzpuPico_esp32_fw_${MODE}_v${VERSION}.bin
    echo "Variant ${MODE}: ${RELEASEDIR}/tzpuPico_esp32_fw_${MODE}_v${VERSION}.bin"
done
