/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_VERSION_H
#define NTFSMAC_VERSION_H

/*
 * The product version as text (T-M7-167), for the reply to `version` and for `ntfsmac --version`. Its one
 * source is project(ntfs-macos VERSION ...) in CMakeLists.txt: CMake passes NTFSMAC_VERSION, without quotes,
 * to each file that includes this header.
 */
#ifndef NTFSMAC_VERSION
#error "NTFSMAC_VERSION is not defined; the build passes it (src/daemon/CMakeLists.txt, src/cli/CMakeLists.txt)"
#endif

#define NTFSMAC_VERSION_STR_(v) #v
#define NTFSMAC_VERSION_STR(v) NTFSMAC_VERSION_STR_(v)
#define NTFSMAC_VERSION_TEXT NTFSMAC_VERSION_STR(NTFSMAC_VERSION)

#endif /* NTFSMAC_VERSION_H */
