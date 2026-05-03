# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

A **Victor 9000 / Sirius 1** MS-DOS device driver for the Florian Reitz RAM/Clock board (Dallas DS1315-5+ "Phantom Time Chip") plus diagnostic utilities. Builds run on macOS as a 16-bit real-mode DOS cross-compile via Open Watcom v2; artifacts run on the Victor 9000 (or MAME emulation).

The driver registers as a CLOCK character device so DOS's `TIME`, `DATE`, `INT 21h AH=2A/2B/2C/2D` go through the chip.

## Build

The toolchain is invoked from a macOS shell after sourcing the Watcom env script:

```sh
source ~/projects/open-watcom-v2/mysetvars.sh
wmake                # everything
wmake clean          # remove all build outputs
wmake vclock.sys     # just the resident driver
wmake vclkdbg.sys    # sentinel-build of the driver (see below)
wmake vclktest.exe   # standalone chip diagnostic
wmake devdump.exe    # device-chain / SYSI_CLOCK inspector
wmake vclkreg.exe    # IOCTL-12 registration helper (rarely needed)
```

The makefile uses Open Watcom small-model 8086 (`-0 -ms -bt=dos`). Linker option `DISABLE 1014` is required (suppresses the bogus "no stack segment" warning — correct for a `.SYS` driver).

To deploy onto a Victor MAME image:

```sh
vtg_image_util copy vclock.sys ~/projects/mame/victor_masm.img:1:\vclock.sys
vtg_image_util copy config.sys ~/projects/mame/victor_masm.img:1:\config.sys
```

`config.sys` and `config.not` in the repo are the "with VCLOCK" and "without VCLOCK" boot configurations used during testing.

## Architecture

### vclock.sys — the driver

Two compilation units linked into a single `.SYS` image:

- **`vcstart.asm`** — defines the 18-byte DOS device header at offset 0 of the image (must be first), DGROUP layout (`_HEADER`, `_TEXT`, `_BSS`, `_INIT`), and the `transient_data` label that marks end-of-resident. Modify only the device name string and attribute word here; Strategy/Interrupt are in C.
- **`vclock.c`** — Strategy/Interrupt entry points, bit-bang protocol for the DS1315, BCD↔binary conversion, `dos_time_t` ↔ chip-register translation, and the INIT-time placement self-check.

The DOS-side request-packet layout, the 6-byte CLOCK packet (`days, minutes, hours, hundredths, seconds`), and the dispatch on `req->command` are standard MS-DOS. Three things are NOT standard and matter:

1. **No `loadds` pragma.** Watcom's `loadds` emits a load-time segment relocation that DOS does not apply to `.SYS` device drivers. DS would come out as 0 and every static-data access would read the IVT. Strategy uses an explicit `enter_ds()` / `leave_ds()` helper pair (`push ds; push cs; pop ds` ... `pop ds`); Interrupt gets DS=CS folded into its `switch_stack` macro.
2. **Private stack.** DOS gives a driver only ~30 bytes of stack. `switch_stack` saves DOS's SS:SP to a CS-resolved memory variable, swaps to a 1 KB internal stack in BSS, and atomically preserves IF state via a `saved_iflag` static (NOT via the stack — the stack is being swapped). `restore_stack` is the symmetric inverse. See vclock.c for the exact opcode sequence; the IF-preservation pattern is load-bearing.
3. **Placement self-check.** The DS1315 watches every CPU bus cycle in `0x80000-0xCFFFF`, including the driver's own instruction fetches. If `vclock.sys` loads inside that region, its opcode fetches reset the chip's pattern-recognition state mid-protocol and reads return all zeros. INIT computes `(CS << 4) .. (CS << 4) + 0x1000` and refuses to install with a clear boot-time message if any of it overlaps the chip region. This means **`device=vclock.sys` must be the FIRST `device=` line in CONFIG.SYS** so DOS allocates it just below the BIOS at segment ≥ `D000`. The error message is the documentation; if INIT prints it, fix CONFIG.SYS.

### Diagnostic utilities

- **`vclktest.exe`** — bit-bangs the DS1315 directly without going through the driver. `vclktest` reads and dumps; `vclktest set [HH:MM:SS YYYY-MM-DD]` writes; `vclktest sync` reads the chip and shoves the time into DOS via `INT 21h AH=2Bh/2Dh` for use in AUTOEXEC.BAT before VCLOCK.SYS is installed. Used during hardware bring-up and as a known-good reference for the chip protocol.
- **`devdump.exe`** — calls `INT 21h AH=52h` (list-of-lists), prints `SYSI_CLOCK` (the kernel's clock-device far pointer), and walks the device chain at LoL+22h. Decodes attribute bits. For the Victor BIOS's built-in `CLOCK   ` header, it also dumps the four trailing bytes (`tim_strat_pipe` / `tim_int_pipe` — the runtime IOCTL-12 redirection slots, see MSBIOS.ASM:433-443). Use it to confirm VCLOCK is registered and at which segment.
- **`vclkreg.exe`** — opens `CLOCK` and sends an IOCTL OUTPUT (cmd 12) with a `[0x0012, 0x0000, "VCLOCK  "]` packet, asking the BIOS to repoint `tim_strat_pipe`/`tim_int_pipe` at VCLOCK. Empirically not needed: the standard `ATTR_CLOCK` retargeting of `SYSI_CLOCK` works on Victor MS-DOS 3.1 as the Toolkit documents. Kept for diagnostic use if the standard path ever stops working.
- **`vclkdbg.sys`** — same source as `vclock.sys`, built with `-DDRIVER_DEBUG_SENTINEL`. `buf_to_dos` returns a window into `clock_buf` (so DOS's `time`/`date` become a direct readout of the bytes the chip protocol filled in) and `dos_to_buf` is a no-op. Pattern: when the driver mysteriously misbehaves, swap in `vclkdbg.sys` to see whether DOS is reaching us at all and what `read_ds1315` actually deposited. This is the diagnostic that nailed down the chip-region placement bug.

### Reference sources

When digging into how Victor MS-DOS dispatches CLOCK calls or what IOCTL packet formats look like, the authoritative source is the licensed MS-DOS 3.1 source at `~/projects/myfreedos/Victor Vintage Software/MS-DOS 3.1 Sources/`. Particularly:

- `MSBIOS.ASM` — Victor BIOS device headers including the built-in `clock_header` with its non-standard `tim_strat_pipe`/`tim_int_pipe` extension fields, the `pipe_tim_strat`/`pipe_tim_int` shims, and `tim_ioctl_output` (lines 1194-1235).
- `SYSINIT1.ASM` — driver-loading flow, including `TRYCLK` (line 1128) which is what retargets `SYSI_CLOCK` when a `DEVICE=` driver advertises `ATTR_CLOCK`.

Eduardo Casino's working Victor driver template lives at `~/projects/user_port_v9k/victor9k/src/`. `cstrtsys.asm`, `template.h`, and `template.c` are the canonical references for the Watcom-on-Victor `.SYS` patterns this driver follows (no `loadds`, explicit DS setup, private stack via switch_stack).

## What NOT to do

- Don't add `loadds` to the entry-point pragmas. It will silently break the driver. See the existing `enter_ds`/`leave_ds` helpers and the comment at vclock.c's `switch_stack`.
- Don't call `INT 21h AH=48h` (or any DOS function outside `01-0Ch, 1Ah, 25h, 30h, 35h`) from INIT. It may appear to work but is undefined per the spec.
- Don't put unconditional `cli`/`sti` around the SS:SP swap. Use `pushf` to a memory variable, swap, then `popf` to restore the caller's IF state.
- Don't trust the Open Watcom function-emission order in `_TEXT`. With `-osh`, empty functions get reordered. If you need adjacency for size computation, give the marker function a non-trivial body, or put the relevant functions in their own segment via `#pragma alloc_text`.
