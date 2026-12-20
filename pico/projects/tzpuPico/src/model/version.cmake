# ---------------------------------------------------------------------------
# Per-model build version.
#
# A model's version.txt advances (by 0.001) only when a file that model actually
# compiles has changed, so an Econet driver edit bumps the 6502 models and leaves
# every Z80 model alone.
#
# The file set comes from the compiler itself: `gcc -MM -MG` over the model's
# sources, run with the model's own defines (once without and once with
# INCLUDE_DBGSH, as both variants ship). #ifdef'd includes therefore resolve the
# same way as in the real build. Generated headers (*.pio.h, build_info.h) and
# SDK headers are skipped. The .pio programs, linker scripts and the model's own
# CMakeLists.txt are added as explicit inputs.
#
# Each file is hashed by content (CR stripped, so a Windows checkout matches),
# and the list of "sha256 path" lines is kept in the model's version.sig next to
# version.txt. A different list bumps the version and rewrites version.sig; a
# missing version.sig is just recorded, without a bump. Being content based, a
# fresh clone, a checkout or a touched file does not bump anything.
#
# This runs at configure time, so the bumped version is the one compiled into
# the same build. Every file in the set is a configure dependency, so editing one
# re-runs configure on the next incremental make as well.
#
#   tzpu_model_version(<model dir> <out var>
#                      SOURCES <.c files> DEFINES <defines> INPUTS <other files>)
# ---------------------------------------------------------------------------

# Hash cache shared by all models in one configure run (most files are common).
function(_tzpu_file_sha FILE OUT)
    string(MD5 _key "${FILE}")
    get_property(_sha GLOBAL PROPERTY _TZPU_SHA_${_key})
    if(NOT _sha)
        file(READ "${FILE}" _content)
        string(REPLACE "\r" "" _content "${_content}")
        string(SHA256 _sha "${_content}")
        set_property(GLOBAL PROPERTY _TZPU_SHA_${_key} ${_sha})
    endif()
    set(${OUT} ${_sha} PARENT_SCOPE)
endfunction()

# Same arithmetic as the old `perl -e "print <ver>+0.001"`: 1.169 -> 1.17, 1.999 -> 2.
function(_tzpu_bump_version VER OUT)
    if(NOT VER MATCHES "^([0-9]+)(\\.([0-9]*))?$")
        message(FATAL_ERROR "version.txt holds '${VER}', expected <major>.<fraction>")
    endif()
    set(_major ${CMAKE_MATCH_1})
    set(_frac "${CMAKE_MATCH_3}000")
    string(SUBSTRING "${_frac}" 0 3 _frac)
    string(REGEX REPLACE "^0+([0-9])" "\\1" _frac "${_frac}")
    math(EXPR _n "${_major} * 1000 + ${_frac} + 1")
    math(EXPR _major "${_n} / 1000")
    math(EXPR _frac "${_n} % 1000 + 1000")
    string(SUBSTRING "${_frac}" 1 3 _frac)
    string(REGEX REPLACE "0+$" "" _frac "${_frac}")
    if(_frac STREQUAL "")
        set(${OUT} "${_major}" PARENT_SCOPE)
    else()
        set(${OUT} "${_major}.${_frac}" PARENT_SCOPE)
    endif()
endfunction()

function(tzpu_model_version MODEL_DIR OUT_VER)
    cmake_parse_arguments(V "" "" "SOURCES;DEFINES;INPUTS" ${ARGN})
    get_filename_component(_root "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
    get_filename_component(_model "${MODEL_DIR}" NAME)

    file(STRINGS "${MODEL_DIR}/version.txt" _ver LIMIT_COUNT 1)

    # Project include paths: the directory's, plus the Z80 library and Zeta headers
    # (added after src/ is configured, so not yet in the property).
    get_property(_incs DIRECTORY PROPERTY INCLUDE_DIRECTORIES)
    list(APPEND _incs "${_root}/Z80/API" "${_root}/Zeta/API")
    set(_flags)
    foreach(_i ${_incs})
        list(APPEND _flags "-I${_i}")
    endforeach()
    foreach(_d ${V_DEFINES})
        list(APPEND _flags "-D${_d}")
    endforeach()

    set(_files ${V_SOURCES} ${V_INPUTS})
    foreach(_extra "" "-DINCLUDE_DBGSH")
        execute_process(
            COMMAND ${CMAKE_C_COMPILER} -MM -MG ${_flags} ${_extra} ${V_SOURCES}
            OUTPUT_VARIABLE _mm
            ERROR_VARIABLE  _err
            RESULT_VARIABLE _rc)
        if(NOT _rc EQUAL 0)
            message(WARNING "${_model}: dependency scan failed, version left at ${_ver}:\n${_err}")
            set(${OUT_VER} ${_ver} PARENT_SCOPE)
            return()
        endif()
        string(REPLACE "\\\n" " " _mm "${_mm}")
        string(REGEX REPLACE "[ \t\r\n]+" ";" _mm "${_mm}")
        foreach(_t ${_mm})
            if(NOT _t MATCHES ":$" AND IS_ABSOLUTE "${_t}")
                list(APPEND _files "${_t}")
            endif()
        endforeach()
    endforeach()

    # Normalise, keep only project files (not the SDK), and sort by project path.
    set(_rels)
    foreach(_f ${_files})
        get_filename_component(_f "${_f}" ABSOLUTE)
        if(EXISTS "${_f}" AND NOT IS_DIRECTORY "${_f}")
            file(RELATIVE_PATH _rel "${_root}" "${_f}")
            if(NOT _rel MATCHES "^\\.\\.")
                list(APPEND _rels "${_rel}")
            endif()
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _rels)
    list(SORT _rels)

    set(_sig "")
    set(_deps)
    foreach(_rel ${_rels})
        _tzpu_file_sha("${_root}/${_rel}" _sha)
        string(APPEND _sig "${_sha} ${_rel}\n")
        list(APPEND _deps "${_root}/${_rel}")
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 ${_deps} "${MODEL_DIR}/version.txt" "${MODEL_DIR}/version.sig")

    set(_sigfile "${MODEL_DIR}/version.sig")
    if(NOT EXISTS "${_sigfile}")
        file(WRITE "${_sigfile}" "${_sig}")
        message(STATUS "${_model}: version ${_ver} (file signature recorded)")
    else()
        file(READ "${_sigfile}" _old)
        string(REPLACE "\r" "" _old "${_old}")
        if(_old STREQUAL _sig)
            message(STATUS "${_model}: version ${_ver} (no relevant change)")
        else()
            # Name what changed: lines present on only one side, by path.
            string(REGEX REPLACE "\n$" "" _o "${_old}")
            string(REGEX REPLACE "\n$" "" _n "${_sig}")
            string(REPLACE "\n" ";" _o "${_o}")
            string(REPLACE "\n" ";" _n "${_n}")
            set(_changed)
            foreach(_l ${_o} ${_n})
                list(FIND _o "${_l}" _io)
                list(FIND _n "${_l}" _in)
                if(_io EQUAL -1 OR _in EQUAL -1)
                    string(REGEX REPLACE "^[0-9a-f]+ " "" _p "${_l}")
                    list(APPEND _changed "${_p}")
                endif()
            endforeach()
            list(REMOVE_DUPLICATES _changed)
            list(LENGTH _changed _count)
            if(_count GREATER 5)
                list(SUBLIST _changed 0 5 _changed)
                list(APPEND _changed "...")
            endif()
            string(REPLACE ";" ", " _changed "${_changed}")

            _tzpu_bump_version("${_ver}" _new)
            file(WRITE "${MODEL_DIR}/version.txt" "${_new}\n")
            file(WRITE "${_sigfile}" "${_sig}")
            message(STATUS "${_model}: version ${_ver} -> ${_new} (${_count} changed: ${_changed})")
            set(_ver ${_new})
        endif()
    endif()
    set(${OUT_VER} ${_ver} PARENT_SCOPE)
endfunction()
