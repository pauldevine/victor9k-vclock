# vclock — Victor 9000 DS1315 CLOCK driver

An MS-DOS device driver and matching diagnostic utilities for the
[Florian Reitz RAM/Clock board](https://github.com/freitz85/smwclock), a
Victor 9000 / Sirius 1 expansion that adds a Dallas DS1315-5+ "Phantom Time
Chip" mapped at `8000:0000`-`CFFF:000F`.

Once installed, the `TIME` and `DATE` commands and the underlying
`INT 21h AH=2A/2B/2C/2D` system calls read and write the battery-backed
real-time clock instead of DOS's epoch counter.

## Repository contents

| File | Role |
|---|---|
| `vclock.sys`     | The CLOCK device driver. `device=vclock.sys` in CONFIG.SYS. |
| `vclkdbg.sys`    | A diagnostic build of the driver (sentinel `buf_to_dos`, no-op `dos_to_buf`). |
| `vclktest.exe`   | Bit-bangs the DS1315 directly. Used for hardware bring-up and as a known-good reference for the chip protocol. Also has a `sync` mode that copies chip → DOS via `INT 21h` for AUTOEXEC.BAT use. |
| `devdump.exe`    | Walks the DOS device chain and prints `SYSI_CLOCK`. Use it to verify the driver is registered and to inspect the Victor BIOS's `tim_strat_pipe` / `tim_int_pipe` IOCTL slots. |
| `vclkreg.exe`    | Sends the Victor-specific IOCTL-12 packet to the BIOS CLOCK device. Not normally needed (`ATTR_CLOCK` on the device header is sufficient); kept for diagnostic and fallback use. |

## Building

The driver is 16-bit real-mode 8086 code targeting MS-DOS 3.x. It
cross-compiles cleanly on macOS / Linux / Windows via
[Open Watcom v2](https://github.com/open-watcom/open-watcom-v2):

```sh
source ~/projects/open-watcom-v2/mysetvars.sh
wmake               # build everything
wmake clean         # remove build outputs
wmake vclock.sys    # just the driver
wmake vclktest.exe  # just the chip diagnostic
```

Output artifacts are flat MZ-format `.SYS` and `.EXE` files runnable on the
Victor 9000 (or under MAME emulation).

## Installation

**Add `vclock.sys` as the FIRST `device=` line in CONFIG.SYS:**

```
device = vclock.sys
device = porta.exe baud(1200) bits(8) stop(1.5) parity(none)
device = portb.exe baud(1200) bits(8) stop(1.5) parity(none)
device = pport.exe
shell  = \command.com /p
```

The order matters — see "Why must VCLOCK load first?" below. If you put it
last (or anywhere else inside the chip region), the driver detects this at
boot, prints an explanatory error message, and refuses to install.

After install, `TIME` and `DATE` should reflect the chip:

```
A:\>devdump
DEVDUMP - Victor 9000 device-chain inspector

DOS list-of-lists at D16F:0026
SYSI_CLOCK / bclock  -> D0F6:0000  name='VCLOCK  '  attr=C008 (CHAR+CLOCK+IOCTL)
...

A:\>time
Current time is 11:35:12.20

A:\>date
Current date is Sun  5-03-2026
```

## Why must VCLOCK load first?

The DS1315 is decoded across the entire `0x80000`-`0xCFFFF` range — the chip
has no address bus, so it reacts to every CPU bus cycle in that region,
including the CPU's own instruction fetches.

DOS allocates resident drivers descending from just below the BIOS data
area (around `0xD8000`), so the first `device=` line gets the highest
segment. If `vclock.sys` is allocated inside `0x80000`-`0xCFFFF`, the
opcode fetches inside `read_ds1315` and `write_ds1315` look like extra
accesses to the chip and reset its 64-cycle pattern-recognition state
machine before the magic pattern completes. Reads return `DQ0=0`
indefinitely and the driver appears registered but produces all zeros.

Loading first puts the driver at a segment ≥ `0xD000`, outside the chip
region. INIT verifies this and refuses to install otherwise rather than
silently producing wrong times.

(Other character drivers loaded inside `0x80000`-`0xCFFFF` are unaffected
because they don't write the magic pattern — the chip stays invisible to
code that doesn't try to talk to it.)

## Setting the chip for the first time

Before VCLOCK.SYS is useful, the chip needs a valid time. Use `vclktest`
from the DOS prompt with VCLOCK *not* loaded (or before installing it):

```
A:\>vclktest set 14:30:00 2026-05-03
```

You can verify with `vclktest` (no args), which reads and dumps the raw
BCD registers.

If you'd rather seed DOS from the chip without going through a CLOCK
driver — useful in AUTOEXEC.BAT before VCLOCK.SYS is loaded — `vclktest
sync` reads the chip and pushes the time into DOS via `INT 21h AH=2Bh/2Dh`.

## Hardware

The board this driver targets was designed by [Florian Reitz](https://github.com/freitz85)
(see his [smwclock repository](https://github.com/freitz85/smwclock) for
PCB files and a separate IBM-PC `.COM` utility for the related DS1216E ROM
SmartWatch). The DS1315 itself is a "Phantom Time Chip" — it sits in
parallel with regular SRAM and stays invisible until a 64-bit magic
pattern is written to its decoded region.

The driver targets Victor 9000 / Sirius 1 MS-DOS 3.1. Other Victor MS-DOS
versions are likely compatible but untested.

## Acknowledgements

- **Florian Reitz** designed the RAM/Clock PCB and inspired this driver.
- **Eduardo Casino's** [user_port_v9k](https://github.com/eduardocasino/user_port_v9k)
  is the canonical Open-Watcom-on-Victor `.SYS` driver template and the
  source of the `switch_stack` and explicit `push cs; pop ds` patterns used
  here.
- Victor MS-DOS 3.1 source code (Microsoft, licensed to Victor Technologies)
  documents the BIOS-side device dispatch and the IOCTL-12 mechanism.

## License

The user is welcome to adapt this code for any purpose. The Watcom
toolchain and Eduardo Casino's template are GPLv2; if you build derivative
works on those they inherit that license.
