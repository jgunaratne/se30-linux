# Linux in Basilisk II

`scripts/run-basilisk.sh` boots Linux to a shell inside [Basilisk II], the
Macintosh emulator. This is how, and why it takes a different kernel from
the one for real Macs.

[Basilisk II]: https://basilisk.cebix.net/

## What Basilisk II is, to a kernel

Basilisk II runs a real Mac ROM on an emulated 68030 (or 68040), and that is
nearly all it emulates. It has

* **no MMU.** The 68030's `pmove` is an illegal instruction there.
* **none of a Mac's chips.** No VIA, no SCC, no ADB or SCSI controller, no
  sound chip, nothing at the addresses a Mac has its hardware at.

It gets Mac OS going all the same by patching the ROM when it loads it:
wherever the ROM would touch hardware, the patched ROM has an instruction of
the emulator's own instead. These are the opcodes `0x71xx`, illegal forms of
`moveq`, which Basilisk II calls EMUL_OPs; each calls a routine inside the
emulator, with the CPU's registers as its arguments. Disks, the clock, the
keyboard and the 60 Hz tick all reach Mac OS that way, through what look to
it like its own drivers and interrupt handlers.

The kernel for real Macs wants an MMU and drives the chips. Neither is
there. `out/linux-se30.dsk` in Basilisk II used to end in a black screen,
the kernel stopped in its first few instructions; now the boot loader sees
where it is and says so instead (below).

## The kernel

mackerel-linux, the kernel tree this project builds from, also runs on
boards without an MMU: its branch `mackerel` has the Mackerel-08, -10 and -F,
built on the kernel's support for the plain 68000 ("M68000", `!MMU`). The
Basilisk II kernel is one more board on that base:

* `src/linux-mackerel` is that branch, at the revision
  `scripts/fetch-sources.sh` pins;
* [kernel/basilisk/overlay](../kernel/basilisk/overlay) holds the platform,
  as new files: `arch/m68k/68000/basilisk/` and `asm/basilisk.h`;
* [kernel/basilisk/hooks.patch](../kernel/basilisk/hooks.patch) changes the
  five existing files that have to know about it (Kconfig, a Makefile, the
  idle loop, the CPU's name);
* [kernel/basilisk_defconfig](../kernel/basilisk_defconfig) configures it.

`scripts/build-kernel.sh basilisk` copies the files in, applies the patch if
it is not applied yet, and builds in `build/linux-basilisk`.

The kernel is 68000 code, which the emulated 68030 runs. From the Mackerel
boards it takes the exception stubs that turn a program's crash into a
signal (`mackerel_entry.S`, `mackerel_traps.c`). What the platform adds:

| File | What it does |
|---|---|
| `config.c` | reads the boot loader's records (RAM size, screen, command line); a first console that paints text into the frame buffer; clock; power off, halt, reset |
| `ints.c` | exception vectors; the one interrupt; the timer |
| `entry.S` | the emulator's opcodes as callable routines; the routines the emulator calls; exception frames that a 68030 builds differently from a 68000 |
| `fb.c` | the screen as a frame buffer device, for the kernel's frame buffer console |
| `kbd.c` | the keyboard as an input device |
| `ether.c` | Ethernet as a network device |

### What it uses of the emulator

**Screen.** A frame buffer, which is ordinary memory to the CPU; the
emulator copies what changes to its window. Basilisk II starts a Mac in
black and white whatever its window is capable of (Mac OS would switch to
colour through the video driver, by a call only it can make), so the console
is one bit per pixel. The kernel picks the font from the screen width
(`lib/fonts/fonts.c`): `VGA8x16` (`80 by 30`) on a 640 by 480 IIci screen
(or larger), and `ProFont6x11` (`85 by 31`) on a 512 by 342 SE/30 screen.
The disk's command line sets `fbcon=margin:1` so any leftover pixel rows or
columns stay black on an inverted monochrome frame buffer
(`FB_VISUAL_MONO01`, where bit 1 is black and `fbcon`'s default margin
colour 0 is white).

**The interrupt.** There is one, level 1. It is raised 60 times a second,
whenever a key is pressed and whenever a packet arrives, and stays raised
until the handler runs the interrupt opcode (`0x7129`; the kernel takes it
from the ROM, where the emulator put it). The opcode does everything that
was pending, inside the emulator:

* it adds one to Mac OS's tick counter, the long word at `0x16A`. The kernel
  reads the counter before and after and advances its own clock by the
  difference;
* it collects the host's input events and brings the window up to date;
* it has the CPU run a Mac OS trap, `_DoVBLTask`, from a word it pushes on
  the stack. There is no Mac OS to run it: the kernel's handler for
  unimplemented instructions steps over it when it comes from kernel mode;
* for each key event it calls the keyboard handler of Mac OS's ADB manager,
  whose address it reads from a table it finds through the pointer at
  `0xCF8`. The kernel points that at a table of its own, with a handler
  that passes the key to the input layer.

It only does the last three once "Mac OS has started", which it tells by
the long word at `0xCFC` reading `WLSC`. The kernel puts that there.

**Clock and entropy.** The emulator writes the time, as Mac OS counts it
(seconds since 1904, local time), to `0x20C` every second. For the time
between two ticks there is an opcode that returns the host's clock in
microseconds (`0x7127`). Because that 1 MHz clock ticks slower than a modern
x86 host can poll it, Linux's `try_to_generate_entropy()` trial at `HZ=60`
would otherwise bail out and leave `getrandom()` (used by `ssh` and
`dropbearkey`) blocked for minutes; `ints.c` installs a
`mach_random_get_entropy` hook combining a call counter with the rotated host
microsecond clock so the kernel's timer-jitter collector measures emulated
iterations between asynchronous host 60 Hz ticks and initialises the CRNG in
about four seconds on first use.

**Ethernet.** Mac OS gets its network from the emulator through a stand-in
for Apple's Ethernet driver: two more opcodes, for the driver's Open and
Control calls, which take Mac OS's parameter blocks. `ether.c` makes those
calls itself. Through Control it learns the station address, sends packets,
and names a routine for the emulator to call with each packet that arrives,
which the emulator does from the interrupt opcode, as with keys. It can
only ask for packets by protocol, so it asks for IPv4 and ARP and sees
nothing else.

The emulator's Ethernet code wants memory from Mac OS, for its own data and
for a buffer to receive into, and asks the way it would ask Mac OS: it has
the CPU run the trap `_NewPtrSysClear`. That arrives at the same handler
as `_DoVBLTask` above, which answers this one from 4 KB set aside in the
kernel.

What the packets then reach is Basilisk II's business, its `ether` setting.
`scripts/run-basilisk.sh` sets `ether slirp`: a network inside the emulator
with a DHCP server, and a gateway at 10.0.2.2 that passes connections on to
the host's network (and is the host itself). With no `ether` setting the
station address reads as zero and the kernel registers no device.

**Idle, power off, reset.** One opcode (`0x7137`) sleeps until the next
interrupt; without it an idle Linux keeps a host CPU fully busy, since the
emulator spins on a `stop` instruction. One (`0x7102`) quits the emulator:
that is `poweroff`. The close button of the emulator's window arrives as the
Mac's power key, which the keyboard driver answers by switching off, so
closing the window works too. `reboot` jumps to where the ROM starts after a
reset, and the Mac boots the floppy again.

So of Mac OS's memory, the emulator still uses those few low addresses, all
in the first page. The kernel keeps that page for its exception vectors and
nothing else; the vectors that share an address with one of them (83, 90,
91 and 131) are never used.

### What had to be found out

* **Stale Mac OS business.** Whatever Mac OS had asked the emulator to do
  later would still be done: a Time Manager task that came due would have
  the emulator look for the task, and for the code to call, in memory that
  now holds the kernel. The kernel starts by running the opcode a Mac's ROM
  runs after a reset (`0x7103`), which makes the emulator drop all of that.
  (In a minute's trial without it, with a test program in the kernel's
  place, nothing of the kind happened. It was not left to chance.)
* **The vector base register.** The kernel's 68000 code takes its vectors to
  be at address 0. A 68030 can have them anywhere; the kernel sets the
  register to 0 rather than rely on the ROM having left it so.
* **Exception frames.** For a bus or address error, a division by zero and
  a few more, Basilisk II's CPU stacks a longer frame than the kernel's entry
  code (written for the 68000 and 68010) expects. `entry.S` cuts them down.
* **Programs and 8 MB of RAM.** Without an MMU programs are "flat" binaries
  loaded into physically contiguous blocks and relocated. Each running copy
  of BusyBox (523 KB, 131 applets) fits inside a single 512 KB contiguous
  block, and Dropbear (225 KB with a 16 KB stack) fits in a single 256 KB
  block; without shared text pages, nested boot scripts (`init` → `rcS` →
  `network` → `eth-up` → `udhcpc` → `default.script` → `ifconfig`) exhausted
  contiguous 512 KB blocks at 8 MB. Trimming the kernel (`SLUB_TINY`,
  `BASE_SMALL`, `LD_DEAD_CODE_DATA_ELIMINATION`, no `KALLSYMS`, leaving
  6,080 kB usable out of 8 MB) and using `exec` in `rcS` and `network` keeps
  peak nesting low so 8 MB boots cleanly with DHCP, `wget`, and `ssh`. The
  toolchain also needed a few corrections to produce working 68000 flat
  binaries; `scripts/build-toolchain.sh` says which and why.

## Userland

BusyBox (131 applets) and the Dropbear 2026.94 SSH client (`ssh`/`dbclient`,
`scp`, `dropbearkey`/`ssh-keygen`, configured with Curve25519, Ed25519,
ChaCha20-Poly1305 and AES-CTR). The servers of the SE/30 system (`dropbear`,
`telnetd`, `httpd`) are omitted: nothing outside can reach them on the
user-mode slirp network the emulator makes up. The shell is `hush`: without
an MMU there is no `fork()`, which `ash` cannot do without. For the same
reason the DHCP client is run in the foreground and ends once it has an
address; the start-up script waits for it, which with the emulator's own DHCP
server takes no time. `scripts/build-userland.sh basilisk` builds both
binaries with the `m68k-mackerel-uclinux-uclibc` toolchain
(`scripts/build-toolchain.sh uclinux`), the one mackerel-linux uses for its
boards without an MMU.

## The boot loader

The same loader as on a real Mac, from the floppy image
`out/linux-basilisk.dsk`. It tells Basilisk II by the emulator's opcode in
the ROM's interrupt handler, and a disk says in its header which kind of
kernel it carries. Kernel and machine have to match:

| Disk | In Basilisk II | On a Mac (or QEMU, MAME) |
|---|---|---|
| `linux-basilisk.dsk` | starts Linux | "this disk is for the Basilisk II emulator" |
| `linux-se30.dsk`, `.hda` | "Basilisk II needs the linux-basilisk disk" | starts Linux |

All four are tested; the refusal on a Mac on QEMU's Quadra 800, with a
SCSI disk marked as the Basilisk II one, since QEMU does not boot floppies.

## What this does not show

`scripts/run-basilisk.sh` defaults to a Macintosh IIci profile (`modelid 5`,
68030 + FPU, 16 MB RAM, 640 by 480 screen) and also offers an SE/30 profile
(`scripts/run-basilisk.sh se30`: `modelid 3`, 8 MB RAM, 512 by 342 screen at
2× magnification). Both use the Macintosh IIci ROM
(`roms/basilisk/maciici.rom`), because Basilisk II refuses the SE/30's own
ROM (`97221136.rom`, version `0x0178`) with `"Unsupported ROM type."`

In either configuration, the Basilisk II system proves nothing about the
SE/30 system (`out/linux-se30.*`) beyond the boot loader's path through a
Mac ROM from a floppy: it is a different (no-MMU) kernel with a different
userland, touching none of the hardware a real Mac has. Its Ethernet in
particular is a conversation with the emulator, not with a network chip:
that it works says nothing about the drivers for the cards a real Mac takes.

Nor is it a general-purpose Linux. There are no disks: Basilisk II's are
Mac OS drivers too, and nothing here speaks to them. The kernel runs only
in Basilisk II, and was only tried with the build of it named in the README.
