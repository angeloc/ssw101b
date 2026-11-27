#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Convert the vendor firmware_usb.h into the file the ssw101b driver loads.

usage: fw-from-header.py firmware_usb.h ssw101b-usb.bin

The vendor header holds three C arrays: firmware_headr (32 bytes), fw_code
(loaded at 0x00010000) and fw_data (loaded at 0x00800000). The output is
the three arrays one after the other, which is the layout of the vendor
"fw.bin" files:

  offset  size  field
  0       4     magic 0x34353677, little endian
  4       4     firmware version
  8       4     code length in bytes
  12      4     data length in bytes
  16      16    reserved, the last two bytes are a checksum the vendor
                driver never verifies
  32      ...   code, then data
"""
import re
import struct
import sys

MAGIC = 0x34353677


def array(text, name):
    m = re.search(r'unsigned char %s\[\]\s*=\s*\{(.*?)\};' % name, text, re.S)
    if not m:
        sys.exit('%s: array not found' % name)
    return bytes(int(x, 16) for x in re.findall(r'0x[0-9a-fA-F]{1,2}', m.group(1)))


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[1], encoding='latin-1') as f:
        text = f.read()
    hdr = array(text, 'firmware_headr')
    code = array(text, 'fw_code')
    data = array(text, 'fw_data')
    magic, version, code_len, data_len = struct.unpack_from('<4I', hdr)
    if len(hdr) != 32 or magic != MAGIC:
        sys.exit('unexpected firmware header')
    if code_len != len(code) or data_len != len(data):
        sys.exit('header lengths %d/%d do not match the arrays %d/%d' %
                 (code_len, data_len, len(code), len(data)))
    with open(sys.argv[2], 'wb') as f:
        f.write(hdr + code + data)
    print('version %d, code %d bytes, data %d bytes' %
          (version, len(code), len(data)))


if __name__ == '__main__':
    main()
