#!/bin/bash
#########################################################################################################
## Copyright (c) 2019-2026 Philip Smart <info@eaw.app>
## Licensed under the GNU General Public License v3. See LICENSE-SOFTWARE.txt.
##
## Usage:
##   build_tzpuPico.sh                  — build all targets (BaseZ80 + SharpZ80 + AmstradZ80)
##   build_tzpuPico.sh amstrad          — build AmstradZ80 targets only
##   build_tzpuPico.sh sharp            — build SharpZ80 targets only
##   build_tzpuPico.sh base             — build BaseZ80 targets only
##   build_tzpuPico.sh open             — build OpenZ80 targets only
##   build_tzpuPico.sh 6502             — build pico6502 (Base6502) targets only
##   build_tzpuPico.sh 6809             — build pico6809 (Base6809) targets only
##   build_tzpuPico.sh dragon           — build pico6809 Dragon6809 (Dragon 32/64 persona) targets only
##   build_tzpuPico.sh DEBUG            — build all targets in debug mode
##   build_tzpuPico.sh amstrad DEBUG    — build AmstradZ80 in debug mode
##   build_tzpuPico.sh ALL              — build RP2350 + ESP32
#########################################################################################################

export PICO_PATH=/dvlp/Projects/pico/
export PICO_SDK_PATH=${PICO_PATH}/pico-sdk/
export PICO_SDK_EXAMPLE_PATH=${PICO_PATH}/pico-examples/
export PICO_SDK_PROJECTS_PATH=${PICO_PATH}/projects/
export PICO_SDK_PROJECTS_PATH_PICO=${PICO_PATH}/projects/tzpuPico
export PICO_SDK_PROJECTS_PATH_PICOESP32=${PICO_PATH}/projects/tzpuPico/esp32
export NAS_DST=/srv2/build/

# ---------------------------------------------------------------------------
# Parse arguments: target filter and build type.
# ---------------------------------------------------------------------------
BUILD_TYPE=""
TARGET_FILTER=""
BUILD_ESP32=0
BUILD_RP2350=1

for arg in "$@"; do
    # Lowercase portably: ${arg,,} is bash 4.0+, but macOS ships bash 3.2 where
    # it is a fatal "bad substitution". tr works on every shell/version.
    arg_lc=$(printf '%s' "$arg" | tr '[:upper:]' '[:lower:]')
    case "$arg_lc" in       # lowercase comparison
        amstrad)        TARGET_FILTER="AmstradZ80" ;;
        sharp)          TARGET_FILTER="SharpZ80"   ;;
        tatung)         TARGET_FILTER="TatungZ80"  ;;
        nabu)           TARGET_FILTER="NabuZ80"    ;;
        base)           TARGET_FILTER="BaseZ80"    ;;
        open)           TARGET_FILTER="OpenZ80"    ;;
        6502|base6502)  TARGET_FILTER="Base6502"   ;;  # pico6502 — only present when the Base6502 tree is checked out.
        6809|base6809)  TARGET_FILTER="Base6809"   ;;  # pico6809 — MC6809 / HD6309 (Base6809).
        dragon|dragon6809) TARGET_FILTER="Dragon6809" ;;  # pico6809 — the Dragon 32/64 persona + virtual DragonDOS / cassette.
        debug)          BUILD_TYPE="Debug"         ;;
        all)            BUILD_ESP32=1              ;;  # RP2350 + ESP32
        esp32|esponly)  BUILD_ESP32=1; BUILD_RP2350=0 ;;  # ESP32 only
        *)        echo "Unknown argument: $arg"
                  echo "Usage: $0 [amstrad|sharp|tatung|nabu|base|open|6502|6809|dragon] [DEBUG] [ALL|ESP32]"
                  echo "  ALL    — build all RP2350 targets and the ESP32 firmware"
                  echo "  ESP32  — build only the ESP32 firmware (skip RP2350)"
                  exit 1 ;;
    esac
done

if [[ $BUILD_RP2350 -eq 0 ]]; then
    echo "****************************************************************************"
    echo "* Building tzpuPico — ESP32 firmware only                                  "
    echo "****************************************************************************"
elif [[ -n "$TARGET_FILTER" ]]; then
    echo "****************************************************************************"
    echo "* Building tzpuPico — ${TARGET_FILTER} only                                "
    echo "****************************************************************************"
else
    echo "****************************************************************************"
    echo "* Building tzpuPico — all targets                                          "
    echo "****************************************************************************"
fi
echo ""

# ===========================================================================
# RP2350 build — skipped entirely when building the ESP32 firmware only.
# ===========================================================================
if [[ $BUILD_RP2350 -eq 1 ]]; then

OLDVERSION=$(cat ${PICO_SDK_PROJECTS_PATH_PICO}/version.txt)
NEWVERSION=$(perl -e "$(echo "print $(cat ${PICO_SDK_PROJECTS_PATH_PICO}/version.txt)+0.001")")

echo "Building tzpuPico..."
cd ${PICO_SDK_PROJECTS_PATH_PICO}/

echo "Backing up version (${OLDVERSION}) to ${PICO_SDK_PROJECTS_PATH}/versions/pz80_${OLDVERSION}_$(date +'%y%m%d%H%M').tar.gz..."
BACKUP_FILES="src version.txt CMakeLists.txt"
[[ -f pico_sdk_import.cmake ]]    && BACKUP_FILES="$BACKUP_FILES pico_sdk_import.cmake"
[[ -f pico_extras_import.cmake ]] && BACKUP_FILES="$BACKUP_FILES pico_extras_import.cmake"
mkdir -p ${PICO_SDK_PROJECTS_PATH}/versions
tar -cvzf ${PICO_SDK_PROJECTS_PATH}/versions/pz80_${OLDVERSION}_$(date +'%y%m%d%H%M').tar.gz \
       	$BACKUP_FILES
if [[ $? != 0 ]]; then
    echo "Backup failure!"
    cd ${PICO_PATH}
    exit 1
fi

# Ensure our versions of board etc are in the SDK.
cp ${PICO_PATH}/picoZ80.h.tmpl ${PICO_SDK_PATH}/src/boards/include/boards/picoZ80.h

# Prepare build directory.
rm -fr build
mkdir -p build
cd build
if [[ "$BUILD_TYPE" == "Debug" ]]; then
    cmake -DCMAKE_BUILD_TYPE=Debug -DPICO_COPY_TO_RAM=0 -DPICO_PLATFORM=rp2350-arm-s -DPICO_BOARD=picoZ80 ..
else
    cmake -DPICO_COPY_TO_RAM=0 -DPICO_PLATFORM=rp2350-arm-s -DPICO_BOARD=picoZ80 ..
fi
if [[ $? != 0 ]]; then
    echo "CMAKE failure!"
    cd ${PICO_PATH}
    exit 2
fi

# Build targets — filtered or all.
make clean
if [[ -n "$TARGET_FILTER" ]]; then
    # Build only the 4 variants of the selected model.
    make ${TARGET_FILTER}_0x10020000 \
         ${TARGET_FILTER}_0x10020000_DBGSH \
         ${TARGET_FILTER}_0x10520000 \
         ${TARGET_FILTER}_0x10520000_DBGSH \
         -j4
else
    make -j4
fi
if [[ $? != 0 ]]; then
    echo "Build failure!"
    cd ${PICO_PATH}
    exit 3
fi

# Update the global project version only when building all targets.
# Per-model versions advance at configure time, only when a file that model compiles
# has changed (src/model/version.cmake, signatures in each model's version.sig).
if [[ -z "$TARGET_FILTER" ]]; then
    echo ${NEWVERSION} > ${PICO_SDK_PROJECTS_PATH_PICO}/version.txt
fi
cd ..

echo "Copying binaries to project dir..."
echo ""
mkdir -p ${PICO_SDK_PROJECTS_PATH_PICO}/fw/uf2/
mkdir -p ${PICO_SDK_PROJECTS_PATH_PICO}/fw/bin/
for f in $(find ${PICO_SDK_PROJECTS_PATH_PICO}/src/model/* -maxdepth 0 -type d)
do
    FILE=$(basename $f)

    # Skip models that don't match the target filter.
    if [[ -n "$TARGET_FILTER" && "$FILE" != "$TARGET_FILTER" ]]; then
        continue
    fi

    # Skip directories without version.txt (e.g. old, Bootloader).
    if [[ ! -f "${f}/version.txt" ]]; then
        continue
    fi

    VERSION=$(perl -e "$(echo "print $(cat ${f}/version.txt)-0.001")")
    echo "Target: ${FILE} v${VERSION}"
    if [ -f ${PICO_SDK_PROJECTS_PATH_PICO}/build/bin/model/${FILE}/${FILE}.uf2 ]; then
      cp ${PICO_SDK_PROJECTS_PATH_PICO}/build/bin/model/${FILE}/${FILE}.uf2 ${PICO_SDK_PROJECTS_PATH_PICO}/fw/uf2/${FILE}_${VERSION}.uf2
    fi
    if [ -f ${PICO_SDK_PROJECTS_PATH_PICO}/build/bin/model/${FILE}/${FILE}.bin ]; then
      cp ${PICO_SDK_PROJECTS_PATH_PICO}/build/bin/model/${FILE}/${FILE}.bin ${PICO_SDK_PROJECTS_PATH_PICO}/fw/bin/${FILE}_${VERSION}.bin
    else
      for vf in $(ls -1 ${PICO_SDK_PROJECTS_PATH_PICO}/build/bin/model/${FILE}/${FILE}*.bin 2>/dev/null)
      do
	VARIANTNAME=$(basename ${vf} .bin | sed "s/${FILE}_//g")
        cp ${PICO_SDK_PROJECTS_PATH_PICO}/build/bin/model/${FILE}/${FILE}_${VARIANTNAME}.bin ${PICO_SDK_PROJECTS_PATH_PICO}/fw/bin/${FILE}_${VARIANTNAME}_${VERSION}.bin
      done
    fi
    if [[ -d ${NAS_DST} ]]; then
        if [ -f ${PICO_SDK_PROJECTS_PATH_PICO}/build/bin/model/${FILE}/${FILE}.uf2 ]; then
          cp ${PICO_SDK_PROJECTS_PATH_PICO}/build/bin/model/${FILE}/${FILE}.uf2 ${NAS_DST}/${FILE}_${VERSION}.uf2
        fi
        if [ -f ${PICO_SDK_PROJECTS_PATH_PICO}/build/bin/model/${FILE}/${FILE}.bin ]; then
          cp ${PICO_SDK_PROJECTS_PATH_PICO}/build/bin/model/${FILE}/${FILE}.bin ${NAS_DST}/${FILE}_${VERSION}.bin
        else
          for vf in $(ls -1 ${PICO_SDK_PROJECTS_PATH_PICO}/build/bin/model/${FILE}/${FILE}*.bin 2>/dev/null)
          do
	    VARIANTNAME=$(basename ${vf} .bin | sed "s/${FILE}_//g")
            cp ${PICO_SDK_PROJECTS_PATH_PICO}/build/bin/model/${FILE}/${FILE}_${VARIANTNAME}.bin ${NAS_DST}/${FILE}_${VARIANTNAME}_${VERSION}.bin
          done
	fi
    fi
done
ls -lart ${PICO_SDK_PROJECTS_PATH_PICO}/fw/uf2/ ${PICO_SDK_PROJECTS_PATH_PICO}/fw/bin/

# Move previous target binaries to old/ before copying the new ones.
if [[ -d ${NAS_DST} ]]; then
    mkdir -p ${NAS_DST}/old
    mv ${NAS_DST}/Base*.bin ${NAS_DST}/Base*.uf2 \
    mv ${NAS_DST}/Apple*.bin ${NAS_DST}/Apple*.uf2 \
       ${NAS_DST}/BBC*.bin ${NAS_DST}/BBC*.uf2 \
       ${NAS_DST}/Open*.bin ${NAS_DST}/Open*.uf2 \
       ${NAS_DST}/Sharp*.bin ${NAS_DST}/Sharp*.uf2 \
       ${NAS_DST}/Amstrad*.bin ${NAS_DST}/Amstrad*.uf2 \
       ${NAS_DST}/Tatung*.bin ${NAS_DST}/Tatung*.uf2 \
       ${NAS_DST}/Nabu*.bin ${NAS_DST}/Nabu*.uf2 \
       ${NAS_DST}/filepack_*.gz \
       ${NAS_DST}/tzpuPico_esp32_fw*.bin \
       ${NAS_DST}/old/ 2>/dev/null

    cp ${PICO_SDK_PROJECTS_PATH_PICO}/fw/uf2/* ${NAS_DST}/ 2>/dev/null
    cp ${PICO_SDK_PROJECTS_PATH_PICO}/fw/bin/* ${NAS_DST}/ 2>/dev/null
fi

mkdir -p ${PICO_SDK_PROJECTS_PATH_PICO}/fw/uf2.bak
mkdir -p ${PICO_SDK_PROJECTS_PATH_PICO}/fw/bin.bak
mv ${PICO_SDK_PROJECTS_PATH_PICO}/fw/uf2/* ${PICO_SDK_PROJECTS_PATH_PICO}/fw/uf2.bak/ 2>/dev/null
mv ${PICO_SDK_PROJECTS_PATH_PICO}/fw/bin/* ${PICO_SDK_PROJECTS_PATH_PICO}/fw/bin.bak/ 2>/dev/null

fi   # end RP2350 build (BUILD_RP2350)

# ---------------------------------------------------------------------------
# Build the ESP32 firmware. The setup script lets the user install ESP-IDF
# either natively or via Docker. This project is pinned to ESP-IDF v5.4, so
# Docker (which provides exactly that version) is PREFERRED; a native install
# is only used as a fallback when Docker is unavailable, and is version-checked
# because a developer's native idf.py may be a different release.
# Order of preference: Docker espressif/idf:release-v5.4 > native ESP-IDF.
# ---------------------------------------------------------------------------
build_esp32_fw() {
    local esp_dir="$1"
    cd "${esp_dir}/" || { echo "ESP32 project dir not found: ${esp_dir}"; return 1; }

    # 1. Docker — preferred (pins ESP-IDF v5.4 regardless of the host setup).
    if command -v docker &>/dev/null && docker info &>/dev/null; then
        echo "ESP32: building with Docker (espressif/idf:release-v5.4)."
        # Attach a TTY only when one is present. `docker run -it` without a TTY
        # (script run piped / redirected / from another tool) aborts with
        # "the input device is not a TTY", which looks like the build was skipped.
        local docker_tty=""
        [ -t 1 ] && docker_tty="-t"
        # As the calling user, so the build tree (build/, webfs/, config/, the filepack) stays theirs - run
        # as root it left root-owned files the next native step could not replace. HOME=/tmp: the IDF tools
        # need a writable home, and the uid has no passwd entry in the image (a harmless warning says so).
        docker run --rm --privileged -u "$(id -u):$(id -g)" -e HOME=/tmp \
            --volume /dev:/dev --volume /sys:/sys:ro --volume /dev/bus/usb:/dev/bus/usb \
            -v "$PWD":/project -w /project ${docker_tty} \
            espressif/idf:release-v5.4 idf.py clean build
        return $?
    fi

    # 2. Native ESP-IDF fallback. Activate it if not already on PATH — honour
    #    IDF_PATH first, then the common install locations.
    if ! command -v idf.py &>/dev/null; then
        local idf_export
        for idf_export in \
            "${IDF_PATH:+${IDF_PATH}/export.sh}" \
            "${HOME}/esp/esp-idf/export.sh" \
            "${HOME}/esp/v5.4/esp-idf/export.sh" \
            "${HOME}/esp-idf/export.sh" \
            "/opt/esp-idf/export.sh"
        do
            [[ -n "${idf_export}" && -f "${idf_export}" ]] || continue
            echo "ESP32: Docker unavailable — activating native ESP-IDF via ${idf_export}"
            # shellcheck disable=SC1090
            source "${idf_export}" >/dev/null 2>&1
            command -v idf.py &>/dev/null && break
        done
    fi

    if command -v idf.py &>/dev/null; then
        # Warn (but don't block) if the native toolchain isn't the v5.4 the
        # project is built against — the build may fail or be incompatible.
        local idf_ver
        idf_ver="$(idf.py --version 2>/dev/null)"
        if [[ "${idf_ver}" != *v5.4* ]]; then
            echo "WARNING: native ESP-IDF is '${idf_ver:-unknown}', but this project targets v5.4."
            echo "         The build may fail or produce an incompatible image. Install/start"
            echo "         Docker to build against the pinned espressif/idf:release-v5.4 image."
        fi
        echo "ESP32: building with native ESP-IDF (${idf_ver:-version unknown})."
        idf.py clean build
        return $?
    fi

    # 3. Neither route available.
    echo "ESP32 build skipped: Docker is not available and no native ESP-IDF was found."
    echo "  Preferred — install/start Docker: https://docs.docker.com/engine/install/"
    echo "  Or install ESP-IDF v5.4 natively: https://docs.espressif.com/projects/esp-idf/en/v5.4/esp32s3/get-started/"
    return 1
}

if [[ $BUILD_ESP32 -eq 1 ]]; then
    build_esp32_fw "${PICO_SDK_PROJECTS_PATH_PICOESP32}"
    if [[ $? != 0 ]]; then
        echo "ESP32 build failure!"
        cd ${PICO_PATH}
        exit 4
    fi
fi

# Save the esp32 backups too, out of the main dev tree.
mkdir -p ${PICO_SDK_PROJECTS_PATH}/versions/
mv ${PICO_SDK_PROJECTS_PATH_PICOESP32}/versions/* ${PICO_SDK_PROJECTS_PATH}/versions/ 2>/dev/null
if [[ -d ${NAS_DST}/../dvlp ]]; then
    rsync -ah ${PICO_SDK_PROJECTS_PATH}/versions/ ${NAS_DST}/../dvlp/versions/ 2>/dev/null
fi

echo ""
echo "****************************************************************************"
echo "* End of tzpuPico build...                                                 *"
echo "****************************************************************************"
