# The boot loader, and what it had to learn about Mac ROMs

This is the reasoning behind [boot/](../boot), for whoever takes it to real
hardware. Everything here was found out on emulators; each finding says
which one, because that decides how far to trust it. Nothing has been
confirmed on a real Macintosh.

## The path from power-on to Linux

```
ROM ── floppy: reads sectors 0-1, finds 'LK', calls offset 2 ──┐
    └─ SCSI:   loads the "driver" named in block 0, calls it ──┤
                                                                ▼
first stage (boot1.S, 1 KB)   moves itself and the stack, reads stage 2
stage 2 (stage2.c)            reads the packed kernel, takes over, unpacks,
                              turns translation off, writes bootinfo
kernel                        starts at its link address, MMU off
```

Both stages use the ROM only to read the disk: `_Read` on the driver the ROM
booted from (floppy), or the SCSI Manager (SCSI disk). Once the kernel image
is in memory the loader masks interrupts and never calls the ROM again.

### What is on the disks

A **floppy** is not a file system. Sectors 0-1 are the first stage as Mac
boot blocks; stage 2 follows at byte 1024, then the kernel as one xz stream.
A Mac that got as far as the Finder would offer to initialise the disk.

A **SCSI disk** has to look like a Mac disk for the ROM to touch it:

| Blocks | Contents |
|---|---|
| 0 | driver descriptor map (`ER`), naming one driver at block 64 |
| 1-63 | Apple partition map, five entries |
| 64-65 | the first stage, entered in the map as the disk's driver |
| 66... | stage 2, then the kernel (gzip by default) |
| 4096... | a 1 MB HFS volume holding a Read Me |
| 6144... | the rest of the disk, an empty partition for Linux |

[boot/mkdisk.py](../boot/mkdisk.py) writes both.

### Memory while the loader runs

[boot/layout.h](../boot/layout.h) has the map. The kernel unpacks to its
link address at 4 KB, over Mac OS's low memory, which is why that happens
only after the take-over. Everything the loader itself uses is between 4 MB
and 7.5 MB, which is also why a Mac needs 8 MB.

## Findings

### Where the ROM runs boot code, and on what stack

| ROM (emulator, RAM) | Boot code loaded at | ROM's stack pointer |
|---|---|---|
| IIci (Basilisk II, 8 MB), floppy | 0x00400E50 | 0x00400A4C |
| IIci (Basilisk II, 16 MB), floppy | 0x00800E50 | 0x00800A4C |
| Quadra 800 (QEMU, 32 MB), SCSI | 0x000093F0 | 0x003FF97C |
| IIfx (MAME, 8 MB), SCSI | 0x00006194 | 0x00400654 |

So the ROM's stack is around the middle of the memory it works with (the
Quadra 800 was in 24-bit mode, where that is 8 MB whatever is fitted), boot
blocks are loaded onto that stack, and a SCSI driver goes into the system
heap. None of these places is safe once the kernel image starts arriving, so
the first stage is position independent, copies itself to a fixed address
and switches to a stack of its own before it reads anything. The loader's
own memory starts 64 KB above the 4 MB mark, clear of where these stacks
were seen to reach.

### What a ROM wants before it runs a SCSI disk's driver

Found by tracing the Quadra 800 ROM under QEMU (`-d in_asm`) while it
rejected one disk image after another. It calls the driver only if

* block 0 has the `ER` signature and a driver descriptor,
* a partition map entry starts at exactly the block the descriptor names,
* that entry's type begins with `Apple_Driver` and its name with `Maci`,
* the checksum the ROM computes over `pmBootSize` bytes of the driver (add
  each byte, rotate the 16-bit sum left by one; zero becomes 0xFFFF) equals
  the entry's `pmBootChecksum`, **and**
* the disk has a partition of type `Apple_HFS`. What is in it does not
  matter. Without one the driver is loaded and then never called.

The driver is entered with the disk's SCSI ID in D5. MAME's IIfx ROM boots
the same image, so these rules are not peculiar to the Quadra. The SE/30's
ROM has not been tried.

One thing cost a Sad Mac on the way: in a SCSI Manager transfer instruction
block the opcode for "loop" is 5, not 3 (3 is "add").

### 24-bit mode

The Quadra 800 ROM (QEMU) and the SE/30 ROM (MAME) both start the machine in
24-bit mode. Two consequences:

* A frame buffer at a 32-bit address, such as a video card's, cannot be
  reached: on the Quadra the same address in 24-bit mode was plain RAM. The
  loader does what QuickDraw does and calls `_SwapMMUMode` around every
  piece of drawing; after the take-over it stays in 32-bit mode.
* Pointers the ROM keeps (the main screen's `GDevice` and `PixMap`
  handles) have flag bits in the top byte and must be stripped.
* A NuBus slot address written the 24-bit way (`0x009xxxxx`–`0x00Exxxxx`)
  must be rewritten to its 32-bit slot address (`0xF90xxxxx`–`0xFE0xxxxx`),
  but **only** while in 24-bit mode (`!MMU32bit`). In 32-bit mode that
  address range is not NuBus slot space: in Basilisk II with 8 MB of RAM,
  the ROM sits at `0x00800000` and the frame buffer itself sits at
  `0x00910000`. Rewriting it unconditionally hung 8 MB Basilisk II boots.

### The SE/30's ROM in particular

MAME cannot run the SE/30 far without two chip ROMs that were not available
(see the README). With zero-filled stand-ins for them the real ROM runs its
memory and MMU set-up and then sits in a loop polling VIA1, presumably
waiting for the ADB controller whose program is one of the stand-ins. That
was enough to read, 1.5 s in:

| | 8 MB | 16 MB | 32 MB |
|---|---|---|---|
| `MemTop` | 0x00800000 | 0x01000000 | 0x02000000 |
| `BufPtr` | 0x007FFD00 | 0x007FFD00 | 0x007FFD00 |

and `BoxFlag` 3 (Linux's model 9, the SE/30), `MMU32bit` 0, and the MMU
registers TC = 0x80F84500, CRP = 0x7FFF0002:0x40800050.

* **`MemTop` is the real end of RAM.** The 8 MB limit of 24-bit mode shows
  in `BufPtr`. The loader therefore passes `MemTop` to the kernel as the
  RAM size and does not go looking for more (it can: `FLAGS=probe`).
  This was read early in the ROM's start-up, not at the point where boot
  blocks run.
* **The translation tables are in the ROM itself**, so they can be checked
  without a Mac. The 24-bit map (at ROM offset 0x50) puts the first 8 MB
  onto itself and squeezes the ROM, six slots and the I/O space into a
  megabyte each. The ROM's list of MMU settings (offset 0x3B7A) has a
  second entry for the 68030, TC = 0x80F04D00 with a table at offset
  0x3F5A0, which maps every address onto itself in 256 MB pieces: that is
  taken to be 32-bit mode. If so, the loader's plan holds on an SE/30:
  switch to 32-bit mode, where nothing moves when translation is then
  turned off. [test/mmu030_test.c](../test/mmu030_test.c) walks both
  tables in the ROM file with the loader's own code.

### Turning translation off on a 68030

The loader clears the enable bit in TC and both transparent translation
registers, and carries on at the same addresses. That is only right if the
ROM had mapped RAM onto itself, which is not true of every 68030 Mac (the
IIci and IIsi keep part of their RAM 64 MB up). So before reading the disk
the loader walks the ROM's translation tables for every page of RAM
([boot/mmu030.h](../boot/mmu030.h)) and refuses to go on if anything has
moved.

On MAME's IIfx the registers were watched from outside
([test/mame_watch.lua](../test/mame_watch.lua)): TC was 0x80F05750 under
the ROM, with three levels of tables kept at the top of RAM, and 0x00F05750
when the loader wrote the kernel's bootinfo. The walk has only ever met
maps that pass. That it catches the ones that should not is shown by the
unit test alone, on made-up tables.

### A 68030 with no translation at all: Basilisk II

Basilisk II emulates a 68030 without its MMU (`pmove` traps there) and none
of a Mac's chips; it runs Mac OS by putting instructions of its own into the
ROM where the ROM would touch hardware. The loader itself never minded: all
it asks of a ROM is to read the disk. But the kernel for real Macs cannot
run there, and used to be started all the same, to stop a few instructions
in with a black screen.

Now the loader looks for Basilisk II's patch in a 32-bit clean Mac
II-family ROM's 60 Hz interrupt handler: two NOPs, an `0x71xx` EMUL_OP and
`tst.l %d0` at ROM offset `0xA296` ([boot/basilisk_rom.h](../boot/basilisk_rom.h),
checked by `test/unit.sh` against unpatched real ROMs including the SE/30's).
(Basilisk II refuses the SE/30's own `0x0178` ROM outright; its only other
patch offset, `0x2BE4`, is for the 68000 Mac Classic ROM, which this loader
does not run on.) Each disk says in the flags of the stage 2 header whether
its kernel is the one for Basilisk II (`S2_FLAG_BASILISK`;
`scripts/make-disk.sh basilisk` sets it). When the two do not match it stops
and says which disk the machine needs. Both ways round are tested: the disk
for Macs in Basilisk II (`test/basilisk_boot_test.py`), and a disk marked
for Basilisk II on QEMU's Quadra 800 (`test/qemu_loader_test.py`). A 68030
that is not Basilisk II and still has no MMU is turned away too; no emulator
here has one.

The kernel that does run there, and how, is in [basilisk.md](basilisk.md).

### The sound chip keeps interrupting

After the start-up chime the ROM leaves the Apple Sound Chip asking for more
samples. Linux has no driver for it, and on the Quadras, where it has an
interrupt level to itself the way Linux sets those machines up, the kernel
drowned in "unexpected interrupt from 116" (QEMU). The loader writes 0 to
the chip's mode register. This is the one piece of hardware it touches on
an SE/30-class machine.

### The IIfx's serial port is behind another processor

The IIfx was only ever a means of testing on a 68030, but it needed this to
be one. Its serial chip sits behind an I/O processor, a 6502 running Apple's
firmware, and Linux needs the chip itself ("bypass" mode). Linux leaves
getting there to the boot loader (`arch/m68k/mac/iop.c` says so); without it
the kernel stops at the first character it prints. The loader stops the
6502, gives it a 16-byte program that sets bypass and then idles, and lets
it go. Seen to work on MAME for kernel messages. See the README for what
does not work there.

### Three things the kernel needs to be told carefully

* **A screen, even when there is none.** Built with `CONFIG_EARLY_PRINTK`,
  the kernel's first code clears and draws on the screen described in the
  bootinfo without checking that one is described; with none, it clears
  memory starting at address 0, itself included. The loader makes up a
  small invisible screen at the top of RAM for a Mac without one.
* **Not QuickDraw's stand-in for a screen.** A Mac started without a video
  card still has a main device, a 32 by 32 pixel dummy in low memory (at
  0x4F04 on MAME's IIfx), right where the kernel is about to be unpacked.
  The loader only accepts a frame buffer that is outside main memory and at
  least 512 by 342.
* **RAM in multiples of 256 KB** on a 68030. The kernel maps memory in
  pieces of that size and, given a size that is not a whole number of them,
  runs off the end and dies before it can say anything
  (`arch/m68k/mm/motorola.c`, `map_node`). Found when the invisible screen
  first took 32 KB off the top.

### xz or gzip

Unpacking the kernel on MAME's 40 MHz IIfx took about 70 s from xz and under
10 s from gzip, disk reading included. An SE/30 runs at 16 MHz. The xz
image is 1.34 MB and the gzip one 1.66 MB; only the first fits a floppy
beside the loader, so the floppy has xz and the SCSI disk gzip.

## Debugging without a screen

When stage 2 gives up it leaves the address of its message in its header, at
`STAGE2_ADDR + S2_FAILURE` (0x60003C). On an emulator that is one memory
read away; `test/mame_watch.lua` shows how.
