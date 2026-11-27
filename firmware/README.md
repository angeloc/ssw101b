# Firmware

`ssw101b-usb.bin` is the firmware the driver loads with `request_firmware()` under the name
`ssw101b/ssw101b-usb.bin`. Install it as `/lib/firmware/ssw101b/ssw101b-usb.bin`.

It reports itself as
`Ares_AX 2GHZ Apr 13 2020 ... NOTXConfrim`, version 9398, build 2691, WSM API 1060.

## Where it comes from

The file is not built here. It is the firmware the vendor driver for this chip embeds as C arrays
in `hal_apollo/firmware_usb.h`, converted to a binary file by `fw-from-header.py`:

    ./fw-from-header.py <vendor driver>/hal_apollo/firmware_usb.h ssw101b-usb.bin

The vendor driver used is the code drop at commit `5028121` ("Add code drop") of the
`sigmastar-ssw101b-driver` repository; later commits of that repository do not touch the file.

    sha256  20b0c26ff30b2a5d6ad6f501697ec29d9fb8221f0852928654140a1933f7b6be  ssw101b-usb.bin

## File format

The three arrays of the header are written one after the other. This is the layout the vendor
driver expects from its own `fw.bin` files. All fields are little endian.

| Offset | Size | Field                                                   |
|--------|------|---------------------------------------------------------|
| 0      | 4    | magic, `0x34353677`                                     |
| 4      | 4    | firmware version (9398)                                 |
| 8      | 4    | code length in bytes (131072)                           |
| 12     | 4    | data length in bytes (32768)                            |
| 16     | 16   | reserved; the last two bytes are a checksum             |
| 32     |      | code, loaded at `0x00010000`, then data, at `0x00800000` |

The driver checks the magic and the two lengths. It does not check the checksum: the vendor
driver does not either, and its algorithm is not known.

## Licence

`firmware_usb.h` carries no copyright or licence statement of its own. The file starts like this,
quoted as it is:

    #ifndef _FIMEWARE_H_
    #define _FIMEWARE_H_
    unsigned char firmware_headr[]={
    0x77, 0x36, 0x35, 0x34, 0xb6, 0x24, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x80, 0x00, 0x00, 
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5c, 0x01, 
    };

The only licence information is the one of the vendor driver as a whole: its `LICENSE` file is the
GNU General Public License version 2, and the other source files of `hal_apollo/` state "This
program is free software; you can redistribute it and/or modify it under the terms of the GNU
General Public License version 2 as published by the Free Software Foundation."

No source code for the firmware is available. The binary is kept here under the terms it came
with, whatever those are for a binary without source; nothing more is claimed.
