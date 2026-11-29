# Firmware

`ssw101b-usb.bin` is the firmware the driver loads with `request_firmware()` under the name
`ssw101b/ssw101b-usb.bin`. Install it as `/lib/firmware/ssw101b/ssw101b-usb.bin`.

It reports itself as
`Ares_AX 2GHZ Jul 19 2023 ... NOTXConfrim ap sleep`, version 17781, build 2934, WSM API 1060.

## Where it comes from

The file is not built here. It is
`atbm603x_comb/firmware/ARESB & ARESM/ARESM_6012B_6032_SIGMASTAR_NVR_IPC_USB_svn17781_24M.bin`
of the `OpenIPC/atbm_60xx` repository on GitHub, a tree of the AltoBeam driver, at commit
`70d6dec`, copied as it is.

    sha256  41737ee5fcd30077d5c462a536db96e9db690f051f4b861cf4c77a416c7215c1  ssw101b-usb.bin

The same directory has the firmware as C arrays in a header with the same name. That is the form
the AltoBeam driver embeds, and `fw-from-header.py` converts it to the same binary file:

    ./fw-from-header.py ARESM_6012B_6032_SIGMASTAR_NVR_IPC_USB_svn17781_24M.h ssw101b-usb.bin

## Other versions

- Version 9398 of April 2020, the one in `hal_apollo/firmware_usb.h` of the vendor driver
  (`sigmastar-ssw101b-driver`, commit `5028121`), works with this driver too, but it never dozes
  in power save. Its sha256 is
  `20b0c26ff30b2a5d6ad6f501697ec29d9fb8221f0852928654140a1933f7b6be`.
- The other builds of version 17781 in that directory do not run on the SSW101B. The ones tried,
  `SIGMASTAR_IPC_NOTXCONFIRM_USB`, `NVR_IPC_USB` and `NOTXCONFIRM_USB`, start and raise an
  exception by themselves about 20 ms later.

## File format

A header of 32 bytes, then the code, then the data. This is the layout the AltoBeam driver expects
from its firmware files. All fields are little endian.

| Offset | Size | Field                                                   |
|--------|------|---------------------------------------------------------|
| 0      | 4    | magic, `0x34353677`                                     |
| 4      | 4    | firmware version (17781)                                |
| 8      | 4    | code length in bytes (139264)                           |
| 12     | 4    | data length in bytes (32768)                            |
| 16     | 16   | reserved; the last two bytes are a checksum             |
| 32     |      | code, loaded at `0x00010000`, then data, at `0x00800000` |

The driver checks the magic and the two lengths. It does not check the checksum: the vendor
driver does not either, and its algorithm is not known.

## Licence

The firmware carries no copyright or licence statement of its own, neither in the binary file nor
in the header form.

The AltoBeam driver it ships with is under the GNU General Public License version 2: its source
files state "This program is free software; you can redistribute it and/or modify it under the
terms of the GNU General Public License version 2 as published by the Free Software Foundation."
The `OpenIPC/atbm_60xx` repository adds an MIT `LICENSE` file of its own, "Copyright (c) 2023
OpenIPC", which is not a statement of AltoBeam.

No source code for the firmware is available. The binary is kept here under the terms it came
with, whatever those are for a binary without source; nothing more is claimed.
