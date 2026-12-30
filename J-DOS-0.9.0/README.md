# J-DOS

A small, Linux distribution with the look and feel of a certain Disc Operating system: a pretty realistic C:\> prompt, drive letters,
batch files, a blue-screen editor and a two-panel file manager, running on a custom kernel and a static BusyBox.

> **Status: 0.8.0 (public trial).** Boots PCs that start in legacy BIOS mode (MAY WORK ON UEFI IF YOU DO SOME RUFUS WIZARDRY). Tested in QEMU (virtual machine with WSL) and on real hardware.
> UEFI-only machines (most laptops and computers in general from about 2020 on) are not supported yet. BUT THEY WILL BE IN 0.9!!!! :)

## What you get, or lack there of...

- **A DOS-style command interpreter** with `DIR`, `CD`, `COPY`, `DEL`, `TYPE`, `REN`, `MD`, `RD`, `XCOPY`, `TREE`,
  `ATTRIB`, `FIND`, `SORT`, `MORE`, `PATH`, `PROMPT`, `COLOR` and friends, plus redirection (`>`, `>>`, `<`, `2>`)
  and pipes (`|`). Batch files (`.BAT`) with `IF`, `FOR`, `GOTO`, `CALL`, `%1` and `%VAR%`, and a startup `AUTOEXEC.BAT`.
- **Drive letters.** `C:` is saved on the stick, `Z:` is the RAM system, other disks (FAT, NTFS, ext4) are `D:` and up, read-only.
- **A command line you can edit:** history, arrow keys, Tab completion, F3 to repeat.
- **EDIT**, a blue-screen text editor with menus, find and replace, and Windows line endings kept as they are.
- **DOSSHELL**, a two-panel file manager: copy, move, delete, rename, view (text and hex), run, drives, sorting.
- **Settings:** `JDOS.CFG`, themes (`THEME blue`), `CONFIG`, a time zone, `HELP <command>` for everything.
- **A boot menu** with a safe mode, and an interpreter that restarts itself if it ever stops.

## Try it!

In QEMU:

    qemu-system-x86_64 -drive file=jdos-0.8.0.img,format=raw -net none

On a PC: unpack the image (`xz -d jdos-0.8.0.img.xz`), write it to a USB stick with balenaEtcher (or Rufus in
"DD Image" mode), turn on legacy/CSM boot and turn Secure Boot off in the firmware settings, and boot from the stick.
Writing the image **erases the stick**.

Always type `SHUTDOWN` before unplugging the stick, so your files on `C:` are saved.

## A quick tour

    HELP                  the list of commands (HELP DIR or DIR /? for details)
    DIR /W                a wide listing          TREE /F       every folder and file
    EDIT NOTES.TXT        edit a file             DOSSHELL      the file manager
    DRIVES /R             look for newly plugged-in disks
    THEME blue            change the look         CONFIG THEME=blue   keep it
    DIR /B | SORT /R      pipes work              TYPE FILE.TXT | MORE

## Building it yourself

You need an Ubuntu (or WSL) machine with:

    sudo apt install build-essential cpio fdisk e2fsprogs extlinux syslinux-common xz-utils qemu-system-x86

plus a Linux kernel built from `kernel.config` (static drivers for the storage, USB and network cards you want),
a static BusyBox installed into the root folder, and the files in `rootfs/` and `src/`. Then:

    ./build.sh --new        make a fresh image
    ./build.sh              update the image after changing something (keeps the files on C:)
    ./build.sh --release    make a clean release in dist/
    ./build.sh --run        boot it in QEMU

See the top of `build.sh` for where it looks for things.

## Known limits (crap for nerds)

- Legacy BIOS boot only (no UEFI yet, thats next!). No networking or Wi-Fi yet, Also next!
- Other disks (D: and up) are read-only. BitLocker drives cannot be read :(
- EDIT has no undo yet. Typing is plain ASCII for now
- Names you type are made lowercase, so files with capital letters on a case-sensitive disk cannot be reached.

## Credits and licence

Designed and forked by Jackson Hesting. J-DOS runs on the Linux kernel and BusyBox, which are free software under
the GNU GPL; their sources and build settings are listed in `SOURCES.txt`. The licence for J-DOS's own files is MIT right now
