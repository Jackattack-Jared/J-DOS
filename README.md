# J-DOS

A small, hand-built Linux distribution with the look and feel of MS-DOS: a `C:\>` prompt, drive letters,
batch files, a blue-screen editor and a two-panel file manager, running on a custom kernel and a static BusyBox.

> **Version 1.0.0.** One image boots 64-bit PCs in both UEFI and legacy BIOS mode.
> Tested in QEMU and on real PCs: HP ProBook 640, HP 260 G2 mini PC, Dell XPS 17 9710, and a few more.

## What you get

- **A DOS-style command interpreter** with `DIR`, `CD`, `COPY`, `DEL`, `TYPE`, `REN`, `MD`, `RD`, `XCOPY`, `TREE`,
  `ATTRIB`, `FIND`, `SORT`, `MORE`, `PATH`, `PROMPT`, `COLOR` and friends, plus redirection (`>`, `>>`, `<`, `2>`)
  and pipes (`|`). Batch files (`.BAT`) with `IF`, `FOR`, `GOTO`, `CALL`, `%1` and `%VAR%`, and a startup `AUTOEXEC.BAT`.
- **Drive letters.** `C:` is saved on the stick, `Z:` is the RAM system, other disks (FAT, NTFS, ext4)
  are `D:` and up. They are locked until you type `UNLOCK D:`, which first checks that it is safe.
- **A command line you can edit:** history, arrow keys, Tab completion, F3 to repeat.
- **EDIT**, a blue-screen text editor with menus, find and replace, and Windows line endings kept as they are.
- **DOSSHELL**, a two-panel file manager: copy, move, delete, rename, view (text and hex), run, drives, sorting.
- **SHEET**, a spreadsheet with formulas that opens and saves `.CSV` files.
- **CHESS**, against the computer (three levels) or a friend, and **SOL**, solitaire. All the apps live in `C:\APPS`.
- **Settings:** `JDOS.CFG`, themes (`THEME blue`), `CONFIG`, a time zone, `HELP <command>` for everything.
- **A boot menu** with a safe mode, a RAM-only mode and a short manual, and an interpreter that restarts itself if it ever stops.

## Try it

In QEMU:

    qemu-system-x86_64 -drive file=jdos-1.0.0.img,format=raw -net none

On a PC: unpack the image (`xz -d jdos-1.0.0.img.xz`), write it to a USB stick with balenaEtcher (or Rufus in
"DD Image" mode), turn Secure Boot off in the firmware settings, and boot from the stick.
Writing the image **erases the stick**.

Always type `SHUTDOWN` before unplugging the stick, so your files on `C:` are saved.

## A quick tour

    HELP                  the list of commands (HELP DIR or DIR /? for details)
    DIR /W                a wide listing          TREE /F       every folder and file
    EDIT NOTES.TXT        edit a file             DOSSHELL      the file manager
    APPS                  the list of apps        SHEET, CHESS, SOL   start one
    DRIVES /R             look for newly plugged-in disks
    UNLOCK D:             allow changes on D:     LOCK D:       protect it again
    THEME blue            change the look         CONFIG THEME=blue   keep it
    DIR /B | SORT /R      pipes work              TYPE FILE.TXT | MORE

## Building it yourself

You need an Ubuntu (or WSL) machine with:

    sudo apt install build-essential cpio gdisk dosfstools e2fsprogs extlinux syslinux-common xz-utils qemu-system-x86

plus a Linux kernel built from `kernel.config` (static drivers for the storage, USB and network cards you want),
a static BusyBox installed into the root folder, and the files in `rootfs/` and `src/`. Then:

    ./build.sh --new        make a fresh image
    ./build.sh              update the image after changing something (keeps the files on C:)
    ./build.sh --release    make a clean release in dist/
    ./build.sh --run        boot it in QEMU

See the top of `build.sh` for where it looks for things.

## Known limits

- Secure Boot must be off. No networking or Wi-Fi yet.
- Writing to other disks is new. Keep a copy of anything you cannot lose, and always finish with `LOCK`, `SHUTDOWN`
  or `REBOOT`. J-DOS refuses to change a drive while Windows is only asleep (Fast Startup). BitLocker drives cannot be read.
- SHEET opens `.CSV` files, not Excel's `.XLSX`.
- EDIT has no undo yet. Typing is plain ASCII.
- Names you type are made lowercase, so files with capital letters on a case-sensitive disk cannot be reached.

## Credits and licence

Designed and forked by Jackson Hesting. J-DOS runs on the Linux kernel and BusyBox, which are free software under
the GNU GPL; their sources and build settings are listed in `SOURCES.txt`. J-DOS's own files are
under the MIT licence (see `LICENSE`).
