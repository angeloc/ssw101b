# ssw101b

Linux driver for the SigmaStar SSW101B USB Wi-Fi chip (USB ID `1b20:8888`), the 2.4 GHz
802.11b/g/n chip found on SigmaStar SSD20x boards such as the Industio Purple Pi R1.

The chip is an AltoBeam ATBM60xx-family design and its firmware speaks a later dialect of the
protocol of the ST-Ericsson CW1200.

## Where the code comes from

This driver is a derivative of the mainline `cw1200` driver of Linux 7.2 (GPL-2.0). The SDIO and
SPI buses are replaced by a USB transport, written for this driver, and the protocol is adapted to
this firmware. It uses the mac80211 of the kernel and targets Linux 7.2 only.

It is not a clean-room implementation. The differences of the protocol, the firmware download
sequence, the register addresses and a few constants, timeouts and workarounds were taken from
reading the AltoBeam driver for the ATBM60xx chips (GPL-2.0, Copyright (c) 2016 altobeam, itself
derived from `cw1200`) and were checked against USB traces of that driver on the same board.

The AltoBeam driver was read in the release SigmaStar made of it for the SSW101B
(`sigmastar-ssw101b-driver`), where the same files carry the name of SigmaStar. The rest of this
file calls that release the vendor driver.

The driver is under the GNU General Public License version 2 only, see `COPYING`.

## Status

Tested on a Purple Pi R1 (SSD202D, ARMv7) with Linux 7.2.0 and firmware version 9398.

| Feature                                   | Status                                        |
|-------------------------------------------|-----------------------------------------------|
| Firmware download, start, clean unload    | works                                         |
| MAC address from the efuse                | works                                         |
| Scan                                      | works                                         |
| Station, WPA2-PSK with hardware CCMP      | works                                         |
| Station, open network, WEP, TKIP          | code from cw1200, not tested                  |
| 802.11n, 20 MHz, MCS 0-7                  | works, about 30 Mbit/s of TCP each way        |
| 40 MHz channels, short guard interval     | not advertised                                |
| Power save                                | asked for, the firmware never dozes           |
| Access point, WPA2-PSK                    | works with hostapd, one client tested         |
| Ad-hoc, mesh, P2P                         | code from cw1200 adapted blind, never run     |
| System suspend and resume, wake on WLAN   | see "Suspend and resume" below                |
| Monitor mode                              | not supported                                 |

## Suspend and resume

The driver stops its transfers when the system goes to sleep and leaves the firmware running.
mac80211 leaves the network before that, so the station joins again after the wake up. There is
no wake on WLAN.

What was tried, on the Purple Pi R1 with the station connected:

- Suspend to idle (`freeze`), woken by an RTC alarm: works. The host controller of the board
  drops the chip on resume, so the kernel finds it again and the driver starts from scratch:
  `wlan0` goes away and comes back, and `wpa_supplicant` connects again after about 10 seconds.
- mac80211 logs a warning on each resume ("Hardware became unavailable upon resume"), because it
  tries to restart the device before the kernel notices that it is gone.
- The paths for a host that keeps the device (plain resume, and resume after a reset with a new
  firmware download) are written but never ran, since this board never takes them.
- Suspend to RAM (`mem`) is not a resume on this board with this kernel: the system comes back
  through a reset and boots again.

## Build

Out of tree, against a configured and built kernel tree:

    make -C <kernel> M=$PWD modules

For a cross build add `ARCH=` and `CROSS_COMPILE=` as usual. The module is `ssw101b.ko`. The
kernel needs `CONFIG_MAC80211`, `CONFIG_CFG80211`, `CONFIG_USB` and `CONFIG_FW_LOADER`.

In tree, copy the directory to `drivers/net/wireless/`, add it to the `Kconfig` and `Makefile`
there and enable `CONFIG_SSW101B`.

## Firmware

The driver asks for `ssw101b/ssw101b-usb.bin`. Copy `firmware/ssw101b-usb.bin` to
`/lib/firmware/ssw101b/`. The file comes from the vendor driver; `firmware/README.md` says how it
was made, what is in it and under which terms it is here.

## How it works

- `usb.c`: control requests to read and write the registers and the memory of the chip, bulk
  transfers for the messages of the firmware.
- `fwio.c`: holds the CPU of the chip in reset, writes the firmware to its RAM and starts it.
- `bh.c`: the thread that handles what the device sends and feeds it with what it must send.
- `wsm.c`, `wsm.h`: the WSM messages, the protocol of the firmware.
- `sta.c`, `scan.c`, `txrx.c`, `queue.c`, `main.c`: the mac80211 side.
- `debug.c`: `status` and `counters` files under the debugfs directory of the phy.

The firmware does the rate control, the retries and the A-MPDU aggregation. It confirms a sent
frame only when asked to; the driver asks for management frames, null frames, EAPOL and the
frames mac80211 wants the status of.

## Known limitations

- Power save changes nothing on air. The driver asks for it as the vendor driver does and the
  firmware agrees, but it reports the active mode and answers a ping within 3 ms at any time.
  The vendor driver behaves the same on this chip.
- The transmit rate `iw` shows is the one of the last confirmed frame, usually a low one, not
  the rate of the data frames, which the driver does not know.
- A request the firmware does not answer stops the device until the module is loaded again.
  There is no recovery.
- Unloading the module while connected logs "Connection to AP 00:00:00:00:00:00 lost".
- Only the firmware named above was tried.
- `checkpatch.pl --strict` still reports the camel case names of the firmware fields in `wsm.h`,
  the `BUG_ON()` calls and the flow control macros inherited from cw1200.
