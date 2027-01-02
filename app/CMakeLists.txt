# SPDX-License-Identifier: GPL-2.0-or-later
# The Swift code of the Mac app (GUI roadmap, phase 2) is a Swift package: app/Package.swift. CMake only runs
# its tests and builds the app once, so that the quick local CI has them. The package gets it from app/build-app.sh.
# Swift is part of the Xcode command line tools. Everything that it writes stays in the build directory.
if(APPLE)
  find_program(NTFSMAC_SWIFT swift)
  if(NTFSMAC_SWIFT)
    set(_b ${CMAKE_CURRENT_BINARY_DIR}/swift)
    add_test(NAME app.client
             COMMAND ${NTFSMAC_SWIFT} test --package-path ${CMAKE_CURRENT_SOURCE_DIR} --scratch-path ${_b}/build
                     --cache-path ${_b}/cache --config-path ${_b}/config --security-path ${_b}/security
                     -Xswiftc -warnings-as-errors)
    set_tests_properties(app.client PROPERTIES TIMEOUT 600 PROCESSORS 4)
    if(NOT NTFSMAC_SANITIZE) # the Swift program is linked without a sanitizer
    add_test(NAME app.build COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/build-app.sh ${CMAKE_BINARY_DIR} ${_b}/app)
    set_tests_properties(app.build PROPERTIES TIMEOUT 600 PROCESSORS 4)
    endif()
  else()
    message(WARNING "swift not found: the tests of app/ are not run")
  endif()
endif()
