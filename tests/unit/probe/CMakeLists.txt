# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M3-02: probe tests (U-PROBE-*, U-PROBE-MIRROR-*, U-PROBE-NAMES-*).
#
# Always registered (any host): probe.pure (UTF-8, state derivation, NFC and JSON writer in C),
# probe.early_stop (the rule that leaves the name walk out, against the policy),
# probe.gate_tool (a verdict in JSON through the daemon's parser and policy),
# probe.nfc_utf8 and probe.nfc_utf8_python (the UTF-8 NFC of NTFS-3G patch 0017) and
# probe.nfc (the NFC module against Python's unicodedata).
# Registered when NTFSMAC_PROBE_FIXTURES is set, a list of directories with fixture images made by
# tests/fixtures/gen/{unsafe,clean,names,mirror}.sh (Environment A, tests/unit/probe/run.sh):
# probe.mftmirr (the rule M1 to M5 on in-memory copies) and, when libntfs-3g is there, probe.run
# (the built probe over every fixture).

set(NTFSMAC_PROBE_FIXTURES "" CACHE STRING "Directories with fixture images for the probe tests (list)")

# check.h, the CHECK and REQUIRE macros of the unit tests
include_directories(${PROJECT_SOURCE_DIR}/tests/common)

add_executable(test_probe_pure test_pure.c)
target_link_libraries(test_probe_pure PRIVATE ntfsmac_probe_pure ntfsmac_options)
add_test(NAME probe.pure COMMAND test_probe_pure)

# T-M7-81: when the probe leaves the name walk out, against the policy table and the repair gates.
add_executable(test_early_stop test_early_stop.c)
target_link_libraries(test_early_stop PRIVATE ntfsmac_probe_pure ntfsmac_policy ntfsmac_options)
add_test(NAME probe.early_stop COMMAND test_early_stop)

# T-M7-81: the daemon's parser and policy behind a verdict in JSON: of the real probe in probe.run, made
# by the test in probe.gate_tool.
add_executable(gate_tool gate_tool.c)
target_link_libraries(gate_tool PRIVATE ntfsmac_sanitize ntfsmac_policy ntfsmac_options)

# T-M7-58 (issue #72): the UTF-8 wrapper that patch 0017 of NTFS-3G uses for names with a
# supplementary code point; fixed cases here, the comparison with Python in probe.nfc_utf8_python.
add_executable(test_nfc_utf8 test_nfc_utf8.c)
target_link_libraries(test_nfc_utf8 PRIVATE ntfsmac_probe_pure ntfsmac_options)
add_test(NAME probe.nfc_utf8 COMMAND test_nfc_utf8)

add_executable(nfc_tool nfc_tool.c)
target_link_libraries(nfc_tool PRIVATE ntfsmac_probe_pure ntfsmac_options)

add_executable(mm_tool mm_tool.c)
target_link_libraries(mm_tool PRIVATE ntfsmac_mftmirr ntfsmac_options)

find_program(NTFSMAC_PYTHON3 python3)
if(NTFSMAC_PYTHON3)
  set(_names_dir "")
  foreach(_d ${NTFSMAC_PROBE_FIXTURES})
    if(EXISTS ${_d}/names-nfd.all)
      set(_names_dir --names-dir ${_d})
    endif()
  endforeach()
  # T-M7-24: the full NFC comparison needs a Python whose unicodedata has the pinned Unicode version
  # (src/common/unicode_pin.py). NTFSMAC_PYTHON_UNICODE names one; otherwise python3.15 and later,
  # then python3, are tried. probe.nfc runs with it (and --require-same-version), or else with
  # NTFSMAC_PYTHON3 on the stable blocks only, printing a NOTE; probe.nfc_full_python makes the gap
  # visible: skipped (exit 77) where no such Python exists (Environment A, Debian's python3 3.13),
  # failed on a macOS host, where the pinned Python is the one that generates the tables.
  file(STRINGS ${PROJECT_SOURCE_DIR}/src/common/unicode_pin.py _pin_line REGEX "^UNICODE_VERSION = ")
  string(REGEX REPLACE "^UNICODE_VERSION = \"([0-9.]+)\".*$" "\\1" NTFSMAC_UNICODE_PIN "${_pin_line}")
  if(NOT NTFSMAC_UNICODE_PIN MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "cannot read UNICODE_VERSION from src/common/unicode_pin.py")
  endif()
  set(NTFSMAC_PYTHON_UNICODE "" CACHE FILEPATH
      "A Python whose unicodedata is the pinned Unicode version (full NFC comparison of probe.nfc)")
  set(_full_py "")
  set(_candidates)
  if(NTFSMAC_PYTHON_UNICODE)
    list(APPEND _candidates ${NTFSMAC_PYTHON_UNICODE})
  endif()
  foreach(_n python3.15 python3.16 python3.17 python3.18 python3)
    unset(_p)
    find_program(_p ${_n} NO_CACHE)
    if(_p)
      list(APPEND _candidates ${_p})
    endif()
  endforeach()
  foreach(_p ${_candidates})
    execute_process(COMMAND ${_p} -I -c "import unicodedata; print(unicodedata.unidata_version)"
                    OUTPUT_VARIABLE _v OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE _rc ERROR_QUIET)
    if(_rc EQUAL 0 AND _v STREQUAL NTFSMAC_UNICODE_PIN)
      set(_full_py ${_p})
      break()
    endif()
  endforeach()
  if(_full_py)
    message(STATUS "probe.nfc: full comparison with ${_full_py} (Unicode ${NTFSMAC_UNICODE_PIN})")
    set(_nfc_py ${_full_py})
    set(_nfc_req --require-same-version)
    set(_full_cmd ${NTFSMAC_PYTHON3} -I -c "print('full NFC comparison by ${_full_py}')")
  else()
    message(STATUS "probe.nfc: no Python with Unicode ${NTFSMAC_UNICODE_PIN} found: PARTIAL comparison "
                   "(set NTFSMAC_PYTHON_UNICODE)")
    set(_nfc_py ${NTFSMAC_PYTHON3})
    set(_nfc_req "")
    if(APPLE)
      set(_full_rc 1)
    else()
      set(_full_rc 77)
    endif()
    set(_full_cmd ${NTFSMAC_PYTHON3} -I -c
        "import sys\; print(('SKIP' if ${_full_rc} == 77 else 'NOTE') + ': no Python with Unicode ${NTFSMAC_UNICODE_PIN} (NTFSMAC_PYTHON_UNICODE, python3.15): probe.nfc compared the stable blocks only')\; sys.exit(${_full_rc})")
  endif()
  add_test(NAME probe.nfc
    COMMAND ${CMAKE_COMMAND} -E env PYTHONDONTWRITEBYTECODE=1
            ${_nfc_py} -B ${CMAKE_CURRENT_SOURCE_DIR}/test_nfc.py
            --tool $<TARGET_FILE:nfc_tool> ${_nfc_req} ${_names_dir})
  add_test(NAME probe.nfc_full_python COMMAND ${_full_cmd})
  set_tests_properties(probe.nfc_full_python PROPERTIES SKIP_RETURN_CODE 77 LABELS scripts)
  # T-M7-58: the wrapper of patch 0017 against Python's NFC; skipped (77) without the pinned Python.
  add_test(NAME probe.nfc_utf8_python
    COMMAND ${CMAKE_COMMAND} -E env PYTHONDONTWRITEBYTECODE=1
            ${_nfc_py} -I -B ${CMAKE_CURRENT_SOURCE_DIR}/test_nfc_utf8.py --tool $<TARGET_FILE:test_nfc_utf8>)
  set_tests_properties(probe.nfc_utf8_python PROPERTIES SKIP_RETURN_CODE 77)
  # T-M7-81: the new code from the JSON text to the answer of both repair gates.
  add_test(NAME probe.gate_tool
    COMMAND ${NTFSMAC_PYTHON3} -I -B ${CMAKE_CURRENT_SOURCE_DIR}/test_gate_tool.py --tool $<TARGET_FILE:gate_tool>)
  # T-M7-84: a test finds the sanitizer reports of its own child processes only (asan_reports.py). An
  # AddressSanitizer build has a program with a real defect for it; other builds use a stand-in.
  set(_bad)
  if(NTFSMAC_SANITIZE MATCHES "address")
    add_executable(asan_bad asan_bad.c)
    target_link_libraries(asan_bad PRIVATE ntfsmac_options)
    set(_bad --bad $<TARGET_FILE:asan_bad>)
  endif()
  add_test(NAME probe.asan_reports
    COMMAND ${NTFSMAC_PYTHON3} -B ${CMAKE_CURRENT_SOURCE_DIR}/test_asan_reports.py ${_bad})
  if(NOT _bad) # with asan_bad it is a test of a compiled program, and the sanitizer runs must keep it
    set_tests_properties(probe.asan_reports PROPERTIES LABELS scripts)
  endif()
  # T-M7-24: nfc_data.h and label_cp_data.h name the same Unicode version, not behind ADR-023.
  add_test(NAME probe.unicode_version
    COMMAND ${NTFSMAC_PYTHON3} -I -B ${CMAKE_CURRENT_SOURCE_DIR}/test_unicode_version.py ${PROJECT_SOURCE_DIR})
  set_tests_properties(probe.unicode_version PROPERTIES LABELS scripts)

  if(NTFSMAC_PROBE_FIXTURES)
    set(_images)
    foreach(_d ${NTFSMAC_PROBE_FIXTURES})
      list(APPEND _images --images ${_d})
    endforeach()
    # the fixture images are found by name in any of the directories
    set(_split_image "")
    set(_image64 "")
    foreach(_d ${NTFSMAC_PROBE_FIXTURES})
      if(EXISTS ${_d}/mirror-split.img)
        set(_split_image ${_d}/mirror-split.img)
      endif()
      if(EXISTS ${_d}/clean-64m-64k.img)
        set(_image64 ${_d}/clean-64m-64k.img)
      endif()
    endforeach()
    add_test(NAME probe.mftmirr
      COMMAND ${CMAKE_COMMAND} -E env PYTHONDONTWRITEBYTECODE=1
              ${NTFSMAC_PYTHON3} -B ${CMAKE_CURRENT_SOURCE_DIR}/test_mftmirr.py
              --tool $<TARGET_FILE:mm_tool> --split-image ${_split_image} --image64 ${_image64})

    if(TARGET ntfsmac-probe AND TARGET setvolflags)
      add_test(NAME probe.run
        COMMAND ${CMAKE_COMMAND} -E env PYTHONDONTWRITEBYTECODE=1
                ${NTFSMAC_PYTHON3} -B ${CMAKE_CURRENT_SOURCE_DIR}/test_probe.py
                --probe $<TARGET_FILE:ntfsmac-probe> --probe-test $<TARGET_FILE:probe_test>
                --manifest ${PROJECT_SOURCE_DIR}/tests/fixtures/manifest.json
                --schema ${PROJECT_SOURCE_DIR}/docs/schemas/probe.schema.json
                --contract ${PROJECT_SOURCE_DIR}/tests/unit/contracts/test_probe_schema.py
                --setvolflags $<TARGET_FILE:setvolflags> --gate-tool $<TARGET_FILE:gate_tool>
                ${_images})
    endif()
  endif()
else()
  message(STATUS "python3 not found: probe.nfc, probe.mftmirr and probe.run tests not registered")
endif()
