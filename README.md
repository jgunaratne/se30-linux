# se30-linux

A small Linux system for the Macintosh SE/30 and its 68030 relatives, with
Ethernet: the kernel tree of [mackerel-linux], a BusyBox userland, and a boot
disk in the style of [nugget-linux] that starts Linux straight from the Mac's
ROM, with no Mac OS in between.

It builds two disk images:

| Image | For | Kernel packed with |
|---|---|---|
| `out/linux-se30.dsk` | a 1.44 MB floppy | xz |
| `out/linux-se30.hda` | a SCSI disk (BlueSCSI, ZuluSCSI, SCSI2SD, or a real one) | gzip |

Both carry the whole system: the kernel has its root filesystem built in, so
after the boot nothing more is read from the disk.

There is a third image, `out/linux-basilisk.dsk`, for the [Basilisk II]
emulator, which cannot run the system above. It starts the same way, from
a Mac's ROM through the same boot loader, into a different kernel, also
with Ethernet: see [Linux in Basilisk II](#linux-in-basilisk-ii).

And a fourth, `out/system8.hda`: the system for real Macs with a Macintosh
desktop on top of it, a window server, a Finder and a few programs drawn
the way Copland, the System 8 that Apple never shipped, was going to look.
See [System 8](#system-8).

> **Status: tested on emulators only.** None of this has run on a real
> Macintosh, and no emulator available here could run an SE/30 as such.
> What stands in for it:
>
> * the kernel, the userland and Ethernet, end to end, on QEMU's Quadra 800
>   (a 68040, with a different Ethernet chip from an SE/30 card's);
> * the boot loader and the kernel on a 68030 with its MMU, on MAME's
>   Macintosh IIfx, from both a floppy and a SCSI disk, as far as userland
>   starting up;
> * the SE/30's own ROM only on paper: its address translation tables,
>   which are in the ROM, pass the check the loader makes.
>
> Basilisk II runs the boot loader, from a floppy, under a IIci's ROM. What
> the loader starts there is not the SE/30 system.
>
> System 8 has run on QEMU's Quadra 800, and with memory for a screen on the
> machine it was built on.
>
> The SE/30's ROM has not booted this, and its video, keyboard, SCSI and
> floppy hardware and the Ethernet cards made for it have not been
> exercised at all. [What has been tested](#what-has-been-tested) has the
> details.

[mackerel-linux]: https://github.com/crmaykish/mackerel-linux
[nugget-linux]: https://github.com/ActionRetro/nugget-linux
[Basilisk II]: https://basilisk.cebix.net/

## What you need

* A Macintosh SE/30, IIx or IIcx. They share a ROM and most of their
  hardware. Other Macs are turned away or untried, see [Limits](#limits).
* **8 MB of RAM** or more. With 8 MB, about 3 MB is free at the shell
  prompt.
* An FPU, which those three have.
* For Ethernet, a card the kernel has a driver for. Built in are `mac8390`
  (cards with a DP8390: Apple, Asante, Farallon, Kinetics, Cabletron, Dayna,
  Interlan), `macsonic` (cards and motherboards with a SONIC) and `mac89x0`.

## Building

Everything is built without root on a Debian-family Linux machine with
`git`, `make`, `gcc`, `python3` and `curl`. The first two steps unpack cross
compilers and emulators into `tools/`; they need to reach Debian's package
mirrors, GitHub, PyPI, busybox.net and matt.ucc.asn.au.

```sh
scripts/setup-host-tools.sh    # cross GCC, QEMU and MAME, from .debs
scripts/fetch-sources.sh       # the kernel trees, into src/
scripts/build-toolchain.sh     # musl toolchain for userland
scripts/build-userland.sh      # BusyBox, Dropbear SSH, and the root filesystem
scripts/build-kernel.sh        # the kernel, root filesystem built in
scripts/make-disk.sh           # the boot loader and the two disk images
```

The last three are the ones to repeat after a change, in that order: the
kernel embeds the root filesystem, and the disks embed the kernel. The
toolchain took 12 minutes on a 64-core machine and needs 10 GB of disk while
it builds; the finished tree is about 6 GB with both systems in it.

The kernel is mackerel-linux at Linux 7.3.5 with a configuration of its own,
[kernel/mac_se30_defconfig](kernel/mac_se30_defconfig), and one small patch
([kernel/mac_asc_irq.patch](kernel/mac_asc_irq.patch)) acknowledging Quadra
level-5 Apple Sound Chip interrupts so userspace audio cannot wedge Quadra-class
machines or QEMU. The rest of the Macintosh support is all in mainline. Userland is BusyBox 1.36.1
(137 applets) and Dropbear 2026.94 SSH (`ssh`/`dbclient`, `scp`,
`dropbearkey`/`ssh-keygen`, and the `dropbear` server; Curve25519, Ed25519,
ChaCha20-Poly1305 and AES-CTR), statically linked against musl with the same
`m68k-mackerel-linux-musl` toolchain mackerel-linux uses for its 68030 board.

The system for Basilisk II is built by the same last four steps, each told
which system it is for:

```sh
scripts/build-toolchain.sh uclinux    # uClibc-ng toolchain, for no MMU
scripts/build-userland.sh basilisk
scripts/build-kernel.sh basilisk
scripts/make-disk.sh basilisk         # out/linux-basilisk.dsk
```

## Trying it in a window

```sh
scripts/run-qemu.sh
```

opens a window with the screen of QEMU's emulated Quadra 800 and boots
`out/linux-se30.hda` in it the way a Mac would: from the ROM
(`roms/qemu/quadra800.rom`), through the boot loader. Type in the window;
a few seconds on, Linux has a root shell on the Mac's screen. `poweroff`,
or Machine > Quit in the window's menu, ends it. Ctrl+Alt+G gives the mouse
back if the window has taken it. `scripts/run-qemu.sh kernel` does without
a ROM by having QEMU load the kernel itself.

The boot loader's own screen is gone in a moment. To look at it, boot a disk
that waits there for a key:

```sh
FLAGS=verbose,pause NAME=paused scripts/make-disk.sh
DISK=out/paused.hda scripts/run-qemu.sh
```

Mind what this is: a Quadra with a 68040, not an SE/30. QEMU has no 68030
Mac, and the emulators that do have one could not be given a screen here;
see [What has been tested](#what-has-been-tested).

## Linux in Basilisk II

```sh
scripts/run-basilisk.sh        # Macintosh IIci (default): 68030, 16 MB, 640x480
scripts/run-basilisk.sh se30   # Macintosh SE/30: 68030, 8 MB, 512x342 (2x window)
```

opens a Basilisk II window running the Macintosh IIci ROM
(`roms/basilisk/maciici.rom`) and booting `out/linux-basilisk.dsk`. By
default it emulates a **Macintosh IIci** (`modelid 5`, 68030 + FPU, 16 MB
RAM, 640 by 480 black-and-white screen with `VGA8x16`, 80 by 30
characters); `scripts/run-basilisk.sh se30` switches to an **SE/30** profile
(`modelid 3`, 8 MB RAM, 512 by 342 screen magnified 2× with `ProFont6x11`,
85 by 31 characters). About four seconds later Linux has a root shell there,
and an address on the network the emulator makes up (`ping 10.0.2.2` reaches
its gateway, which is your machine). Click into the window and type. To end
it, type `poweroff`, or close the window, or press Enter in the terminal the
script was started from.

**This is not the real-Mac SE/30 system (`out/linux-se30.*`) and does not
verify real hardware.** Basilisk II refuses the SE/30's ROM, emulates
neither the 68030's MMU nor any of a Mac's chips, and gets Mac OS going by
replacing the ROM's drivers with its own. The kernel for real Macs needs the
MMU and drives the chips, so it cannot run there. What runs instead:

* the same boot loader, which finds out where it is: offered the disk for
  real Macs, it says that Basilisk II needs the other one, where before the
  screen just went black;
* a kernel built from mackerel-linux's branch for its boards without an
  MMU, with a platform for Basilisk II laid over it
  ([kernel/basilisk](kernel/basilisk)). Where a board has chips, it has
  the emulator's own services: for a screen (black and white; picks 8×16
  at 640×480+ and `ProFont6x11` at 512×342 automatically), keyboard, timer,
  clock, and Ethernet;
* BusyBox (131 applets, with the shell `hush` instead of `ash`) and the
  Dropbear 2026.94 SSH client (`ssh`, `scp`, `dropbearkey`/`ssh-keygen`), as
  "flat" binaries built with the `m68k-mackerel-uclinux-uclibc` toolchain.

So Ethernet works there, DHCP and all, but through a driver that talks to
the emulator: it shows nothing about the network cards of a real SE/30.
There are no disks. [docs/basilisk.md](docs/basilisk.md) explains how it
all works. `scripts/run-basilisk.sh loader` (or `se30 loader`) shows the
boot loader's report instead of starting Linux, and
`ETHER=none scripts/run-basilisk.sh` starts Linux without a network.

Basilisk II itself is not among the things the scripts fetch: it is
expected at `/usr/bin/BasiliskII-nojit`, where Debian's package `basilisk2`
puts it (`BASILISK=...` for another place).

## System 8

![System 8 on QEMU's Quadra 800](docs/system8-desktop.png)

A Macintosh desktop for the SE/30 system: a window server, a Finder,
SimpleText, Paint, Write, Sheets, a Terminal, a Calculator and an Appearance control
panel, drawn the way Copland was going to be. Copland was the "System 8" Apple promised
for 1996 and never shipped: gray Platinum windows, themes, a Finder that
went on working while it copied, and underneath them a kernel that kept
programs out of each other's memory and shared the processor out among
them. Here that kernel is the one above with one option added, and System 8
is the part you look at. On a screen with one bit per pixel, such as the
SE/30's own, it draws in black and white. It is not Mac OS and runs no
Macintosh programs; its fonts and icons were drawn for it.

```sh
scripts/build-system8.sh            # the window server, Finder and programs
scripts/build-userland.sh system8   # the root filesystem
scripts/build-kernel.sh system8     # the kernel, in build/linux-system8
scripts/make-disk.sh system8        # out/system8.hda
scripts/run-system8.sh              # in a window, on QEMU's Quadra 800
```

These come after `scripts/build-toolchain.sh`, and the fourth needs
`mke2fs` and `debugfs` (Debian's `e2fsprogs`). There is a SCSI disk image
and no floppy: System 8 does not fit beside the kernel the way the plain
system's root filesystem does, so it lives on the disk's last partition,
and the system moves there from memory as it starts. Without that disk the
same kernel comes up as the plain system, with its shell.

**It has run on QEMU's Quadra 800, a 68040 many times faster than an SE/30,
and nowhere else.** [docs/system8.md](docs/system8.md) says how it is put
together, what the two tests of it cover, how fast it can be reckoned to be
on a 16 MHz machine, and what all of that leaves unproven.

## Starting a Mac with it

**From a floppy.** Write `out/linux-se30.dsk` to a high-density floppy
(`dd if=out/linux-se30.dsk of=/dev/sdX` with a USB floppy drive) and start
the Mac with it in the drive. The disk is not a Mac volume: the Mac runs the
boot blocks at its start.

**From a SCSI disk.** Copy `out/linux-se30.hda` to the SD card of a BlueSCSI
or similar, named as that device wants its images (`HD10_512.hda`, say), or
write it to a disk with `dd`. The Mac's ROM loads the boot loader from it in
place of a disk driver, so *while this disk is connected the Mac starts
Linux*; it cannot be used as a Mac disk. Its last partition (13 MB, more
with `SCSI_MB=...`) is left empty for Linux to use.

The loader says what it is doing on the Mac's screen, with a bar for its
progress. Unpacking the kernel is the slow part: on an emulated 40 MHz IIfx
it took about 70 seconds from the floppy and under 10 from the SCSI disk,
and an SE/30 is a 16 MHz machine. Then the kernel takes the screen over. A
root shell comes up on the screen and keyboard, and another on the modem
port (9600 8N1). From there:

```
eth-up                   Ethernet by DHCP (already tried once at boot)
eth-up 192.168.1.250     Ethernet with a fixed address
ssh user@host            Dropbear SSH client (Ed25519 / Curve25519)
scp file user@host:      copy files over SSH (use scp -O from OpenSSH 9+)
dropbear -R -B           SSH server (generates Ed25519 host key; LAN only)
telnetd -l /bin/sh       allow telnet logins (no password: your LAN only)
httpd -h /www            serve /www on port 80
```

`CMDLINE='console=ttyS0,9600' scripts/make-disk.sh` builds disks whose
kernel messages go to the modem port instead of the screen.

### If it does not start

The first stage can only say why through the ROM's system error box:

| Error | Meaning |
|---|---|
| 68 | not a 68030 or 68040 |
| 8 | less than 8 MB of RAM |
| 36 | the rest of the loader could not be read from the disk |

After that the loader has the screen and says what is wrong in words. For
more, build a disk with flags, `FLAGS=verbose,pause scripts/make-disk.sh`:

| Flag | Effect |
|---|---|
| `verbose` | show what the loader found out about the machine |
| `pause` | wait for a mouse click or a key before starting Linux |
| `probe` | look for RAM beyond what the ROM reported |

A photo of the `verbose,pause` screen is the thing to have if a real Mac
does something this document does not expect.

## How the boot works

1. The ROM loads the **first stage** ([boot/boot1.S](boot/boot1.S), 1 KB).
   From a floppy these are the disk's boot blocks. From a SCSI disk the ROM
   loads it believing it is the disk's driver, the one piece of code a Mac
   ROM fetches from a SCSI disk with its own hands.
2. The first stage moves itself and the stack out of the ROM's way, reads
   **stage 2** ([boot/stage2.c](boot/stage2.c)) through the ROM and jumps
   to it.
3. Stage 2 reads the packed kernel through the ROM, takes the machine over
   (interrupts off, the ROM is not called again), unpacks the kernel to
   where it runs, turns off the address translation the ROM had set up,
   describes the machine to the kernel and starts it.

[docs/boot-loader.md](docs/boot-loader.md) has the details, and what had to
be found out about the ROMs along the way.

## What has been tested

`test/all.sh` runs everything below that it has a ROM for. The emulators
need ROM images, which are not in this repository: put yours at the path
given. Screenshots are converted with ImageMagick. The Basilisk II test
wants Basilisk II itself (`/usr/bin/BasiliskII-nojit`, from the Debian
package `basilisk2`), and Xvfb to give it a screen that is not your desktop:
no test ever opens a window there.

| Test | Emulated machine | ROM file needed | What it shows |
|---|---|---|---|
| `test/unit.sh` | none | none; uses `roms/macse30/97221136.rom` (and any other ROMs in `roms/`) if there | the loader's model of the 68030 MMU (made-up tables and the SE/30 ROM's own), Basilisk II ROM detection, Paint's bitmaps and MacPaint files, Write's text model and Rich Text files, and Sheets's formula engine and SYLK/CSV files |
| `test/qemu_net_test.py` | QEMU Quadra 800 (68040) | none | kernel, userland, Ethernet end to end: DHCP, ping, HTTP both ways, SSH both ways (Dropbear client and server), SCP |
| `DISK=out/linux-se30.hda test/qemu_net_test.py` | the same, started from its ROM | `roms/qemu/quadra800.rom` | the same through the whole boot: ROM, loader (SCSI, gzip), kernel |
| `test/qemu_loader_test.py` | the same | `roms/qemu/quadra800.rom` | the loader's screen, `pause`, `probe`, unpacking xz; the Mac's keyboard and screen as a console; the loader turning a disk for Basilisk II away |
| `test/mame_boot_test.py` | MAME Macintosh IIfx (68030) | `roms/maciifx/4147dd77.rom` | ROM, loader, MMU switched off, kernel, up to userland, from a SCSI disk |
| `MEDIA=floppy test/mame_boot_test.py` | the same | the same | the same from a floppy, through the ROM's own floppy driver |
| `MACHINE=iici test/basilisk_boot_test.py` | Basilisk II as a Macintosh IIci (`modelid 5`, 68030 + FPU, 16 MB, 640×480; no MMU, no hardware) | `roms/basilisk/maciici.rom` | the Basilisk II system from its floppy: loader, IIci model detection, 80×30 console, keyboard, Ethernet (DHCP, ping, HTTP, SSH, `dropbearkey`), `poweroff`, real-Mac disk refusal |
| `MACHINE=se30 test/basilisk_boot_test.py` | Basilisk II as a Macintosh SE/30 (`modelid 3`, 68030 + FPU, 8 MB, 512×342; no MMU, no hardware) | `roms/basilisk/maciici.rom` | the same on the 8 MB / 512×342 SE/30 profile (85×31 `ProFont6x11` console) |
| `test/system8_host_test.py` | none: System 8 built for this machine, drawing into memory laid out as a 640×480 screen in 256 colors and as an SE/30's 512×342 in black and white | none | the window server, the Finder and the programs (including Paint, Write and Sheets), with the compiler's memory and arithmetic checks on: files, windows, menus, the clipboard, appearances, Paint's tools and MacPaint/Netpbm files, Write's fonts, styles, ruler and Rich Text, Sheets's formulas, formatting, fill and SYLK/CSV files; copying behind the scenes, and between two disks; and that what is on the screen is what drawing it all again leaves there |
| `test/system8_qemu_test.py` | QEMU Quadra 800 (68040) | none; with `roms/qemu/quadra800.rom` also from the ROM | `out/system8.hda`: the system moving from memory onto its disk, the desktop on the frame buffer, the ADB mouse and keyboard, a file copied by the Finder, Terminal, Paint, Write, Sheets, Shut Down; from the ROM with 8 MB; the screen at 1, 2, 4, 8 and 32 bits per pixel |

On 2026-12-06, with the images this tree builds:

```
passed   unit tests
passed   QEMU Quadra 800: kernel, userland, network
passed   QEMU Quadra 800 from its ROM: SCSI disk, network
passed   QEMU Quadra 800 from its ROM: loader flags, screen, keyboard
passed   MAME Macintosh IIfx (68030): SCSI disk
passed   MAME Macintosh IIfx (68030): floppy
passed   System 8 on this machine: window server, Finder, programs
passed   System 8 on QEMU Quadra 800: its disk, screen, mouse, keyboard
passed   Basilisk II Macintosh IIci (16 MB, 640x480): Linux, shell, Ethernet, loader check
passed   Basilisk II Macintosh SE/30 (8 MB, 512x342): Linux, shell, Ethernet, loader check
```

Read those passes with the following in mind.

**What the Basilisk II run proves, and does not.** It boots the floppy for
Basilisk II under a IIci's ROM and reads the Mac's screen: Linux comes up to
a shell, commands typed on the keyboard run, the kernel gets an address by
DHCP, pings the emulator's gateway and fetches a page from a web server on
the host, and `poweroff` ends the emulator. That is a different kernel and
userland from the SE/30 system's, on no Macintosh hardware at all. What it
has in common with the SE/30 system is the boot loader, whose way through a
Mac ROM from a floppy it does exercise.

**What the IIfx runs prove, and do not.** MAME's IIfx is there because it is
the one 68030 Mac that MAME could start with the ROMs to hand, not because
it resembles an SE/30 (it does not share its ROM, SCSI chip or serial
wiring). The test shows that on a 68030 the ROM had address translation on,
that the loader had switched it off by the time it wrote the kernel's
bootinfo, and that the kernel then came up as far as running the start-up
script. Beyond that:

* A shell on its serial port does not get going: kernel messages come out,
  but a shell's output stops after a character or two. MAME's source has
  the IIfx's serial controller raise no interrupts in the mode Linux needs
  it in, which fits; it was not looked into further. So no command has
  been run on the 68030.
* The kernel is told not to look for SCSI disks there
  (`scsi_mod.scan=none`). Left to, it finds the boot disk and then gets no
  further, and why was not found out. The system runs from memory, so the
  boot does not need the disk; but SCSI disks under Linux are untested on
  any 68030.
* MAME 0.287 itself crashes about one start in eight with a null modem on
  the IIfx's serial port. The test starts it again and says so.

**What is unproven.**

* **Anything on real hardware.**
* **The SE/30's ROM booting this.** MAME emulates an SE/30 but needs two
  more ROM files than were to hand: the video ROM
  (`roms/macse30/se30vrom.uk6`, 8 KB, CRC32 b74c3463) and the ADB
  controller's (`roms/adbmodem/342s0440-b.bin`, 1 KB, CRC32 cffb33eb). With
  those, `MACHINE=macse30 test/mame_boot_test.py` is the test to run; it
  has never been run. What is known of that ROM is in
  [docs/boot-loader.md](docs/boot-loader.md): how it reports RAM, and that
  its translation tables pass the loader's check.
* **The SE/30's hardware under Linux**: its screen, ADB keyboard, SCSI chip
  and floppy drive. The drivers are the kernel's own and are built in; the
  keyboard driver is the one QEMU's Quadra exercises.
* **Ethernet as an SE/30 has it.** Networking is proven with QEMU's SONIC
  chip (`macsonic`). The driver for the usual SE/30 cards, `mac8390`, has
  never run here. MAME can emulate such a card
  (`MAME_ARGS='-pds030 ethermac30'`) given the card's ROM,
  `roms/pds30_emac/5000118-00-01.bin` (16 KB, CRC32 49a602ec).
* **The loader refusing a Mac it should refuse.** That rests on the unit
  test: no emulated Mac that could be started here has a memory map the
  loader must turn away.

## Limits

* **The IIci, IIsi and other Macs that do not keep their RAM in one piece
  starting at address 0** are turned away with a message. The loader
  switches address translation off and carries on at the same addresses,
  which only works where the ROM had mapped RAM onto itself. It finds that
  out by walking the ROM's translation tables, not by the Mac's model.
* **Quadras and the IIfx** start in emulation, which is how this was
  tested, but are not what it is for. On a IIfx the keyboard and floppy
  drive sit behind I/O processors the kernel configuration has no drivers
  for.
* A Mac with no screen works, at the cost of 256 KB of RAM: the kernel's
  early boot code draws on a screen whether there is one or not, so the
  loader sets one aside.
* The kernel is built with `CONFIG_EARLY_PRINTK`, so its very first
  messages go to the screen and the modem port unasked. That is deliberate
  for a system that has not met real hardware yet.
* No swap, no modules, no IPv6, and only ext2 and HFS as filesystems: it
  was sized to fit a 1.44 MB floppy along with Dropbear SSH (760 bytes free).
* **The Basilisk II system** runs in Basilisk II and nowhere else, and was
  tried with one build of it (Debian's `basilisk2` 0.9.20251105, an SDL
  build without the JIT compiler, with a IIci ROM). It relies on how that
  emulator numbers its private opcodes, which the kernel can check for one
  of them only. It has no disks, its screen is black and white, and its
  Ethernet carries IPv4 and ARP only. Without an MMU, a program that goes
  wrong can take the whole system with it.

## Layout

```
boot/       the boot loader, and mkdisk.py, which assembles the images
kernel/     the kernel configurations, and the platform for Basilisk II
userland/   BusyBox configurations and the root filesystems' own files
system8/    System 8: its window server, Finder, programs, fonts and icons
scripts/    build steps, in the order given above, and the three run-*.sh
test/       tests, one per emulator, and what they share
docs/       notes on the boot loader and the Mac ROMs, on Basilisk II, and
            on System 8
```

`src/`, `build/`, `out/`, `tools/` and `roms/` are created by the scripts
or by you and are not part of the repository.

## Licence

GPL-2.0, like the kernel this builds and borrows from (the boot loader
uses the kernel's xz and gzip decoders and its console font). See
[LICENSE](LICENSE). ROM images are Apple's and are not included.
