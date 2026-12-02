# SPDX-License-Identifier: GPL-2.0-or-later
"""The Unicode version of the generated tables, and where the macOS normaliser differs from it.

Imported by src/probe/gen_nfc.py, src/common/gen_label_cp.py and tests/unit/probe/test_nfc.py (each puts
this directory on sys.path). Standard library only.

UNICODE_VERSION is the newest Unicode version that the normaliser of the oldest supported macOS knows
(ADR-023, amendment of 2026-12-02, T-M7-24): macOS 27.2 has ICU 78.1.0 with Unicode 17.0.0, and its
CFStringNormalize (the normaliser of NTFS-3G's nfconv, libntfs-3g/unistr.c) agrees with Unicode 17.0.0
except for the code points of MACOS_GAPS (measured with vm/macos/unicode-version.sh in a clean guest and
by a comparison of every canonical decomposition, composition and combining class on the host).
Python 3.15 has unicodedata 17.0.0; the generators refuse any other version.

MACOS_GAPS are treated as NOT assigned by both tables, and the NFC tables carry no decomposition,
composition or combining class for them, so a name or a label that holds one fails closed:
  - Todhri (U+105C0..U+105FF, Unicode 16.0): CoreFoundation does not know the script at all
    (U+105C0 is in illegalCharacterSet; NFC(U+105D2 U+0307) and NFD(U+105C9) are left unchanged).
  - Kirat Rai vowel signs AI, O, AU (U+16D68..U+16D6A, Unicode 16.0): CFStringNormalize decomposes them
    (NFD(U+16D68) = U+16D67 U+16D67) but never composes them back, so a name stored as U+16D68 is listed
    in NFD by the worker and cannot be opened by that listed name. Without the composition the probe's
    NFC of U+16D67 U+16D67 is U+16D67 U+16D67, as CoreFoundation's is.
"""
import sys
import unicodedata

UNICODE_VERSION = "17.0.0"
PYTHON_HINT = "Python 3.15 (unicodedata %s), for example /opt/homebrew/bin/python3.15" % UNICODE_VERSION

MACOS_GAPS = (
    (0x105C0, 0x105FF, "Todhri: not known to CoreFoundation"),
    (0x16D68, 0x16D6A, "Kirat Rai vowel signs AI, O, AU: decomposed but never composed by CFStringNormalize"),
)


def macos_gap(cp):
    """True if the macOS normaliser does not treat cp as Unicode UNICODE_VERSION does."""
    return any(a <= cp <= b for a, b, _ in MACOS_GAPS)


def require_version(tool):
    """Exit with a message unless this Python's unicodedata is UNICODE_VERSION."""
    if unicodedata.unidata_version != UNICODE_VERSION:
        sys.exit("%s: Unicode %s needed, this Python (%s) has %s; use %s"
                 % (tool, UNICODE_VERSION, sys.version.split()[0], unicodedata.unidata_version, PYTHON_HINT))
