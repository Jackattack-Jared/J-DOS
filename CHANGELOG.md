# Changelog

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
