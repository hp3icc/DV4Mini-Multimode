# Building

Everything builds natively on Linux; Docker is never required. Tagged
releases are built by GitHub Actions (`.github/workflows/build.yml`) from
these same scripts.

| What | Script | Output |
|---|---|---|
| AVR32 toolchain | `tools/toolchain/build-toolchain.sh` | `/opt/avr32` (or your prefix) |
| Firmware | `firmware/build.sh` | `firmware/build/dv4mini-multimode.fw2` |
| Flasher | `tools/build.sh` | `tools/build/dv4flash-<os>-<arch>` |

## 1. AVR32 toolchain

The stick's AT32UC3B needs the AVR32 GNU toolchain: binutils 2.23.1,
GCC 4.4.7 and newlib 1.16. It's built once, from source.

**Host packages** (Debian/Ubuntu):

```sh
sudo apt install build-essential bison flex m4 git curl bzip2
```

**Build** (about 3 GB of space and 10–20 minutes):

```sh
sudo mkdir -p /opt/avr32 && sudo chown $USER /opt/avr32
tools/toolchain/build-toolchain.sh /opt/avr32
```

`fetch-sources.sh` downloads pinned sources:
- binutils, GCC and newlib from the embecosm AVR32 repositories, at fixed
  commits
- GMP 4.3.2 and MPFR 2.4.2 from the GCC infrastructure mirror, checked
  against their SHA-256 sums

GMP and MPFR are built inside the GCC tree, so your distribution's own
versions don't matter. Sources and build trees go in `tools/toolchain/work/`,
which you can delete afterwards.

Tested on Debian 9, 12 and 13 (GCC 6, 12 and 14 as the host compiler).
Every host gives a working compiler. The exact firmware bytes, though,
depend on the C library the assembler runs against (its branch relaxation
comes out differently under newer glibc versions), so two systems can
produce slightly different, equally valid images. Release images come from
a static toolchain built on Debian 9. To reproduce a release byte for byte,
build the same way (needs the static C library, `libc6-dev` on Debian):

```sh
STATIC=1 tools/toolchain/build-toolchain.sh /opt/avr32
```

## 2. Firmware

```sh
export AVR32_PREFIX=/opt/avr32     # or put /opt/avr32/bin on your PATH
firmware/build.sh
```

The image is `firmware/build/dv4mini-multimode.fw2`. The version string
carries the build date and the Git commit, so commit before you build.

| Variable | Effect |
|---|---|
| `DEBUG=1` | Adds the diagnostic commands (`0xF1` board state, `0xF2` Rx/Tx switch timing) |
| `JAPAN=1` | Caps channels at 440 MHz for Japan's band plan; the version string says `Japan` |
| `VHF=1` | For the 2 m (VHF) DV4mini: 144-148 MHz, stock's VHF VCO set-up; the version string says `VHF` (experimental) |
| `BUILD_DATE=YYYYMMDD`, `GIT_ID=abc1234` | Reproduce an earlier image byte for byte |

## 3. dv4flash

`dv4flash` is plain C: the protocol and safety logic in `dv4flash/dv4flash.c`,
plus a small OS layer (`os_posix.c` for Linux, `os_win32.c` for Windows).

**Build for the machine you're on:**

```sh
sudo apt install gcc          # or any C compiler
tools/build.sh                # -> tools/build/dv4flash-linux-<arch>
```

**Cross-compile** by naming the compiler. The output is named after its
target:

```sh
CC=x86_64-w64-mingw32-gcc tools/build.sh     # -> dv4flash-windows-x86_64.exe
CC=aarch64-linux-gnu-gcc  tools/build.sh     # -> dv4flash-linux-aarch64
```

Built on a musl system such as Alpine, the Linux binaries are fully static:
one file per CPU runs on any distribution, glibc or musl. Release builds
are made that way, in Alpine containers for x86_64, armhf (ARMv6, so every
Raspberry Pi) and aarch64. Pi-Star OS runs a 32-bit armhf userland even on a
64-bit kernel, so use the armhf binary there.

The Windows build needs nothing beyond what Windows itself provides. It
finds the stick's COM port by its USB ID, so `-d` is rarely needed.

### Usage

```
dv4flash [-d port] [-v] [-y] identify
dv4flash [-d port] [-v] [-y] backup record.txt
dv4flash [-d port] [-v] [-y] flash image.fw2
```

Without `-d`, dv4flash uses the first DV4mini it finds (`/dev/ttyACM*` on
Linux, `COMx` on Windows).

- `identify` reports whether the stick is in its bootloader, running stock
  firmware or running this firmware.
- `backup` saves what the stick reports about itself. Neither the stock
  firmware nor the bootloader can read flash back, so this is a record, not
  a dump.
- `flash` writes an image and restarts the stick. The bootloader and the
  per-unit data at the top of flash are never written.

### Tests

The tests run `dv4flash` against a simulated stick, with no hardware needed.
They need Python 3 and any `.fw2` image to flash:

```sh
tools/test/run_tests.sh firmware/build/dv4mini-multimode.fw2 /tmp/dv4test \
    $PWD/tools/build/dv4flash-linux-x86_64
```

## Dev tools

`tools/dev/` holds bench tools for working on the firmware.

- **`mmdvmprobe`** drives the stick the way MMDVM-Host does: receive, or
  transmit test frames at the lowest power. It prints every frame, and
  `-r` dumps raw frames. Its periodic `0xF1` status poll needs a `DEBUG=1`
  firmware.
- **`dmrerrors.py`** shows where DMR bit errors fall within the burst, from
  an `mmdvmprobe -m 2 -r` capture.
