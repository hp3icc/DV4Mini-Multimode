<h1 align="center">DV4Mini-Multimode</h1>

<p align="center">
  <strong>Open multimode firmware for the DV4mini USB stick</strong><br>
  D-Star · DMR · YSF · P25 · NXDN · POCSAG · dPMR · M17
</p>

<p align="center">
  <img alt="The DV4mini USB stick" src="http://xreflector.net/Download/DV4mini/DV4mini.jpg" width="420"><br>
  <sub>DV4mini photo: <a href="http://xreflector.net/">xreflector.net</a></sub>
</p>

<p align="center">
  <a href="https://github.com/MW0MWZ/DV4Mini-Multimode/actions/workflows/build.yml"><img alt="Build" src="https://github.com/MW0MWZ/DV4Mini-Multimode/actions/workflows/build.yml/badge.svg"></a>
  <a href="https://github.com/MW0MWZ/DV4Mini-Multimode/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/MW0MWZ/DV4Mini-Multimode?sort=semver&label=release"></a>
  <a href="https://github.com/MW0MWZ/DV4Mini-Multimode/releases"><img alt="Downloads" src="https://img.shields.io/github/downloads/MW0MWZ/DV4Mini-Multimode/total"></a>
  <a href="LICENSE"><img alt="Licence: GPL-2.0" src="https://img.shields.io/badge/licence-GPL--2.0-blue"></a>
  <img alt="Flasher: Linux and Windows" src="https://img.shields.io/badge/flasher-Linux%20%7C%20Windows-informational">
</p>

DV4Mini-Multimode turns the DV4mini into an MMDVM_HS-compatible hotspot
modem that MMDVM-Host drives like any other.

| | |
|---|---|
| **Modes** | D-Star · DMR · YSF · P25 · NXDN · POCSAG · dPMR · M17 (experimental) |
| **Operation** | Simplex hotspot, 70 cm |
| **Host** | MMDVM-Host, as an MMDVM_HS modem on `/dev/ttyACM0` |
| **Hardware** | AT32UC3B064 + ADF7021, 14.7456 MHz TCXO |

## Features

- **MMDVM_HS protocol.** Works with an unmodified MMDVM-Host, MMDVMCal and
  dashboards that expect an MMDVM_HS hotspot.
- **Low BER in every mode.** Per-mode ADF7021 settings, taken from the
  datasheet and tuned on air.
- **Per-mode frequency offsets** (`ModeOffsets`) to trim each mode on its own.
- **MMDVMCal support.** BER measurement in every mode, RSSI calibration and
  the interrupt counter.
- **RSSI** reported to the host in every mode.
- **Mode-coloured LED** with MMDVM-Host light control (`Lights`).
- **Safe flashing.** The vendor bootloader and the stick's own calibration
  data are never touched, so you can always go back to stock.

## Frequencies

| | |
|---|---|
| Receive | 431.200 – 450.000 MHz |
| Transmit | 431.100 – 450.000 MHz |
| Refused | 435.000 – 438.000 MHz (satellite sub-band) |

Frequencies outside these ranges, including those reached through mode
offsets, are refused by the modem (NAK).

**Why 431.2 MHz and not 430 or 420?** The ADF7021's specified tuning range
on this board starts at 431 MHz. Below that, the stick's synthesiser
wouldn't reliably lock in testing, possibly because of the board's design.
Rather than risk an unlocked receiver or transmitter, the modem refuses
the frequencies known to be troublesome. Receive sits 100 kHz higher than
transmit because the receiver tunes 100 kHz below the channel.

The top end is 450 MHz, the highest 70 cm frequency any country allocates
to amateurs. **Japan:** the `-japan` firmware stops at 440 MHz instead, to
fit the 430–440 MHz allocation there.

## VHF (2 m) DV4mini — experimental

This fork adds a build for the 2 m DV4mini, `dv4mini-multimode-<version>-vhf.fw2`
(`VHF=1 firmware/build.sh`). It tunes 144.000 – 148.000 MHz with the VCO
set-up the stock V01.77 firmware uses on that band (ADF7021 R1 `0x021F5041`:
external-inductor VCO, VCO bias 3, RF divide-by-2) and refuses the
145.800 – 146.000 MHz satellite sub-band, as MMDVM_HS does. The version
string ends in `VHF`.

**Flash the VHF image only on a VHF stick, and the normal image only on a
UHF stick.** The band is not detected: the filters and PA on each board
are built for one band. The VHF build has not been tuned on air yet: check
receive first (MMDVMCal BER) before transmitting.

## LED

| Mode | Colour |
|---|---|
| D-Star | cyan |
| DMR | light green |
| YSF | yellow |
| P25 | purple |
| NXDN | blue |
| POCSAG | pink |
| dPMR | orange |
| M17 | white |

| State | Pattern |
|---|---|
| Standby | red, 3 flashes a second |
| Listening in a mode | mode colour, 3 flashes a second |
| Receiving | mode colour, 10 flashes a second |
| Transmitting | mode colour, solid |

## Download

Each [release](../../releases) has the firmware and `dv4flash` ready to run:

| File | For |
|---|---|
| `dv4mini-multimode-<version>.fw2` | the stick |
| `dv4mini-multimode-<version>-japan.fw2` | the stick, in Japan (up to 440 MHz) |
| `dv4mini-multimode-<version>-vhf.fw2` | the 2 m (VHF) stick, 144–148 MHz (experimental) |
| `dv4flash-linux-armhf` | Raspberry Pi with a 32-bit OS, including Pi-Star |
| `dv4flash-linux-aarch64` | 64-bit ARM Linux |
| `dv4flash-linux-x86_64` | PC Linux |
| `dv4flash-windows-x86_64.exe` | Windows |

The Linux binaries are fully static and run on any distribution, Alpine
included. `SHA256SUMS` lists the checksums.

## Flashing

Flashing uses `dv4flash`, run on the machine the stick is plugged into.
Stop MMDVM-Host first, or anything else holding the port. dv4flash finds
the stick by itself. Use `-d` to name the port if you need to.

```sh
dv4flash identify                       # what is on the stick now
dv4flash flash dv4mini-multimode.fw2    # install this firmware
dv4flash flash DV4mini_177.fw2          # back to the stock firmware
```

If a flash is interrupted, the stick waits in its bootloader. Run `flash`
again.

The stock firmware, `DV4mini_177.fw2` (V01.77), can be downloaded from
[xreflector.net](http://xreflector.net/Download/DV4mini/Firmware/inhalt.html).
Unzip it and flash it as above to go back to stock. An unmodified copy is
also kept in [`stock-firmware/`](stock-firmware/). It is hosted here only
for archive purposes, and to help recover a stick to its factory firmware
should that ever be needed.

## Host set-up

In `MMDVM-Host.ini`, set the modem up as a USB MMDVM_HS hotspot:

```ini
[Modem]
Protocol=uart
UARTPort=/dev/ttyACM0
UARTSpeed=115200
```

The stick reports itself as
`MMDVM_HS-v1.6.6 <date> 14.7456MHz ADF7021 DV4mini FW by MW0MWZ ...`.

dPMR needs an MMDVM-Host with dPMR support.

## Building

See [`tools/README.md`](tools/README.md) for building the toolchain, the
firmware and `dv4flash`. The short version:

```sh
tools/toolchain/build-toolchain.sh /opt/avr32   # once
AVR32_PREFIX=/opt/avr32 firmware/build.sh       # -> firmware/build/dv4mini-multimode.fw2
tools/build.sh                                  # -> tools/build/dv4flash-linux-<arch>
```

## Credits

The DV4mini port, the radio and USB drivers, `dv4flash` and the build
tooling are by **MW0MWZ**.

The modem's protocol layer is built on the work of others:

- **[MMDVM_HS](https://github.com/juribeparada/MMDVM_HS)** by Jonathan
  Naylor G4KLX and Andy Uribe CA6JAU. It provides the D-Star, DMR, YSF, P25,
  NXDN, M17 and POCSAG protocol code and the host protocol, which itself
  builds on [MMDVM](https://github.com/g4klx/MMDVM) by Jonathan Naylor G4KLX.
- **[DVMEGA-Multimode](https://github.com/mjwgeek/DVMEGA-Multimode)** by
  Mike WG5EEK. Its port of that protocol layer to a small microcontroller
  is the base this firmware's modem layer started from.

The DV4mini photo and the stock firmware are from
[xreflector.net](http://xreflector.net/).

With thanks to Colin Durbridge G4EML, Florian Wolters DF2ET and KI6ZUM,
whose code is also part of the protocol layer. Each source file names its
copyright holders.

## Licence

GPL-2.0. See [`LICENSE`](LICENSE).
