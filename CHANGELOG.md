# Changelog

## 1.0.0 - "Apps"

### Added
- **`C:\APPS`**, a folder for apps, and the `APPS` command that lists them. EDIT and DOSSHELL live there now.
- **SHEET**, a spreadsheet: 24 functions, copy and paste, fill down, undo and redo, find, inserting and deleting
  rows and columns. It opens and saves `.CSV` files.
- **CHESS** against the computer (easy, medium, hard) or a friend on the same keyboard, with hints and saved games.
- **SOL**, Klondike solitaire: deal one or three, undo, hints, numbered deals and saved scores.
- **`UNLOCK` and `LOCK`**: change files on `D:` and the other drives. Drives start locked. UNLOCK checks the drive first
  and refuses if Windows is only asleep. Windows' own folders and boot partitions stay protected.
- DOSSHELL opens `.CSV` files in SHEET.

### Fixed
- USB keyboards work, so J-DOS runs on desktop PCs.
- Drives behind Intel's VMD storage controller (many laptops from 2020 on) are found.
- `DIR` took minutes on drives with very big files, like a Windows drive.
- `REN` could move a file to another folder, or replace an existing file.

### Changed
- `COPY` and `XCOPY` ask before they replace files on an unlocked drive.

## 0.9.0 - "Boot Anywhere"

### Added
- **UEFI boot.** The same image starts in UEFI and legacy BIOS mode and uses the same `C:` drive in both.
- **A new boot menu** that is part of J-DOS itself, so it looks the same on every machine:
  standard, safe mode, RAM-only, and the manual.
- **An operations manual**, option 4 on the boot menu.
- **Real power-off:** `SHUTDOWN` and `POWEROFF` now turn the computer off (ACPI).
- A sharp, full-resolution screen on UEFI machines.

### Fixed
- The "couldn't look up blockdev" messages at startup on real hardware.
- `HELP` now stops at each full screen instead of scrolling away.

### Changed
- The image now has two partitions: a small boot partition and the `C:` drive.
- `build.sh` builds from `rootfs/` and `src/` next to it.

### Upgrading from 0.8
- The disk layout changed, so the stick has to be written again, which **erases its `C:` drive**.
  Copy your files somewhere else first.

### Known limits
- Secure Boot must be off. No networking or Wi-Fi yet. Other disks are read-only. No undo in EDIT.

## 0.8.0 - "Identity"

The big one: J-DOS stops being a demo and becomes a small operating system.

### Added
- **Drive letters.** `C:` is a saved folder on the JDOS disk (RAM-only if no disk is found), `Z:` is the RAM
  system, `D:` and up are other disks read-only (FAT, NTFS, ext4). `DRIVES /R` finds disks plugged in later.
- **A better command interpreter.** Redirection (`>`, `>>`, `<`, `2>`, `2>&1`), pipes, batch files with `IF`, `FOR`,
  `GOTO`, `CALL`, `SHIFT`, `PAUSE`, `%1` and `%VAR%`, and `AUTOEXEC.BAT`.
- **The toolbox:** `MORE`, `FIND`, `SORT`, `TREE`, `XCOPY`, `ATTRIB`, `PATH`, `PROMPT`, `COLOR`, `CHKDSK`, `HISTORY`.
- **Line editing:** history, arrow keys, Tab completion, F3, Esc (`jdosread`).
- **Settings and identity:** `JDOS.CFG`, `CONFIG`, five themes, a time zone setting, `HELP <command>` and `<command> /?`,
  `ABOUT`, a tip of the day, a boot menu with safe mode and RAM-only mode.
- **EDIT**, a blue-screen text editor (`jdosedit`), and **DOSSHELL**, a two-panel file manager (`jdosshell`).
- **Kernel:** storage, USB, FAT, NTFS (read), ext4 and Ethernet drivers built in.
- **`build.sh`**, one command to build or update the image and make clean releases.
- The interpreter now restarts itself if it ever stops.

### Changed
- `C:` is no longer a throwaway RAM disk when booting from the image: files you save stay on the stick.
- The version, boot sequence and prompt were redone to look like the real thing.

### Known limits
- Legacy BIOS only. No networking or Wi-Fi yet. Other disks are read-only. No undo in EDIT.

## 0.1.0 (beta)

First public beta: a custom kernel, a static BusyBox and a boot image that reaches a shell in QEMU and on a PC.
