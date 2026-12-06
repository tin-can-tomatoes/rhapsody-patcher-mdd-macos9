# rhapsody-patcher-mdd-macos9

**Rhapsody MDD Patcher** (`RhapPatcher.bin`, creator `RhMD`, version 0.8) is a
Mac OS 9 (PowerPC) application that prepares an installed Rhapsody 5.6 (Mac OS
X Server 1.2v3) system for the Power Mac G4 MDD (PowerMac3,6). Run it under
Mac OS 9 on the MDD: it finds the disk holding the Rhapsody system on one of
the machine's ATA buses and applies or removes each patch Rhapsody needs on
the MDD. It reads and writes the disk through the Mac OS 9 ATA Manager, so the
Rhapsody disk does not have to be mounted.

The patch logic is
[rhapsody-patcher-common](https://github.com/tin-can-tomatoes/rhapsody-patcher-common)
(in `common/`). The same patches can be applied from Linux with `rhap-mdd-patch`
from [rhapsody-patcher-mdd-linux](https://github.com/tin-can-tomatoes/rhapsody-patcher-mdd-linux),
which also builds an installer disc image that installs an already patched
system. The sound driver is in
[rhapsody-drivers-mdd](https://github.com/tin-can-tomatoes/rhapsody-drivers-mdd).

## What each row changes

| Row | What changes | Where | Undo |
|---|---|---|---|
| Kernel clock fix | 5 instruction words in `/mach_kernel`. Stops the CPU speed measurement overflowing a signed 32-bit value above about 1.07 GHz, which otherwise makes the kernel timer run far too slowly | Rhapsody disk | Writes Apple's original words back |
| Boot loader | Replaces the 10429-byte Open Firmware script header of BootX. The new header (v4) adds `PowerMac3,6` to the `<COMPATIBLE>` list and, on that model only, sets the Sawtooth identity, deletes the display cards' `Sime` property and opens the Ethernet port; it does not read or change `boot-args`. The new header is made by the app from the original header it reads from the disk; before writing it, the app saves that original as `BootX header backup` next to the app. An earlier patched header (v3, written by 0.7, or v2, written by 0.2-0.6) is updated: our part of the header is replaced, and before writing, the app saves the header being replaced as `BootX header previous` next to the app. The first patched header (v1) can be updated only when Apple's original is available (a valid backup file, or a build with the original built in) | Rhapsody disk | Writes Apple's original header back from the backup file (or the copy built into the app, in builds that have one). Without either, Undo of v4 puts back the v3 or v2 header from `BootX header previous`, and the message line says which |
| Rage 128 driver | Replaces the contents of `/private/Drivers/ppc/IONDRV.config/ATYRage_ndrv` with the `ATY,Rage128y` driver copied from this Mac's "ATI Driver Update", with the standard 1920x1080 timing, a raised version byte so that BootX prefers it over the card's ROM driver, and (from 0.3) two instruction words in its start-up code made unconditional branches so that it should keep the saved screen resolution across restarts. A driver installed by an earlier version is recognised and can be updated. Before the first install the original file is saved as `ATYRage_ndrv backup` next to the app | Rhapsody disk | Writes the saved original back; needs that backup file |
| Kernel 1920x1080 | 2 data words in the kernel's monitor timing table: the 512x384 60 Hz entry becomes 1920x1080 60 Hz (timing ID 510), so the mode can be offered when the monitor's EDID lists it | Rhapsody disk | Writes the original words back |
| Kernel: find NVRAM areas early (saved resolution) | 1 instruction word in `/mach_kernel` (file offset 0x220F8C, `48000441` becomes `4BFFF689`): in `ppc_init`, the call that only prints the machine class becomes a call to `InitNVRAMPartitions`, so that the kernel knows where the NVRAM partitions are before devices read their saved NVRAM properties. Aimed at the saved screen resolution not being restored after a restart on New World machines. This diagnosis comes from reading the kernel. If the machine does not start with it, undo it with this row's Undo under Mac OS 9 | Rhapsody disk | Writes the original word back |
| Mac OS 9 ATI driver | The 8 bytes of the 1920x1080 60 Hz timing entry of the `ATY,Rage128y` driver: ATI's timing (2368-pixel line, 159.84 MHz pixel clock) becomes the standard HDTV timing (2200-pixel line, 148.50 MHz). For all four Rage 128 drivers in that file, use the separate Rage 128 1080p Patcher ([macos9-rage-patch](https://github.com/tin-can-tomatoes/macos9-rage-patch)) | "ATI Driver Update" in the running System Folder's Extensions | Writes ATI's bytes back |

Mac OS 9 has to be restarted for a changed "ATI Driver Update" to take
effect.

### The boot loader header's Sime step

On the MDD, the Rage 128 card's Open Firmware code publishes its own copy of
the saved screen mode, as a `Sime` property on the card's node, in the ROM's
older mode numbering. That copy hides the one the kernel would take from
NVRAM, the replacement driver does not know the ROM's mode number, and the
kernel falls back to 640x480. Since v3 the header's boot script deletes `Sime`
from the nodes of the four PCI slots and the AGP slot before the kernel starts
(on a PowerMac3,6 only; each lookup and deletion is guarded with `catch`, so a
missing node or property cannot stop the boot).

### v4 replaces v3: `boot-args` is left alone

The v3 header written by 0.7 (and v2 before it) also added `srv=1` to Open
Firmware's `boot-args` at every boot when no `srv=` was present. Rhapsody's own
startup script `/etc/startup/0200_Tune` manages that flag: on a system
configured as a server (AFP or QuickTime streaming server on) it adds `srv=1`
and restarts once; on a system that is not, it removes `srv=1` and restarts
once ("Rebooting without server configuration"). On an installation not
configured as a server the two fought, and the machine restarted endlessly;
this was observed on the owner's MDD with a clean, non-server installation and
0.7. The v4 header written by 0.8 does not read or write `boot-args` at all,
so `0200_Tune` settles the flag with its own single restart on the first boot,
which is stock behaviour. Everything else in the boot script is unchanged.
Use 0.8 to update a disk that carries v3: the row shows "earlier version
applied" and offers Update.

To get a disk out of the loop, update its header to v4: with this app under
Mac OS 9, or with `rhap-mdd-patch DISK apply bootx` from Linux
(rhapsody-patcher-mdd-linux).

## Status on real hardware

The owner has run versions up to 0.8 on the MDD under Mac OS 9. These reports
come from the person who ran the app; no log or photograph of the runs was
examined.

Confirmed on the MDD:

- With 0.2: the buttons, the in-window confirmation and writes to the
  Rhapsody disk through the ATA Manager work. The boot loader row updated an
  earlier patched header to the then current one, and the kernel 1920x1080
  row made 1920x1080 appear in Rhapsody's Monitors list with correct geometry
  (with the replacement Rage 128 driver on the disk).
- Deleting the `Sime` property by hand at the Open Firmware prompt brought
  up the saved 1920x1080 from boot, and with 0.7 the scripted `Sime` step of
  the v3 header was confirmed.
- With 0.7, the v3 header put a clean installation not configured as a
  server into an endless restart loop (see above); 0.8 fixes this.
- With 0.8, on a disk freshly written from a clean post-install image of the system and after
  resetting the Mac's parameter RAM: every row applied; the Rhapsody volume was
  chosen with Mac OS 9's Startup Disk control panel and the MDD started from it;
  the first-run assistant completed; there was no restart loop; and a
  resolution chosen in Monitors was still in effect after a restart.

Not confirmed on hardware (no result reported):

- which of the three resolution-related changes are needed: the `Sime` step
  of the boot script, the Rage 128 driver's start-up change (0.3) and the
  early-NVRAM kernel patch (0.5) were all applied when the resolution
  persisted, and no run has left one of them out;
- what the Finder's Shut Down or Restart does while a scan or patch runs
  (not tried).

Tested elsewhere: the patch logic of 0.4 to 0.8 against disk images on Linux
(including images with moved partitions and moved files, and the installer
CD image, and for 0.8 the updates v2 -> v4 and v3 -> v4 and Undo through the
"previous" file), 0.7 in an emulated Old World machine, and for 0.8 a disk
image with the v4 header and the kernel patches booted to the login window in
an emulated Old World machine (QEMU `g3beige`; the MDD-only part of the boot
script does not run there).

## Safety

The Rhapsody MDD Patcher writes raw sectors to a disk. It is written to be
careful, but it is still a raw disk writer: keep a copy of the Rhapsody disk
before using it.

- It only acts on a disk with exactly one `Apple_Rhapsody_UFS` partition and
  one Rhapsody booter, and only on files it has found by path and identified.
  It refuses to write the first 64 sectors, so the partition map is never
  touched.
- The kernel patches only act on a `/mach_kernel` of exactly 2983828 bytes
  whose MD5, with every patch site set to Apple's word, is that of Apple's
  1.2v3 kernel; so a different kernel is refused as a whole, and each site
  must then hold exactly the original or the patched word.
- Before any write, every patch checks that the bytes on disk are exactly
  Apple's original or exactly the patched version (by value or MD5).
  Anything else is reported as "unrecognised" and nothing is written.
- Every write is read back and compared, and the patch state is checked
  again afterwards.
- Every patch can be undone. The original words and bytes are built into the
  app. The Rage 128 driver file's original is saved to `ATYRage_ndrv backup`
  when it is first replaced, and the boot loader header's original to
  `BootX header backup` when the patch is first applied; keep both files. The
  released app is built without Apple's original header, so it needs
  `BootX header backup` to undo the boot loader patch. Backup files are
  checked by MD5 before use; `BootX header previous` is only accepted with
  the v2 or v3 header's MD5, and only used by Undo when no original is available.
- The patched boot loader header is made from the disk's own original (or
  from a v2 or v3 header on the disk) and checked against the known MD5 before it
  is written.
- Each action takes two clicks: the first turns the button into "Confirm",
  the second carries it out; clicking elsewhere cancels.
- The app appends what it finds and does to `Rhapsody Patcher Log.txt` next
  to itself.
- Sector addresses are sent as 28-bit LBA, so both Rhapsody partitions must
  lie within the first 128 GB of the disk; a disk where they do not is
  refused, and the app never sends a sector number at or beyond 2^28.

### While the patcher works

A scan (at start-up and with Rescan) and a confirmed Apply, Undo or Update run
in a cooperative Thread Manager thread, so the window keeps redrawing and can
be moved, and other applications keep running, while the disk is read and
written. A status line ("Checking the kernel (2.9 MB)...", "Writing the
Rage 128 driver...", "Checking the disk again...") and a progress bar show
what is happening; every patch is followed by a fresh scan of the disk, which
takes most of the time. Locating everything reads about 5900 sectors (about
2.9 MB), almost all of it to check the whole kernel file.

Meanwhile every row button, Rescan, Quit, the Patches menu and About are
disabled. Quit (also the close box and Command-Q) is refused, not postponed:
a patch, once started, always runs to its end. There is no Cancel. Do not use
the Finder's Shut Down or Restart until it has finished. Dragging the window
or holding a menu open pauses the work between two disk transfers. The app
also gets time while another application is in front, so an operation
carries on in the background. If the Thread Manager cannot make a thread, the
operation runs without returning to the event loop (the window cannot be
moved until it has finished; the log says so).

## Getting the app onto Mac OS 9

`RhapPatcher.bin` (attached to the release) is MacBinary: one file holding the
data fork (the PEF code), the resource fork, and the Finder type (`APPL`) and
creator. Copy it to the Mac by any route (network share, FTP, CD, USB stick)
and decode it there with StuffIt Expander or another MacBinary decoder; the
result is a double-clickable application. Copying the decoded app across a
non-Mac file system loses its resource fork and type, so decode on the Mac.

The app needs a PowerPC Mac running Mac OS 9, asks for a 4 MB memory
partition, needs the Rhapsody disk on an ATA bus served by the ATA Manager,
and imports `ThreadsLib` (the Thread Manager, part of Mac OS since 7.5):
without it the app does not start. The "Rage 128 driver" and "Mac OS 9 ATI
driver" rows also need ATI's "ATI Driver Update" 2.4.4 (data fork of 3010576
bytes) in the running System Folder's Extensions.

## Building

The app is built with [Retro68](https://github.com/autc04/Retro68)'s PowerPC
toolchain: GCC produces an XCOFF executable, `MakePEF` turns it into a PEF
code fragment, and `Rez` wraps that fragment and the resources from
`src/app.r` into a MacBinary file.

### Prerequisites (Arch Linux)

- A Retro68 build with PowerPC support installed under `/opt/retro68`
  (`powerpc-apple-macos-gcc`, `MakePEF`, `Rez` and `RIncludes`), for example
  from an Arch package of Retro68. `/opt/retro68/bin` does not need to be on
  `PATH`.
- `meson`, `ninja` and Python 3: `sudo pacman -S meson ninja python`.

If `meson setup` stops with "Unknown linker(s)" naming
`powerpc-apple-macos-ar`, run that program by hand: Retro68's binutils may be
linked against flex's `libfl.so.2`, which on Arch comes from the `flex`
package. If Retro68 lives somewhere else, change the `retro68` constant at the
top of `cross/retro68-ppc.ini`; every path in that file is derived from it.

### Build

```sh
git submodule update --init          # common/ is a git submodule
meson setup build --cross-file cross/retro68-ppc.ini
meson compile -C build
```

This produces `build/RhapPatcher.bin` (with the intermediate `.xcoff` and
`.pef` next to it). Meson reaches `common/` through the symbolic link
`subprojects/common`. `meson setup` reports "Apple's original BootX header
built in: NO"; that is the configuration of the released app. Building
Apple's header in (`-Dcommon:bootx_source=...`, see `common/README.md`) lets
Undo and the v1 update work without the backup file, but such an app contains
Apple's text and must not be published.

## Layout

```
meson.build                 build definition
cross/retro68-ppc.ini       Meson cross file for Retro68 (PowerPC)
src/mac_main.c              the app (Mac OS 9 user interface, ATA Manager disk access)
src/app.r                   Rez source: 'cfrg' and 4 MB 'SIZE' resources
common/                     rhapsody-patcher-common (git submodule): the patch logic
subprojects/common          symbolic link to ../common, for Meson
```

Licensed under the MIT License; see [LICENSE](LICENSE).
