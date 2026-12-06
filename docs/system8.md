# System 8

A Macintosh desktop for the Linux in this repository: a window server, a
Finder and a few programs, drawn the way Copland was going to be. Copland
was Apple's "System 8", the Mac OS that was promised for 1996 and never
shipped: gray *Platinum* windows with ridged title bars, themes, a Finder
that did not stop while it copied, and under it all a kernel that kept
programs out of each other's memory and decided for itself who ran when.

Here that kernel is Linux, so the hard half is simply true. System 8 is the
other half: what you look at.

![The desktop](system8-desktop.png)

The fonts, the icons and every line of code were made for it; the
appearance is Copland's and Mac OS 8's by imitation, not by copying.
Clean-room 68k Mac OS binary and Toolbox API compatibility ("Classic")
is built in and can be switched on or off at any time in the Classic
control panel.

## What is there

* **The window server** (`System`, in the System Folder). Owns the screen,
  the mouse and the keyboard. Draws the menu bar, the frames of windows and
  the pointer; programs draw what is inside their windows, into memory they
  share with it. Windows can be dragged (whole, not as outlines, on a
  machine fast enough for that), resized, zoomed and rolled up into their
  title bars.
* **The Finder.** Disks and the Trash on the desktop; folders in windows, as
  icons or as a list; opening, renaming, duplicating, dragging between
  folders, the Trash, Get Info, About This Computer. Anything big it copies
  behind the scenes: a window says how far the copy has got, and the Finder
  goes on doing what it is asked.
* **SimpleText**, which edits plain text; **Paint**, a black-and-white
  bitmap painting program; **Write**, a word processor with styled text and
  a ruler; **Sheets**, a spreadsheet with formulas, formatting and SYLK/CSV
  files; **Terminal**, a window onto the Linux underneath; **Calculator**;
  **Appearance**, which switches among four looks while everything is
  running: Platinum, Hi-Tech, Gizmo, and plain black and white;
  **Sound**, which selects the alert sound from `System Folder/Sounds` and
  adjusts the 0–7 speaker volume (driving the Macintosh Apple Sound Chip /
  EASC, or flashing the menu bar when muted); and
  **Classic**, the control panel that turns 68k Mac OS binary and API
  compatibility on or off, sets per-app memory and Gestalt system version,
  lists running Classic applications, and stops them.
* **Classic Mac OS compatibility** (`System Folder/Classic` and `libmacos.a`):
  a clean-room 68000/68020 interpreter, Segment Loader (`CODE 0` / `_LoadSeg`),
  Resource Manager, guest Memory Manager, and Line-A (`0xAxxx`) Toolbox & OS
  trap dispatcher bridged directly onto System 8 windows, menus, controls,
  dialogs, QuickDraw and clipboard. Loads MacBinary II/III, Linux HFS
  `<file>/rsrc`, AppleDouble (`._*`), and raw resource fork binaries, with
  no Apple ROM required. Sample 68000 binaries (`Classic Sketch` and
  `Mac Info 68k`) live in `Applications/Classic Applications`. Native C
  programs can also compile directly against `system8/include/macos/` and
  `libmacos.a`.

On a screen with one bit per pixel, which is what an SE/30 has, everything
is drawn in black and white, and comes out looking like System 7.

![On an SE/30's screen](system8-se30.png)

Both pictures are of the Macintosh programs at work on QEMU's Quadra 800.
The first is its screen. QEMU has no screen the size of an SE/30's, so for
the second another window server was started there, one that draws into
memory laid out as that screen is, and the picture is of that memory.

The file `Read Me` on the disk, which the Finder's Help menu opens, says how
to get around.

## Building and running

After the first three steps in the README, which fetch the tools and the
kernel's source and build the toolchain:

```sh
scripts/build-system8.sh            # the programs, and their folders
scripts/build-userland.sh system8   # the root filesystem
scripts/build-kernel.sh system8     # the kernel, in build/linux-system8
scripts/make-disk.sh system8        # out/system8.hda
scripts/run-system8.sh              # in a window, on QEMU's Quadra 800
```

`mke2fs` and `debugfs` (from e2fsprogs) are needed for the fourth.
`scripts/run-system8.sh` says at its top what it can be told: a bigger
screen, to keep what you change on the disk, to do without a ROM.

There is no floppy. System 8 runs from the disk it is on, and
`out/system8.hda` is that disk: put it on a BlueSCSI or the like as the
README describes for `linux-se30.hda`.

To try it without an emulator, on the machine you are sitting at:

```sh
scripts/build-system8.sh host
test/system8_host_test.py
```

That builds the same programs for this machine and runs them against a
screen that is only memory. There is no window to look at: the test leaves
pictures of what it did in `build/logs`.

## How it is put together

### The disk

`out/system8.hda` is the boot disk of the plain system with its last
partition filled in: a Linux (ext2) filesystem called "Macintosh HD". It
holds two things at once. One is an ordinary root filesystem (`/bin`,
`/etc` and so on: the same BusyBox userland as the plain system). The other
is what the Finder shows of it:

```
System Folder/System              the window server
System Folder/Finder
System Folder/Classic             the 68k Mac OS binary runner
System Folder/Apple Menu Items/   what the Apple menu lists
System Folder/Preferences/        Appearance, Sound and Classic preferences
System Folder/Sounds/             alert sounds (22257 Hz 8-bit WAV)
Applications/                     SimpleText, Paint, Write, Sheets, Terminal,
                                  Calculator, Appearance, Sound, Classic
Applications/Classic Applications/ sample 68000 MacBinary APPL binaries
Documents/
Read Me
```

The Finder does not show the Linux folders at the top of the disk, or
anything whose name starts with a period. Terminal shows it all.

### Starting up

![Welcome to Macintosh boot screen](system8-boot.png)

Instead of scrolling kernel text on a black screen, System 8 starts with a
"Welcome to Macintosh" boot screen and progress bar shared across every
stage (`boot/splash.h`):

1. **Stage 2 boot loader** (`boot/stage2.c`, built with `FLAGS=splash` on
   System 8 disks) draws the card over the classic 50% gray screen and
   advances the bar while reading and unpacking the kernel. Passing
   `verbose` or `pause` switches back to the diagnostic text loader.
2. **Linux kernel** (`kernel/system8.config`) builds without
   `CONFIG_EARLY_PRINTK` or `CONFIG_LOGO`, enables
   `CONFIG_FRAMEBUFFER_CONSOLE_DEFERRED_TAKEOVER`, and puts kernel messages
   on the modem port (`console=ttyS0,9600 quiet`) so the framebuffer stays
   untouched until a graphical program—or the fallback shell—claims it.
   `CONFIG_INPUT_EVDEV` exposes the mouse and keyboard as input events.
3. **Early userspace** (`/init`, which is `ontodisk` in `tools/ontodisk.c`,
   followed by `volumes` in `tools/volumes.c`) still starts from the
   initramfs in memory. Once it finds a disk with a System Folder on it, it
   advances the progress bar (drawing the full boot screen first when QEMU
   loads the kernel directly without the ROM loader), makes that disk the
   root filesystem and deletes the copy in memory—giving back some 700 KB, a
   good deal on an 8 MB machine. `init` on the disk then runs start-up,
   mounts any other disks under `/Volumes` (Macintosh HFS ones read-only),
   and starts the window server.
4. **The window server** (`server/wm.c`) keeps the same "Welcome to
   Macintosh" card in place while advancing the bar as the Finder connects,
   then reveals the desktop and menu bar once the Finder opens its desktop
   window.

If no disk with a System Folder is found, nothing is lost: the system stays
in memory and `/sbin/system8-session` prints a notice on `tty1`, which
triggers deferred framebuffer console takeover and opens the plain root
shell on the screen.

The window server ends with a status that says why. `Shut Down` and
`Restart` in the Finder's Special menu become `poweroff` and `reboot`
(`/sbin/system8-session`); if it ends any other way, `init` starts it again.

### The window server

Everything is drawn into memory first, one byte per pixel, each byte one of
a fixed 256 colors: the palette a Mac's ROM loads into an 8-bit screen.
Only the last step knows what the real screen holds, and turns the bytes
that changed into that: one bit per pixel (grays become the patterns of
dots QuickDraw used), two, four or eight with a palette, or sixteen and up.
The pointer is added on the way, so moving it costs nothing but the pixels
under it. On a 1-bit screen that last step is most of the work there is,
and it is done eight pixels at a time wherever eight are of one color,
which is nearly everywhere.

For each window the server keeps the region of it that nothing covers. When
part of the screen has to be redrawn, each window paints only where its
region and that part meet, from the picture its program keeps of its
inside. So moving a window, or uncovering one, asks nothing of any program,
and a program that is busy or stuck still has its windows drawn.

The outlines that follow the pointer when something is dragged, and that
fly out of an icon as it opens, are not painted at all. They are made the
way a Mac always made them, by turning pixels of the frame buffer into
their opposites, and unmade by turning them back, which costs next to
nothing. Copland's windows were to move whole, not as outlines, and these
do where the machine can keep up: the server times its own painting, and a
window that it could not paint twice over in 60 ms goes as an outline.

Programs reach it over a Unix socket (`include/s8/proto.h`). A window's
picture is memory the two share; the rest is small messages: make this
window, this part of it changed, here are my menus; and coming back, the
mouse went down here, this key, this menu item, make your window this size.
The menu bar and the menus are the server's, drawn for whichever program is
in front from what that program has told it.

A program that stops answering is left behind, not waited for: what it has
not read is queued up to a point, and where the pointer went is not queued
at all. The Finder is started by the server and started again if it ends.

### Programs

A program is an ordinary Linux program linked with the library in `lib/`
(`include/s8/app.h`): windows, events, menus, and controls drawn in the
current appearance. Each directory under `apps/` with a `name` file is one
program; smaller ones are a single file (`apps/calculator/main.c` is the
shortest), and Paint, Write and Sheets are split into a few files each.

A program says which parts of a window have changed and draws those again,
no more. A few such parts are kept apart, so that a caret here and a scroll
bar there do not cost everything between them; SimpleText and Write go
further, laying out only the paragraphs a change touched and drawing only
the lines that came out different.

### Paint

A black-and-white bitmap painting program on a fixed page of 576 by 720
pixels (8 by 10 inches at 72 pixels to the inch, `apps/paint/`). Down the
left are twenty tools — lasso, marquee, hand, text, paint bucket, spray can,
brush, pencil, line, eraser, and framed or filled rectangles, rounded
rectangles, ovals, freehand shapes and polygons — with four line widths
below them and thirty-eight patterns along the bottom. Selections float
while moved and can be cut, copied, pasted, inverted, filled, flipped or
rotated; Goodies offers an 8-pixel grid, five brush shapes and 8× FatBits
magnification; one level of Undo swaps back and forth.

![Paint on QEMU's Quadra 800](system8-paint.png)

Pictures are kept in MacPaint's format: a 512-byte header carrying the
patterns followed by 720 PackBits-compressed rows, so files open in either
program and exchange with Netpbm's `macptopbm` and `pbmtomacp`. MacBinary-
wrapped files are read as well.

### Write

A word processor (`apps/write/`) with a fixed six-inch column under a ruler.
Type can use the three built-in fonts (`Small`, `System`, `Fixed Width`) at
regular or double size (`lib/text.c` scales the bitmap fonts and draws
outline and shadow styles), in plain, bold, italic, underline, outline or
shadow. Paragraphs have left, center, right or justified alignment, single,
one-and-a-half or double line spacing, and left, first-line and right
indents set from the Format menu or by dragging the markers on the ruler.
Search provides Find, Find Again and Change All; Undo takes back the last
operation or typing run; Copy and Paste keep styles inside Write while still
sharing plain text with other programs through the server's clipboard.

![Write on QEMU's Quadra 800](system8-write.png)

Both pictures above are of the Macintosh programs at work on QEMU's Quadra
800's screen.

Write keeps its documents as a portable subset of Rich Text Format (RTF) and
reads RTF written by other word processors, ignoring features it does not
display. Plain-text files open into an untitled document so they are not
overwritten with RTF unasked; File > Save As Text writes plain UTF-8. The
Finder tells Paint pictures, Write documents, Sheets spreadsheets and plain
text apart by looking at the first bytes of a file (or `.slk`/`.csv`
endings), gives each its own icon, and opens it in the matching program.

### Sheets

A spreadsheet (`apps/sheets/`) of 256 rows by 64 columns (`A1`..`BL256`),
backed by a sparse hash table so small workbooks use little memory on an
8 MB SE/30. Across the top is a formula bar with a cell/range name box,
cancel and confirm buttons, and an entry field; clicking or dragging cells
while editing a formula inserts their A1 reference or range. Column headers
drag to resize and double-click to auto-fit, and the bottom-left status bar
shows live `Sum` and `Avg` for multi-cell selections.

Formulas support standard operator precedence, relative and absolute (`$A$1`)
references, cycle detection (`#CIRC!`), short-circuit `IF`, and built-in
aggregation, math, logic, lookup and text functions (`SUM`, `AVERAGE`, `MIN`,
`MAX`, `COUNT`, `COUNTA`, `COUNTBLANK`, `PRODUCT`, `MEDIAN`, `STDEV`, `SUMIF`,
`COUNTIF`, `IF`, `IFERROR`, `AND`, `OR`, `NOT`, `VLOOKUP`, `INDEX`, `MATCH`,
`ROUND`, `SQRT`, `MOD`, `POWER`, `LOG`, `LEFT`, `RIGHT`, `MID`, `CONCAT`, and
more). Fill Down, Fill Right, drag-handle fill, Insert/Delete Row/Column,
Sort, Auto-Sum, number formats (General, Fixed, Currency, Percent, Comma,
Integer), alignment, Bold/Italic, Undo, Find, Go To Cell and Show Formulas
are included.

![Sheets on System 8](system8-sheets.png)

Sheets keeps its workbooks in standard SYLK (`ID;P...`, with R1C1 formulas,
cached values, column widths and cell formats) and imports/exports RFC-4180
CSV. CSV files open into an unsaved sheet so Save does not overwrite them with
SYLK unasked; File > Save As CSV writes evaluated values.

### Copying

Copland's Finder was to go on working while it copied. This one does, by
the oldest means Unix has: it splits in two (`fork`), and the half that is
new copies and does nothing else, saying how far it has got through a pipe
(`finder/copy.c`). It is given a low priority, so that whatever else there
is to do comes first, and the Finder proper is free meanwhile. Once a copy
has lasted a third of a second it gets a window, with a bar that fills and
a button that stops it. Closing the window stops it too.

What is being copied is made under a name the Finder does not show, and is
given its own when all of it is there. So nothing half made is ever in a
window, and a copy that fails or is stopped is simply removed. A file of
64 KB or less is not worth any of this: the Finder copies it there and then,
which is sooner done than a process is started.

![A copy going on behind the scenes](system8-copy.png)

Here the Finder has been clicked in while it copies. The picture is of the
Macintosh programs on QEMU again, in memory as the second one above was, and
with the copy told to go slowly: left alone, on QEMU, it is over before it
can be photographed.

### Appearance

How things look is a table of colors by role, which the server hands to
every program and replaces, for every program at once, when the Appearance
control panel says so (`lib/theme.c`). On a 1-bit screen the same table is
filled with black, white and the grays that come out as patterns, and the
same drawing code produces the black-and-white look. "Black & White" in the
control panel does that on a screen that could do more.

### Sound

The window server drives the Macintosh Apple Sound Chip (ASC on the SE/30 and
its relatives; Enhanced ASC on QEMU's Quadra 800) directly via `/dev/mem` from
a dedicated worker process so playback never stalls window painting.
Alert sounds live as 22,257 Hz 8-bit unsigned mono WAV files in
`System Folder/Sounds/` (generated with `scripts/generate-sounds.sh` via the
ElevenLabs Sound Effects API; users can drop additional WAV files there as
well). The **Sound** control panel sets the 0–7 speaker volume, Mute toggle,
and alert sound (`System Folder/Preferences/Sound`). Classic 68k apps also
stream 22,257 Hz PCM through the same engine via `SoundBase` VBL audio (such as
RealSound) and the `.Sound` driver's Free-Form Synthesizer, honoring the shared
volume control. On Quadra-class Macs (including QEMU's Quadra 800),
`kernel/mac_asc_irq.patch` registers a minimal `IRQ_AUTO_5` acknowledge handler
so FIFO underflows during disk I/O never stall the machine. When muted or
without audio hardware, alerts fall back to flashing the menu bar.

### The back door

The server listens on a second socket for commands, one line of text each:
put the pointer here, press this key, what windows are there, save a
picture of the screen. `s8ctl` sends one (`s8ctl windows`); the list is at
the top of `server/control.c`. The tests are built on it, and it is there
on the Mac too. One of them is for a Mac in particular: `s8ctl time click
100 100 2` clicks twice at that place and says how long it was until every
program had caught up, by the Mac's own clock.

## What has been tested

Three tests cover System 8, all run by `test/all.sh`.

`test/unit.sh` includes C unit tests (`test/paint_test.c`,
`test/write_test.c` and `test/sheets_test.c`) built with AddressSanitizer and
UndefinedBehaviorSanitizer where the compiler has them: they check Paint's
packed 1-bit drawing, blitting, flood fill, lasso tightening and PackBits
files, Write's style runs, paragraph formats, UTF-8 cleaning and RTF
reader/writer, and Sheets's sparse store, formula parser/evaluator, cycle
detection, structural edits and SYLK/CSV files, against reference models and
fuzz inputs.

`test/system8_host_test.py` runs everything above the kernel on this
machine, with the compiler's checks for memory and arithmetic mistakes
built in, on two screens: 640 by 480 in 256 colors, and an SE/30's 512 by
342 in black and white. It works the Finder and the other programs through
the back door and checks what files and windows there are afterwards:
folders made, renamed, copied, dragged and thrown away; a big file copied
while the Finder opens a window, and a copy stopped half way; text typed,
saved, copied from one program and pasted in another; Paint opened from a
picture's icon, its tools, Undo, selections, FatBits, Save As and (when
installed) Netpbm `macptopbm`/`pbmtomacp` interoperability; Write opened
from an RTF icon, its fonts, styles, ruler buttons and markers, Undo,
styled Copy/Paste, Find, Change All, Save As Text and plain-text import;
Sheets opened from a SYLK icon, point-and-click formulas, Fill Down, Auto-Sum,
formatting, column resize, Copy/Paste with relative formulas, Undo, CSV
export/import and incremental redraws;
windows moved, zoomed and rolled up; the appearance changed under running
programs; Paint, Write and Sheets fitting on the 512 by 342 1-bit screen; and the
Finder killed in the middle of a copy, and back again with nothing half made
left behind.

It looks at the screen as well. Programs and the server draw only what has
changed, SimpleText and Write lay out only the paragraphs that were changed
(Write also checks its incremental layout against a full relayout on every
edit under `S8_SELF_CHECK=1`), and outlines are put straight onto the screen
and taken off it again: so at a number of points the test has everything
laid out and drawn afresh, and the screen has to be, pixel for pixel, as it
was.

A third run has a second disk on the desktop, which on this machine is a
folder on another filesystem. What is dragged to it is copied and stays
where it was; what is thrown away from it is copied into the Trash and then
removed; and if it cannot be removed, it is not copied either.

`test/system8_qemu_test.py` boots `out/system8.hda` on QEMU's Quadra 800,
several ways:

* with the kernel loaded by QEMU, in 256 colors. The system moves onto the
  disk; the window server takes the frame buffer; QEMU's emulated ADB mouse
  is walked to the disk's icon and double-clicked, and Command-W is pressed
  on its keyboard; the Finder duplicates a file of 300 KB, which it does by
  way of a process of its own; Terminal is started from the Finder and runs
  what is typed into its window; a shell that spins for ever in that window
  does not stop the Finder answering its menus; Paint draws a rectangle,
  pours a pattern into it and saves a file verified pixel for pixel; Write
  sets styled text and paragraph alignment and saves Rich Text verified on
  the host; Sheets enters values and a `SUM` formula, applies Currency
  formatting, and saves SYLK verified on the host; Shut Down powers the machine off.
* from the Quadra's ROM, through the boot loader, with 8 MB of memory. The
  desktop comes up, the Macintosh partition on the disk is mounted beside
  the System 8 one, and with the Finder and SimpleText running about 1.5 MB
  is still free.
* with the Quadra's other kinds of screen: millions of colors, 16 grays and
  4 grays. Here, and in 256 colors, QEMU's own picture of the screen has
  the colors the window server drew.
* with one bit per pixel. Everything on the frame buffer is black or white.

**What that leaves unproven** is what the README says of the plain system,
and then some:

* **Any real Macintosh.** Nothing here has run on one.
* **A 68030.** QEMU's Quadra is a 68040. The programs are compiled for a
  68030 and use nothing a 68030 lacks, but none of them has run on one,
  emulated or real.
* **Speed.** QEMU is no guide to it, and what stands in for a measurement
  is a count of instructions: see [How fast it is](#how-fast-it-is).
* **An SE/30's own screen.** It has 512 by 342 pixels, which has been tried
  only with memory standing in for the screen. And its frame buffer starts
  part of the way into a page of memory. The server allows for that, but no
  screen it has met was like that, so those lines have never done anything.
* **Disks on a 68030.** System 8 has to read its disk. The README notes
  that under MAME's IIfx the kernel stopped while looking for SCSI disks,
  and that why was not found out. If that happens on a real SE/30, there is
  no desktop: the system stays in memory with its shell.
* **One bit per pixel as QEMU shows it.** With the kernel loaded by QEMU
  nothing has told the emulated video card which of its two colors is
  black, so QEMU's window shows that screen washed out. The test reads the
  frame buffer instead. From the ROM, QEMU always starts in 256 colors.

## How fast it is

On an SE/30, nobody knows: none of this has run on one. QEMU is no guide
either, since it runs as fast as the machine under it can. What there is
instead is `test/system8_speed.py`. It has QEMU count instructions and move
the emulated clock on by a fixed time for each, as if the processor did
1.95 million of them a second, or asked to, 3.9 million. A 16 MHz 68030
does something between the two. Every instruction counts alike, memory is
as fast as the processor, and the disk answers at once: a rough measure,
then, and not a model of an SE/30. It is still the measure that showed the
first version of all this taking four seconds of the processor's time to
open a window, and a second for each step of moving one.

The machine is QEMU's Quadra 800 with 8 MB, and the screen is an SE/30's:
512 by 342 in black and white (in memory: QEMU has no such screen). On
2026-12-06, in seconds:

| | at 1.95 million a second | at 3.9 million |
|---|---|---|
| from the kernel starting to the desktop | 27.0 | 13.5 |
| open the disk's window | 0.96 | 0.41 |
| select an icon in it | 0.25 | 0.09 |
| open a menu | 0.23 | 0.10 |
| move the window: each step of the hand | 0.08 | 0.03 |
| let go of it | 0.42 | 0.16 |
| zoom it to fill the screen | 1.35 | 0.55 |
| close it | 0.63 | 0.31 |
| open Read Me, which starts SimpleText | 2.03 | 0.82 |
| type a character into it | 0.18 | 0.07 |
| a page down | 0.68 | 0.30 |
| another window of SimpleText | 1.10 | 0.48 |
| start Paint | 3.88 | 1.41 |
| Paint: draw a rectangle | 0.35 | 0.15 |
| Paint: pour a pattern into it | 0.55 | 0.21 |
| start Write | 2.44 | 0.92 |
| Write: type a character | 0.28 | 0.14 |
| Write: make a word bold | 0.40 | 0.22 |
| duplicate Read Me, 3 K | 0.85 | 0.43 |
| duplicate the folder Applications, 730 K | 11.72 | 4.47 |

Each is from the click or the key until every program has caught up and
nothing on the screen is moving. Finding that out costs 0.06 s by itself
(0.03 in the second column), which is in every line; opening and closing a
window also have in them the rectangles that fly out and in, a fifth of a
second whatever the machine. Before the kernel starts, the boot loader has
it to unpack, which the README puts at under 10 seconds from a SCSI disk on
a 40 MHz machine.

The kernel that was measured says what it is doing to a serial port. On a
Mac it says it on the screen, and at the slower pace that took 2.5 seconds
more: 29.5 to the desktop. With `quiet` on its command line it kept it to
itself, and was back at 27.0. `CMDLINE='console=tty0 quiet'
scripts/make-disk.sh system8` makes a disk with that command line.

Drawing is now the smaller part of this. Of the 27 seconds to the desktop
the kernel has 16 before it runs its first program. Starting a program is
mostly the kernel making a process and reading the program off the disk.
And a click that changes one icon is a number of small messages between
the Finder and the window server, each of them the kernel's work to carry.

The folder is the one copy here that goes on behind the scenes: 50 KB a
second at the slower pace. A good part of that is the kernel's doing and
not the Finder's. BusyBox's `cp -r`, at that pace and with one window
server running where the measurement has two, takes 3.4 seconds over the
same folder. The rest is the Finder's: a window that says how far the copy
has got, drawn again five times a second, and at the end the folder read
again and its window drawn. A real disk would take its own time on top of
all that. The 3 K file is copied there and then; given to a process of its
own it took 1.23 seconds, which is why small files are not.

What was done about the first version is noted in the code where it is: a
1-bit screen made eight pixels at a time (`server/screen.c`), outlines by
turning the screen's own pixels over, rows copied a long word at a time
(`lib/surface.c`), programs drawing only what changed, and the kernel's
first program in C where it was a shell script (`tools/ontodisk.c`). On a
Mac, `s8ctl time` followed by a command (see The back door) measures the
real thing.

## Limits

* One user, who is root, as in the plain system.
* Audio output plays alert sounds and `SysBeep` over the Apple Sound Chip
  (or flashes the menu bar when muted or without audio hardware); streaming
  multichannel Sound Manager synthesis for Classic 68k games is not yet
  emulated.
* The Finder sets icons out on a grid in order of name; they cannot be
  left where they are dropped. It makes no aliases, though it follows
  them. Lists are sorted by name only.
* Four copies at a time go on behind the scenes; for a fifth the Finder
  waits, as it once did for all of them. A copy never takes the place of
  anything: where the name is taken, the Finder says so and leaves it. And a
  copy cut short with no chance to clear up, by the power going off, say,
  leaves what it had made under a name that starts `.copy-`, which the
  Finder does not show.
* SimpleText, Paint, Write, Sheets and Terminal ask for a file by having its name
  typed: there is no dialog for finding one. Terminal's text cannot be
  selected.
* Paint, Write and Sheets each keep one document open at a time, and none prints
  or breaks documents into pages. The server's clipboard carries plain text
  only: Write keeps styles and Sheets keeps formulas and formats on its own
  clipboard while the server's text matches, and Paint keeps copied picture
  pieces to itself. Write has three
  fonts at two sizes (regular and double), and Paint's text tool turns typed
  text into bitmap pixels once you finish typing.
* Menus do not have submenus.
* The disk is an ext2 filesystem and nothing on it checks one. Shut Down
  and Restart leave it clean; switching off does not. Linux mounts it all
  the same, and usually nothing is wrong.
* Text is ASCII and a few signs. Other characters show as a box.
* A program is trusted with the memory it shares: one that shrank the file
  behind a window's picture while the server was drawing it would take the
  server down. `init` would start it again, without the programs.
* The Basilisk II system has none of this: its kernel has no memory
  protection, which is the point of the exercise.

## Layout

```
system8/
  include/s8/   what programs and the server share: drawing, the
                appearance, the messages, the library
  lib/          the library every program links with
  server/       the window server
  finder/       the Finder
  classic/      the 68k Mac OS binary runner (CPU, Memory, Resources, Line-A traps)
  macos/        shared QuickDraw rasterizer and C Mac OS Toolbox API (libmacos.a)
  classic_apps/ sample 68000 MacBinary APPL source and resource specs
  apps/         the other programs, one folder each (including the Classic control panel)
  fonts/        the three typefaces, drawn as text
  icons/        icons, pointers and desktop patterns, drawn as text
  sounds/       alert sound WAV files (22257 Hz 8-bit mono PCM)
  tools/        mkassets.py turns those into C; mkvolume.py makes the disk;
                s8ctl, ontodisk and volumes are small programs for the Mac
  volume/       files that go on the disk as they are
kernel/system8.config      what the kernel needs added
userland/rootfs-system8/   what the root filesystem needs added
```
