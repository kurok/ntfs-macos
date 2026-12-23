# SPDX-License-Identifier: GPL-2.0-or-later
#
# The offline test of scripts/fetch-deps.sh (T-M1-02, T-M7-55): the pinned SHA-256 check, with file:// URLs
# and --allow-file-urls only, never the network. It runs in `ctest` on the host and in the Linux container stage
# (linux-build-test); exit status 77 is a skip (SKIP_RETURN_CODE), printed with its reason: the Linux image has
# no curl, which fetch-deps.sh needs even for file:// URLs.
find_program(NTFSMAC_SH sh)
if(NTFSMAC_SH)
  add_test(NAME fetch.deps
    COMMAND ${NTFSMAC_SH} ${CMAKE_CURRENT_SOURCE_DIR}/test_fetch_deps.sh)
  set_tests_properties(fetch.deps PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60 LABELS "ci;scripts")
else()
  message(STATUS "sh not found: fetch.deps test not registered")
endif()
