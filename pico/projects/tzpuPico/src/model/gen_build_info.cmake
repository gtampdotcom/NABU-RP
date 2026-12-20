# ---------------------------------------------------------------------------
# gen_build_info.cmake
#
# Writes a build_info.h containing a build timestamp and a git description.
# Run on EVERY build (via an ALL custom target) so the firmware always carries
# a stamp that changes whenever it is recompiled — making it unambiguous which
# build is on the device, even for driver-only incremental rebuilds where the
# version.txt counter does not advance.
#
# Invoked as:
#   cmake -DOUTFILE=<path/build_info.h> -DSRCDIR=<repo root> -P gen_build_info.cmake
# ---------------------------------------------------------------------------

string(TIMESTAMP _bi_ts "%Y-%m-%d %H:%M:%S")

# Best-effort git description (hash + dirty flag). Falls back gracefully when
# git or the repo is unavailable (e.g. a source export).
set(_bi_git "nogit")
find_program(_bi_git_exe git)
if(_bi_git_exe)
    execute_process(
        COMMAND "${_bi_git_exe}" -C "${SRCDIR}" describe --always --dirty --abbrev=8
        OUTPUT_VARIABLE _bi_git_out
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _bi_git_rc)
    if(_bi_git_rc EQUAL 0 AND NOT _bi_git_out STREQUAL "")
        set(_bi_git "${_bi_git_out}")
    endif()
endif()

file(WRITE "${OUTFILE}"
"/* Auto-generated on every build by gen_build_info.cmake — do not edit. */
#ifndef BUILD_INFO_H
#define BUILD_INFO_H
#define BUILD_TIMESTAMP \"${_bi_ts}\"
#define BUILD_GITHASH   \"${_bi_git}\"
#endif
")
