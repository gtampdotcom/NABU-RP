#!/bin/bash

PRJDIR=$(dirname ${PWD})
ROOTDIR=/srv/dvlp/Projects/pico/projects
OLDVERSION=$(cat ${PRJDIR}/version.txt)
NEWVERSION=$(perl -e "$(echo "print $(cat ${PRJDIR}/version.txt)+0.01")")

echo "Backing up version (${OLDVERSION}) to ${PRJDIR}/versions/tzpuPico_esp32_${OLDVERSION}_$(date +'%y%m%d%H%M').tar.gz..."
# Ensure the optional, .gitignored dirs exist so tar doesn't abort on a fresh
# clone: 'docs' is an empty placeholder, and 'webfs' is generated later by
# make_filepack.sh (which runs AFTER this backup), so neither is present yet.
mkdir -p ${PRJDIR}/versions ${PRJDIR}/docs ${PRJDIR}/webfs
cd ${PRJDIR}
tar -czf ${PRJDIR}/versions/tzpuPico_esp32_${OLDVERSION}_$(date +'%y%m%d%H%M').tar.gz --exclude=build \
        backup_version.sh build_webfs_gz.sh CMakeLists.txt copy_to_nas.sh docs license.txt \
        main make_filepack.sh make_release.sh tzpuPico.cmake tzpuPico_partition_table.csv tzpuPico_version.txt \
        sdkconfig targets.cmake update_version.sh version.txt webfs
if [[ $? != 0 ]]; then
    echo "Backup failure!"
    cd ${PRJDIR}
    exit 1
fi
