#!/bin/sh
# JDOS command interpreter (a COMMAND.COM-style shell), with batch file support
# Install as /bin/command and start it from /init:
#     exec setsid cttyhack /bin/command
#
# Written for BusyBox ash: no bash-only features.

JDOS_VERSION="${JDOS_VERSION:-0.2-dev}"
export PATH=/bin:/sbin:/usr/bin:/usr/sbin:/apps
export HOME=/

BAT_DEPTH=0     # how many batch files deep we are (0 = typing at the prompt)
BAT_ECHO=1      # ECHO ON / OFF inside batch files
BAT_GOTO=""     # label requested by GOTO
BAT_EXIT=0      # set by EXIT inside a batch file
BAT_BREAK=0     # set by Ctrl+C
LASTRC=0        # exit code of the last external program (ERRORLEVEL)

# Ctrl+C must never kill the interpreter (it may be the last process running).
# It stops a running batch file instead. A trap (unlike "ignore") is reset in
# child programs, so they can still be interrupted.
trap 'BAT_BREAK=1; echo' INT

# ---------------------------------------------------------------- helpers

uc() { printf '%s' "$1" | tr 'a-z' 'A-Z'; }
lc() { printf '%s' "$1" | tr 'A-Z' 'a-z'; }

# Drives:  C: = /c (the saved disk, or a RAM folder)   D: .. Y: = /mnt/d .. /mnt/y (other disks)
#          Z: = the RAM system (/)

# DOS style path typed by the user -> Linux path.
# Anything without a backslash or drive letter is a Linux path and is only lowercased.
unixpath() {
    local p d r pre
    p=$(printf '%s' "$1" | tr 'A-Z\\' 'a-z/')
    case "$1" in
        *\\*|[A-Za-z]:*) ;;
        *) printf '%s' "$p"; return ;;
    esac
    case "$p" in
        [a-z]:*)
            d=${p%%:*}
            r=${p#?:}
            if ! drive_ok "$d"; then
                printf '/nodrive'
                return
            fi
            pre=$(driveroot "$d")
            [ "$pre" = "/" ] && pre=""
            case "$r" in
                '') p=${pre:-/} ;;
                /*) p=$pre$r ;;
                *) p=$pre/$r ;;
            esac
            ;;
        /*)
            # \dir means the root of the current drive
            case "$PWD" in
                /c|/c/*) pre=/c ;;
                /mnt/[d-y]|/mnt/[d-y]/*) pre=${PWD#/mnt/}; pre=/mnt/${pre%%/*} ;;
                *) pre="" ;;
            esac
            p=$pre$p
            ;;
    esac
    printf '%s' "$p"
}

# absolute Linux path -> DOS style path, e.g. /c/games/doom -> C:\GAMES\DOOM
dospath() {
    local p=$1 d rest
    case "$p" in
        /c|/c/*) d=C; rest=${p#/c} ;;
        /mnt/[d-y]|/mnt/[d-y]/*) d=${p#/mnt/}; d=${d%%/*}; rest=${p#/mnt/$d}; d=$(uc "$d") ;;
        *) d=Z; rest=$p ;;
    esac
    if [ -z "$rest" ] || [ "$rest" = "/" ]; then
        printf '%s:\\' "$d"
    else
        printf '%s:%s' "$d" "$(printf '%s' "$rest" | tr 'a-z/' 'A-Z\\')"
    fi
}

# which drive letter a Linux path lives on
drive_of() {
    local l
    case "$1" in
        /c|/c/*) echo c ;;
        /mnt/[d-y]|/mnt/[d-y]/*) l=${1#/mnt/}; echo "${l%%/*}" ;;
        *) echo z ;;
    esac
}

# is this drive letter available?
drive_ok() {
    case "$1" in
        c|z) return 0 ;;
        [d-y]) grep -q "^$1 " /tmp/drives 2>/dev/null ;;
        *) return 1 ;;
    esac
}

driveroot() {
    case "$1" in
        c) echo /c ;;
        z) echo / ;;
        *) echo "/mnt/$1" ;;
    esac
}

drive_label() {
    local l
    case "$1" in
        c) if [ -f /tmp/jdos-persist ]; then echo JDOS; else echo RAMDISK; fi ;;
        z) echo "JDOS SYSTEM" ;;
        *)
            l=$(sed -n "s/^$1 [^ ]* [^ ]* //p" /tmp/drives 2>/dev/null | head -n 1)
            echo "${l:-NO NAME}"
            ;;
    esac
}

# Expand %1..%9, %VARIABLE% and %% in a line. Result goes into $EXP.
# At the prompt (not in a batch file) %1..%9 and %% are left alone.
expand() {
    local s=$1 out="" c c2 name v
    while [ -n "$s" ]; do
        c=${s%"${s#?}"}
        s=${s#?}
        if [ "$c" != "%" ]; then
            out="$out$c"
            continue
        fi
        c2=${s%"${s#?}"}
        case "$c2" in
            %)
                s=${s#?}
                if [ $BAT_DEPTH -gt 0 ]; then out="$out%"; else out="$out%%"; fi
                ;;
            [0-9])
                s=${s#?}
                if [ $BAT_DEPTH -gt 0 ]; then
                    eval "v=\${P$c2-}"
                    out="$out$v"
                else
                    out="$out%$c2"
                fi
                ;;
            *)
                case "$s" in
                    *%*)
                        name=${s%%\%*}
                        case "$name" in
                            ''|*[!A-Za-z0-9_]*)
                                out="$out%"
                                ;;
                            *)
                                s=${s#*%}
                                name=$(uc "$name")
                                if [ "$name" = "ERRORLEVEL" ]; then
                                    v=$LASTRC
                                else
                                    eval "v=\${$name-}"
                                fi
                                out="$out$v"
                                ;;
                        esac
                        ;;
                    *) out="$out%" ;;
                esac
                ;;
        esac
    done
    EXP=$out
}

# ---------------------------------------------------------------- commands

do_cls() { printf '\033[2J\033[H'; }

do_ver() { printf '\nJDOS Version %s\n\n' "$JDOS_VERSION"; }

do_date() { date '+Current date is %a %m-%d-%Y'; }

do_time() { date '+Current time is %H:%M:%S'; }

help_list() {
    cat <<'EOF'

CLS      Clears the screen            DIR      Lists files and directories
CD       Changes directory            MD / RD  Makes / removes a directory
TYPE     Displays a text file         COPY     Copies files
DEL      Deletes files                REN      Renames a file
DATE     Shows the date               TIME     Shows the time
MEM      Shows memory                 VER      Shows the JDOS version
ECHO     Displays a message           SET      Shows or sets variables
SHUTDOWN Stops the system             HELP     Shows this list
DRIVES   Lists drives (/R rescans)    D:       Switches to drive D:
UNLOCK   Allows changes on D: ...     LOCK     Protects it again
HISTORY  Lists past commands          Up/Down  Recall, F3 repeats, Tab completes
MORE     Shows output by the page     FIND     Searches files for text
SORT     Sorts lines (/R reverses)    TREE     Draws a folder tree (/F files)
XCOPY    Copies folders (/S)          ATTRIB   Shows or sets read-only (+R -R)
PATH     Shows or sets the PATH       PROMPT   Changes the prompt ($P$G)
COLOR    COLOR 1F = white on blue     >  >>  <  |   Redirects and pipes
CONFIG   Shows/changes JDOS.CFG       THEME    classic blue amber green norton
CHKDSK   Shows disk space             ABOUT    About J-DOS
EDIT     Edits a text file            TIP      Shows a tip
DOSSHELL Two-panel file manager       APPS     Lists the apps
SOL      Solitaire                    CHESS    Chess
SHEET    Spreadsheet (.CSV files)

Batch files (.BAT):
CALL     Runs another batch file      GOTO     Jumps to a :label
IF       EXIST / ERRORLEVEL / ==      FOR      FOR %%a IN (*.txt) DO ...
SHIFT    Moves %1..%9 along           PAUSE    Waits for a key
REM      Comment                      EXIT     Ends the batch file

Switches: DIR /W (wide)   DIR /B (bare)
Details:  HELP DIR  or  DIR /?     Topics: HELP KEYS, HELP REDIRECT, HELP BATCH

EOF
}

do_mem() {
    local total=0 free=0 k v u
    while read -r k v u; do
        case "$k" in
            MemTotal:) total=$v ;;
            MemFree:|MemAvailable:) free=$v ;;
        esac
    done < /proc/meminfo
    printf '\n%10d K total memory\n%10d K free\n\n' "$total" "$free"
}

do_cd() {
    if [ $# -eq 0 ]; then
        dospath "$PWD"
        echo
        return
    fi
    cd "$1" 2>/dev/null || echo "Invalid directory"
}

do_dir() {
    local wide=0 bare=0 abs whole=0 files=0 dirs=0 bytes=0 col=0 f name size
    case "$SW" in *w*) wide=1 ;; esac
    case "$SW" in *b*) bare=1 ;; esac

    abs=$PWD
    if [ $# -eq 0 ]; then
        whole=1
        set -- ./*
    elif [ $# -eq 1 ] && [ -d "$1" ]; then
        abs=$(cd "$1" && pwd)
        whole=1
        set -- "$1"/*
    fi

    if [ $bare -eq 0 ]; then
        printf ' Volume in drive %s is %s\n Directory of %s\n\n' "$(uc "$(drive_of "$abs")")" "$(drive_label "$(drive_of "$abs")")" "$(dospath "$abs")"
    fi

    for f in "$@"; do
        [ -e "$f" ] || continue
        name=$(uc "${f##*/}")
        if [ -d "$f" ]; then
            dirs=$((dirs + 1))
            if [ $bare -eq 1 ]; then
                printf '%s\n' "$name"
            elif [ $wide -eq 1 ]; then
                printf '%-16s' "[$name]"
                col=$((col + 1))
            else
                printf '%-14s <DIR>\n' "$name"
            fi
        else
            size=0
            [ -f "$f" ] && size=$(stat -L -c %s "$f" 2>/dev/null || echo 0)
            files=$((files + 1))
            bytes=$((bytes + size))
            if [ $bare -eq 1 ]; then
                printf '%s\n' "$name"
            elif [ $wide -eq 1 ]; then
                printf '%-16s' "$name"
                col=$((col + 1))
            else
                printf '%-14s %10s\n' "$name" "$size"
            fi
        fi
        if [ $wide -eq 1 ] && [ $col -ge 5 ]; then
            printf '\n'
            col=0
        fi
    done
    [ $col -gt 0 ] && printf '\n'

    if [ $((files + dirs)) -eq 0 ] && [ $whole -eq 0 ]; then
        echo "File not found"
        return
    fi
    [ $bare -eq 1 ] && return
    printf '%9d file(s) %12d bytes\n' "$files" "$bytes"
    printf '%9d dir(s)\n' "$dirs"
}

do_type() {
    local f
    if [ $# -eq 0 ]; then
        echo "Required parameter missing"
        return
    fi
    for f in "$@"; do
        if [ -f "$f" ]; then
            cat "$f"
        else
            echo "File not found - $(uc "$f")"
        fi
    done
}

do_copy() {
    local a dest count=0 i=1
    if [ $# -lt 2 ]; then
        echo "Required parameter missing"
        return
    fi
    for a in "$@"; do dest=$a; done
    for a in "$@"; do
        [ $i -eq $# ] && break
        i=$((i + 1))
        if [ -f "$a" ]; then
            may_replace "$a" "$dest" || continue
            if cp "$a" "$dest" 2>/dev/null; then
                count=$((count + 1))
            else
                no_write "$dest"
            fi
        else
            echo "File not found - $(uc "$a")"
        fi
    done
    printf '%9d file(s) copied\n' "$count"
}

do_del() {
    local f ans
    if [ $# -eq 0 ]; then
        echo "Required parameter missing"
        return
    fi
    if [ $# -gt 1 ]; then
        printf 'Are you sure (Y/N)? '
        read -r ans
        case "$ans" in y|Y) ;; *) return ;; esac
    fi
    for f in "$@"; do
        if [ -f "$f" ]; then
            rm -f "$f" 2>/dev/null || { echo "Access denied - $(uc "$f")"; no_write "$f"; }
        elif [ -d "$f" ]; then
            [ $# -eq 1 ] && echo "Access denied"
        else
            echo "File not found - $(uc "$f")"
        fi
    done
}

do_ren() {
    if [ $# -ne 2 ]; then
        echo "Required parameter missing"
        return
    fi
    # REN D:\\A.TXT B.TXT leaves the file where it is
    case "$2" in
        */*) ;;
        *) case "$1" in */*) set -- "$1" "${1%/*}/$2" ;; esac ;;
    esac
    if [ -e "$1" ] && [ ! -e "$2" ]; then
        mv "$1" "$2" 2>/dev/null || no_write "$1"
    else
        echo "Duplicate file name or file not found"
    fi
}

do_md() {
    if [ $# -eq 0 ]; then
        echo "Required parameter missing"
        return
    fi
    mkdir "$@" 2>/dev/null || { echo "Unable to create directory"; [ -e "$1" ] || no_write "$1"; }
}

do_rd() {
    if [ $# -eq 0 ]; then
        echo "Required parameter missing"
        return
    fi
    rmdir "$@" 2>/dev/null || echo "Invalid path, not directory, or directory not empty"
}

do_echo() {
    if [ $# -eq 0 ]; then
        echo "ECHO is on"
        return
    fi
    case "$*" in
        [Oo][Ff][Ff]) [ $BAT_DEPTH -gt 0 ] && BAT_ECHO=0; return ;;
        [Oo][Nn]) BAT_ECHO=1; return ;;
    esac
    printf '%s\n' "$*"
}

do_set() {
    local line n v
    if [ $# -eq 0 ]; then
        env
        return
    fi
    line="$*"
    case "$line" in
        *=*)
            n=$(uc "${line%%=*}")
            v=${line#*=}
            # validate the name first: a bad name in "export" could kill the shell
            case "$n" in
                ''|[0-9]*|*[!A-Z0-9_]*) echo "Syntax error"; return ;;
            esac
            export "$n=$v"
            ;;
        *) echo "Syntax error" ;;
    esac
}

do_shutdown() {
    unmount_all
    printf '\nIt is now safe to turn off your computer.\n'
    poweroff -f
}

do_reboot() {
    unmount_all
    reboot -f
}

# D:  switches to drive D: (each drive remembers its own current directory)
do_drive() {
    local l=$1 cur target
    if ! drive_ok "$l"; then
        echo "Invalid drive specification"
        return
    fi
    cur=$(drive_of "$PWD")
    eval "CWD_$cur=\$PWD"
    eval "target=\${CWD_$l:-}"
    if [ -z "$target" ] || [ ! -d "$target" ]; then
        target=$(driveroot "$l")
    fi
    cd "$target" 2>/dev/null || echo "Drive not ready"
}

# DRIVES shows the drive table, DRIVES /R looks for new disks (for example a USB stick)
do_drives() {
    local l dev type label t
    case "$SW" in *r*) /bin/drivescan ;; esac
    if [ -f /tmp/jdos-persist ]; then t=disk; else t=ram; fi
    printf '\n Drive  Type             Label\n'
    printf '  C:    %-7s %-8s %s\n' "$t" "" "$(drive_label c)"
    printf '  Z:    %-7s %-8s %s\n' ram "" "$(drive_label z)"
    if [ -f /tmp/drives ]; then
        while read -r l dev type label; do
            [ -n "$l" ] || continue
            if is_unlocked "$l"; then t=UNLOCKED; else t=locked; fi
            printf '  %s:    %-7s %-8s %s\n' "$(uc "$l")" "$type" "$t" "$label"
        done < /tmp/drives
    fi
    printf '\n Current drive is %s:\n\n' "$(uc "$(drive_of "$PWD")")"
}

# ---- writing to D: and up. Drives start locked (mounted read-only). UNLOCK D: checks the drive, asks, and
# mounts it so files can be changed; LOCK D:, SHUTDOWN and REBOOT close it properly again.

MOUNTS=${JDOS_MOUNTS:-/proc/mounts}

is_unlocked() { # is_unlocked d
    local dev dir type opts rest state=1
    while read -r dev dir type opts rest; do
        [ "$dir" = "/mnt/$1" ] || continue
        case "$opts" in rw|rw,*) state=0 ;; *) state=1 ;; esac
    done < "$MOUNTS"
    return $state
}

any_unlocked() { grep -q '^[^ ]* /mnt/[d-y] [^ ]* rw' "$MOUNTS" 2>/dev/null; }

is_usb() { case "$(readlink -f "/sys/class/block/${1##*/}" 2>/dev/null)" in */usb*) return 0 ;; esac; return 1; }

mount_locked() { # letter device type
    case "$3" in
        ntfs3) mount -t ntfs3 -o ro,nocase "$2" "/mnt/$1" 2>/dev/null ;;
        *) mount -t "$3" -o ro "$2" "/mnt/$1" 2>/dev/null ;;
    esac
}

# take a drive off completely, together with the protected folders on it
unmount_drive() {
    local dev dir rest
    sync
    while read -r dev dir rest; do
        case "$dir" in "/mnt/$1/"*) umount "$(printf '%s' "$dir" | sed 's/\\040/ /g')" 2>/dev/null ;; esac
    done < "$MOUNTS"
    umount "/mnt/$1" 2>/dev/null
}

# system folders on the drive get a read-only lid of their own; fails if any lid does not hold
protect_drive() { # letter type
    local f n linux=0
    [ -d "/mnt/$1/etc" ] && [ -d "/mnt/$1/usr" ] && linux=1
    for f in "/mnt/$1"/*; do
        [ -e "$f" ] || continue
        [ -L "$f" ] && continue
        n=$(lc "${f##*/}")
        case "$2:$n" in
            ext4:bin|ext4:boot|ext4:etc|ext4:lib|ext4:lib32|ext4:lib64|ext4:opt|ext4:root|ext4:sbin|ext4:usr|ext4:var)
                [ $linux -eq 1 ] || continue ;;
            ext4:*) continue ;;
            *:windows|*:'program files'|*:'program files (x86)'|*:programdata|*:boot|*:recovery) ;;
            *:'system volume information'|*:bootmgr|*:bootnxt|*:bootsect.bak) ;;
            *:pagefile.sys|*:hiberfil.sys|*:swapfile.sys) ;;
            *) continue ;;
        esac
        mount -o bind "$f" "$f" 2>/dev/null && mount -o remount,bind,ro "$f" "$f" 2>/dev/null || return 1
        # do not trust it, try it - also under the small-letter name that J-DOS uses
        for n in "$f" "/mnt/$1/$n"; do
            if [ -d "$n" ]; then
                if ( : > "$n/jdos-lid.tmp" ) 2>/dev/null; then
                    rm -f "$n/jdos-lid.tmp"
                    return 1
                fi
            elif [ -f "$n" ]; then
                if ( : >> "$n" ) 2>/dev/null; then return 1; fi
            fi
        done
    done
    return 0
}

# D: or d or D:\\ -> d
drive_arg() {
    local a
    a=$(lc "$1")
    a=${a%\\}
    a=${a%/}
    a=${a%:}
    case "$a" in [a-z]) echo "$a" ;; esac
}

# UNLOCK D:      lets J-DOS change files on D: until it is locked or the computer restarts
# UNLOCK D: /C   only checks if that would be safe
do_unlock() {
    local l="" U a dev type label rc ans check=0 x xdev xtype xl
    for a in "$@"; do
        case "$a" in
            /[Cc]) check=1 ;;
            *) l=$(drive_arg "$a") ;;
        esac
    done
    if [ -z "$l" ]; then
        echo "Which drive? For example:  UNLOCK D:      (DRIVES lists them)"
        return
    fi
    U=$(uc "$l")
    case "$l" in
        c) echo "C: is always unlocked."; return ;;
        z) echo "Z: is the J-DOS system. It is in memory, so changes there are gone after a restart."; return ;;
    esac
    x=$(sed -n "s/^$l \\([^ ]*\\) \\([^ ]*\\).*/\\1 \\2/p" /tmp/drives 2>/dev/null | head -n 1)
    dev=${x%% *}
    type=${x##* }
    label=$(drive_label "$l")
    if [ -z "$dev" ] || [ ! -e "$dev" ]; then
        echo "There is no drive $U:"
        return
    fi
    if is_unlocked "$l" && [ $check -eq 0 ]; then
        echo "$U: is already unlocked. LOCK $U: protects it again."
        return
    fi
    case "$type" in
        vfat|ntfs3)
            for x in "/mnt/$l"/*; do
                case "$(lc "${x##*/}")" in
                    efi|bootmgr) a=boot ;;
                    windows|users) a=windows; break ;;
                esac
            done
            if [ "$a" = boot ]; then
                echo "$U: is a boot partition. Changing it could stop a computer from starting, so it stays locked."
                return
            fi
            ;;
    esac

    echo "Checking $U: ..."
    if is_unlocked "$l"; then
        echo "$U: is unlocked right now, so it cannot be checked. LOCK $U: first."
        return
    fi
    /bin/drivecheck "$dev" "/mnt/$l"
    rc=$?
    case $rc in
        0) ;;
        10)
            printf '\n%s: stays locked, because changing it now could destroy files. In Windows, open the\nCommand Prompt and type:   shutdown /s /t 0\nThat really shuts Windows down. Then start J-DOS again.\n' "$U"
            return ;;
        11)
            printf '\n%s: stays locked. In Windows, open the Command Prompt as administrator and type\nchkdsk X: /f   with the letter Windows gives this drive. Then shut Windows down with\nshutdown /s /t 0   and start J-DOS again.\n' "$U"
            return ;;
        *)
            printf '\n%s: stays locked, because J-DOS cannot tell if it is safe to change.\n' "$U"
            return ;;
    esac
    # a sleeping Windows also remembers the other disks inside the computer
    if ! is_usb "$dev"; then
        while read -r xl xdev xtype x; do
            [ "$xtype" = ntfs3 ] && [ "$xl" != "$l" ] && ! is_unlocked "$xl" || continue
            /bin/drivecheck "$xdev" "/mnt/$xl" > /dev/null 2>&1
            if [ $? -eq 10 ]; then
                printf '\nWindows on %s: is only asleep, and may still be using %s: too, so it stays locked.\nIn Windows, type   shutdown /s /t 0   in the Command Prompt, then start J-DOS again.\n' "$(uc "$xl")" "$U"
                return
            fi
        done < /tmp/drives
    fi
    if [ $check -eq 1 ]; then
        echo "$U: is safe to unlock."
        return
    fi
    if [ ! -t 0 ] || [ $BAT_DEPTH -gt 0 ]; then
        echo "UNLOCK only works when you type it yourself."
        return
    fi
    printf '\n%s: is %s (%s, %s).\n' "$U" "$label" "$type" "${dev##*/}"
    printf 'Unlocking lets J-DOS change, replace and delete files on it. There is no undelete, so\nkeep a copy of anything you cannot lose. Windows and program folders stay protected.\n'
    printf 'Type YES to unlock %s: until you restart: ' "$U"
    read -r ans
    case "$ans" in [Yy][Ee][Ss]) ;; *) echo "$U: is still locked."; return ;; esac

    case "$PWD" in "/mnt/$l"|"/mnt/$l"/*) x=$PWD; cd / ;; *) x="" ;; esac
    if ! unmount_drive "$l"; then
        [ -n "$x" ] && cd "$x"
        echo "$U: is in use, so it stays locked."
        return
    fi
    rc=1
    case "$type" in
        ntfs3)
            mount -t ntfs3 -o rw,nocase,windows_names "$dev" "/mnt/$l" 2>/dev/null && rc=0 ;;
        vfat) mount -t vfat -o rw,flush "$dev" "/mnt/$l" 2>/dev/null && rc=0 ;;
        *) mount -t "$type" -o rw "$dev" "/mnt/$l" 2>/dev/null && rc=0 ;;
    esac
    if [ $rc -eq 0 ] && is_unlocked "$l" && protect_drive "$l" "$type"; then
        printf '%s: is unlocked. LOCK %s: protects it again.\nAlways use LOCK, SHUTDOWN or REBOOT before you pull it out or turn the computer off.\n' "$U" "$U"
    else
        unmount_drive "$l"
        if mount_locked "$l" "$dev" "$type"; then
            echo "$U: could not be unlocked safely, so it is locked again. Nothing on it was changed by you."
        else
            echo "$U: could not be opened again. Restart J-DOS before you use it."
        fi
    fi
    [ -n "$x" ] && cd "$x" 2>/dev/null
    return 0
}

do_lock() {
    local l U x dev type back=""
    l=$(drive_arg "${1:-}")
    case "$l" in
        '') echo "Which drive? For example:  LOCK D:"; return ;;
        c|z) echo "$(uc "$l"): cannot be locked."; return ;;
    esac
    U=$(uc "$l")
    if ! is_unlocked "$l"; then
        if drive_ok "$l"; then echo "$U: is already locked."; else echo "There is no drive $U:"; fi
        return
    fi
    x=$(sed -n "s/^$l \\([^ ]*\\) \\([^ ]*\\).*/\\1 \\2/p" /tmp/drives 2>/dev/null | head -n 1)
    dev=${x%% *}
    type=${x##* }
    case "$PWD" in "/mnt/$l"|"/mnt/$l"/*) back=$PWD; cd / ;; esac
    if unmount_drive "$l" && mount_locked "$l" "$dev" "$type"; then
        echo "Everything is saved. $U: is locked, and safe to pull out if it is a USB drive."
    elif mount -o remount,ro "/mnt/$l" 2>/dev/null; then
        echo "Everything is saved. $U: is locked."
    else
        echo "$U: could not be locked. Use SHUTDOWN before you pull it out."
    fi
    [ -n "$back" ] && cd "$back" 2>/dev/null
    return 0
}

# say why a file could not be written
no_write() {
    local p=$1 l
    case "$p" in /*) ;; *) p=$PWD/$p ;; esac
    l=$(drive_of "$p")
    case "$l" in
        [d-y])
            if ! is_unlocked "$l"; then
                echo "Drive $(uc "$l"): is locked. Type  UNLOCK $(uc "$l"):  to be able to change it."
                return
            fi
            echo "Write failure - that is a protected system folder, or the drive is full"
            return ;;
    esac
    echo "Write failure - the drive may be full, or that folder cannot be changed"
}

# may_replace FILE DEST: on D: and up, ask before a copy lands on top of an existing file
may_replace() {
    local t=$2 full ans
    [ -d "$t" ] && t=${t%/}/${1##*/}
    [ -f "$t" ] && [ -t 0 ] && [ $BAT_DEPTH -eq 0 ] || return 0
    case "$t" in /*) full=$t ;; *) full=$PWD/$t ;; esac
    case "$full" in /mnt/[d-y]/*) ;; *) return 0 ;; esac
    is_unlocked "$(drive_of "$full")" || return 0
    printf 'Replace %s (Y/N)? ' "$(dospath "$full")"
    read -r ans
    case "$ans" in [Yy]*) return 0 ;; esac
    return 1
}

# HISTORY lists the commands you have typed (Up/Down arrows and F3 recall them)
do_history() {
    local i=0 l
    if [ ! -f /c/jdos.his ]; then
        echo "No history yet"
        return
    fi
    while read -r l; do
        i=$((i + 1))
        printf '%4d  %s\n' "$i" "$l"
    done < /c/jdos.his
}

# keep the saved disk up to date so pulling the stick loses as little as possible
autosync() {
    if [ -f /tmp/jdos-persist ] || any_unlocked; then sync; fi
}

unmount_all() {
    local l
    cd /
    sync
    for l in d e f g h i j k l m n o p q r s t u v w x y; do
        is_unlocked "$l" || continue
        unmount_drive "$l" || mount -o remount,ro "/mnt/$l" 2>/dev/null
    done
    umount /c/dos 2>/dev/null
    umount /c/apps 2>/dev/null
    umount /c 2>/dev/null
    mount -o remount,ro /mnt/boot 2>/dev/null
    umount /mnt/boot 2>/dev/null
    sync
}

# anything we don't know: run it if it is a real program, otherwise the classic error
run_external() {
    case "$(command -v "$cmd" 2>/dev/null)" in
        /*|./*) "$cmd" "$@"; LASTRC=$? ;;
        *) echo "Bad command or file name" ;;
    esac
}

# ---------------------------------------------------------------- batch files

# find NAME or NAME.BAT in the current directory, then in every directory of PATH
# result goes into $BATFILE
find_batch() {
    local name=$1 d oldifs
    case "$name" in *.bat) ;; *) name="$name.bat" ;; esac
    case "$name" in
        */*)
            [ -f "$name" ] && { BATFILE=$name; return 0; }
            return 1
            ;;
    esac
    [ -f "./$name" ] && { BATFILE=./$name; return 0; }
    oldifs=$IFS
    IFS=:
    for d in $PATH; do
        if [ -n "$d" ] && [ -f "$d/$name" ]; then
            IFS=$oldifs
            BATFILE=$d/$name
            return 0
        fi
    done
    IFS=$oldifs
    return 1
}

do_goto() {
    local label
    if [ $BAT_DEPTH -eq 0 ]; then
        echo "Bad command or file name"
        return
    fi
    [ $# -ge 1 ] || { echo "Required parameter missing"; return; }
    label=${1#:}
    BAT_GOTO=$label
}

do_shift() {
    local i=1 j
    while [ $i -lt 9 ]; do
        j=$((i + 1))
        eval "P$i=\${P$j-}"
        i=$j
    done
    P9=""
}

do_pause() {
    local old dummy
    printf 'Press any key to continue . . . '
    if [ -t 0 ]; then
        old=$(stty -g 2>/dev/null)
        stty -icanon -echo 2>/dev/null
        dd bs=1 count=1 >/dev/null 2>&1
        if [ -n "$old" ]; then stty "$old" 2>/dev/null; else stty sane 2>/dev/null; fi
    else
        read -r dummy
    fi
    echo
}

do_call() {
    local f
    [ $# -ge 1 ] || { echo "Required parameter missing"; return; }
    f=$(unixpath "$1")
    shift
    if find_batch "$f"; then
        run_batch "$BATFILE" "$@"
    else
        echo "Bad command or file name"
    fi
}

# IF [NOT] EXIST file command
# IF [NOT] ERRORLEVEL n command
# IF [NOT] string1==string2 command
do_if() {
    local neg=0 ok=0 f a b n
    [ $# -ge 2 ] || { echo "Syntax error"; return; }
    case "$1" in [Nn][Oo][Tt]) neg=1; shift ;; esac
    [ $# -ge 2 ] || { echo "Syntax error"; return; }
    case "$1" in
        [Ee][Xx][Ii][Ss][Tt])
            f=$(unixpath "$2")
            shift 2
            [ -e "$f" ] && ok=1
            ;;
        [Ee][Rr][Rr][Oo][Rr][Ll][Ee][Vv][Ee][Ll])
            n=$2
            shift 2
            case "$n" in ''|*[!0-9]*) echo "Syntax error"; return ;; esac
            [ "$LASTRC" -ge "$n" ] && ok=1
            ;;
        *==*)
            a=${1%%==*}
            b=${1#*==}
            shift
            [ "$a" = "$b" ] && ok=1
            ;;
        *)
            echo "Syntax error"
            return
            ;;
    esac
    if [ $neg -eq 1 ]; then
        if [ $ok -eq 1 ]; then ok=0; else ok=1; fi
    fi
    if [ $ok -eq 1 ] && [ $# -gt 0 ]; then
        process_line "$*"
    fi
}

# FOR %a IN (item item *.txt) DO command %a      (in a batch file: %%a)
do_for() {
    local line var items body it esc conv
    line="$*"
    case "$1" in
        %[A-Za-z]) var=${1#%} ;;
        *) echo "Syntax error"; return ;;
    esac
    case "$(lc "${2:-}")" in in) ;; *) echo "Syntax error"; return ;; esac
    case "$line" in *\(*\)*) ;; *) echo "Syntax error"; return ;; esac
    items=${line#*\(}
    items=${items%%\)*}
    body=${line#*\)}
    body=${body#"${body%%[![:space:]]*}"}
    case "$(lc "${body%% *}")" in
        do) body=${body#* } ;;
        *) echo "Syntax error"; return ;;
    esac
    items=$(lc "$items")
    conv=""
    set -f
    for it in $items; do conv="$conv $(unixpath "$it")"; done
    set +f
    for it in $conv; do
        case "$it" in
            *[*?]*) [ -e "$it" ] || continue ;;
        esac
        esc=$(printf '%s' "$it" | sed 's/[\\&|]/\\&/g')
        process_line "$(printf '%s' "$body" | sed "s|%$var|$esc|g")"
    done
}

# one line of a batch file: trim, @ prefix, skip labels, expand, echo, run
batch_line() {
    local raw=$1 quiet=0
    raw=${raw#"${raw%%[![:space:]]*}"}
    case "$raw" in
        @*)
            quiet=1
            raw=${raw#@}
            raw=${raw#"${raw%%[![:space:]]*}"}
            ;;
    esac
    [ -z "$raw" ] && return
    case "$raw" in :*) return ;; esac      # :label and :: comments
    expand "$raw"
    if [ $BAT_ECHO -eq 1 ] && [ $quiet -eq 0 ]; then
        printf '%s>%s\n' "$(dospath "$PWD")" "$EXP"
    fi
    process_line "$EXP"
}

# run_batch file [args...]
run_batch() {
    local file=$1 total ln=1 raw label hit i a
    shift
    if [ $BAT_DEPTH -ge 16 ]; then
        echo "Batch files nested too deeply"
        return
    fi
    BAT_DEPTH=$((BAT_DEPTH + 1))
    BAT_EXIT=0

    # save the caller's %0..%9, then set ours
    i=0
    while [ $i -le 9 ]; do
        eval "SV${BAT_DEPTH}_$i=\${P$i-}"
        i=$((i + 1))
    done
    i=1
    while [ $i -le 9 ]; do eval "P$i="; i=$((i + 1)); done
    P0=${file#./}
    i=1
    for a in "$@"; do
        [ $i -le 9 ] || break
        eval "P$i=\$a"
        i=$((i + 1))
    done

    total=$(sed -n '$=' "$file" 2>/dev/null)
    total=${total:-0}

    while [ $ln -le $total ]; do
        [ "$BAT_BREAK" = 1 ] && break
        raw=$(sed -n "${ln}p" "$file" | tr -d '\r')
        ln=$((ln + 1))
        BAT_GOTO=""
        batch_line "$raw"
        [ $BAT_EXIT -eq 1 ] && break

        if [ -n "$BAT_GOTO" ]; then
            label=$BAT_GOTO
            BAT_GOTO=""
            case "$label" in
                [Ee][Oo][Ff])
                    ln=$((total + 1))
                    ;;
                ''|*[!A-Za-z0-9_-]*)
                    echo "Label not found"
                    break
                    ;;
                *)
                    hit=$(tr -d '\r' < "$file" | grep -n -i -E "^[[:space:]]*:$label[[:space:]]*\$" | head -n 1)
                    if [ -n "$hit" ]; then
                        ln=$(( ${hit%%:*} + 1 ))
                    else
                        echo "Label not found"
                        break
                    fi
                    ;;
            esac
        fi
    done

    # restore the caller's %0..%9
    i=0
    while [ $i -le 9 ]; do
        eval "P$i=\$SV${BAT_DEPTH}_$i"
        i=$((i + 1))
    done
    BAT_EXIT=0
    if [ $BAT_DEPTH -eq 1 ]; then
        BAT_ECHO=1
        if [ "$BAT_BREAK" = 1 ]; then
            echo "Terminate batch job"
            BAT_BREAK=0
        fi
    fi
    BAT_DEPTH=$((BAT_DEPTH - 1))
}

# ---------------------------------------------------------------- one command line

NL='
'
ESC_CHAR=$(printf '\033')
US=$(printf '\037')
PROMPT_FMT='$P$G'

# put markers around the operators  >  >>  <  |  2>  (but not inside "quotes")
scan_ops() {
    local s=$1 out="" c nx tok quote=0
    while [ -n "$s" ]; do
        c=${s%"${s#?}"}
        s=${s#?}
        if [ "$c" = '"' ]; then
            quote=$((1 - quote))
            out="$out$c"
            continue
        fi
        if [ $quote -eq 1 ]; then
            out="$out$c"
            continue
        fi
        case "$c" in
            '>')
                tok=O
                nx=${s%"${s#?}"}
                if [ "$nx" = ">" ]; then
                    s=${s#?}
                    tok=A
                fi
                case "$out" in
                    2) out=""; tok=E ;;
                    *" 2") out=${out% 2}; tok=E ;;
                esac
                out="$out ${US}${tok}${US} "
                ;;
            '<') out="$out ${US}I${US} " ;;
            '|') out="$out ${US}P${US} " ;;
            *) out="$out$c" ;;
        esac
    done
    OPS=$out
}

# NUL and CON, like DOS
redir_path() {
    local p
    case "$(lc "$1")" in
        nul) echo /dev/null ;;
        con) if ( : > /dev/tty ) 2>/dev/null; then echo /dev/tty; else echo /dev/console; fi ;;
        *)
            p=$(unixpath "$1")
            # an unknown drive must not turn into a real file name
            [ "$p" = "/nodrive" ] && p=/nodrive/x
            printf '%s' "$p"
            ;;
    esac
}

# one command with its redirections:   cmd < in > out >> out 2> err 2>&1
run_stage() {
    local w want="" cmdline="" inf="" outf="" mode="" errt="" redir="" errf=""
    set -f
    for w in $1; do
        case "$want" in
            in) inf=$w; want=""; continue ;;
            out) outf=$w; want=""; continue ;;
            err) errt=$w; want=""; continue ;;
        esac
        case "$w" in
            "${US}I${US}") want=in ;;
            "${US}O${US}") want=out; mode=trunc ;;
            "${US}A${US}") want=out; mode=append ;;
            "${US}E${US}") want=err ;;
            *) cmdline="$cmdline $w" ;;
        esac
    done
    set +f
    if [ -n "$want" ]; then
        echo "Syntax error"
        return
    fi
    if [ -z "$inf$outf$errt" ]; then
        run_simple "$cmdline"
        return
    fi
    if [ -n "$inf" ]; then
        inf=$(redir_path "$inf")
        if [ ! -f "$inf" ] && [ "$inf" != /dev/null ]; then
            echo "File not found - $(uc "$inf")"
            return
        fi
        redir="$redir <\"\$inf\""
    fi
    if [ -n "$outf" ]; then
        outf=$(redir_path "$outf")
        if [ "$mode" = append ]; then
            ( : >> "$outf" ) 2>/dev/null || { echo "Access denied"; no_write "$outf"; return; }
            redir="$redir >>\"\$outf\""
        else
            ( : > "$outf" ) 2>/dev/null || { echo "Access denied"; no_write "$outf"; return; }
            redir="$redir >\"\$outf\""
        fi
    fi
    if [ -n "$errt" ]; then
        case "$errt" in
            '&1') redir="$redir 2>&1" ;;
            *)
                errf=$(redir_path "$errt")
                ( : > "$errf" ) 2>/dev/null || { echo "Access denied - $(uc "$errf")"; return; }
                redir="$redir 2>\"\$errf\""
                ;;
        esac
    fi
    # the redirections only ever mention variables, never user text
    eval "run_simple \"\$cmdline\" $redir"
}

# split at the first pipe: left | (the rest)
run_ops() {
    local ops=$1 left right
    case "$ops" in
        *"${US}P${US}"*)
            left=${ops%%"${US}P${US}"*}
            right=${ops#*"${US}P${US}"}
            ( run_stage "$left" ) | ( run_ops "$right" )
            ;;
        *) run_stage "$ops" ;;
    esac
}

# a command line, possibly with redirections and pipes
process_line() {
    local line=$1
    line=${line#"${line%%[![:space:]]*}"}
    case "$line" in
        *'>'*|*'<'*|*'|'*) ;;
        *) run_simple "$line"; return ;;
    esac
    # IF and FOR pass their inner command back here, which looks for the operators then.
    # REM never redirects.
    case "$line" in
        [Ii][Ff]\ *|[Ff][Oo][Rr]\ *|[Rr][Ee][Mm]|[Rr][Ee][Mm]\ *) run_simple "$line"; return ;;
    esac
    scan_ops "$line"
    run_ops "$OPS"
}

# ---------------------------------------------------------------- the DOS toolbox

# MORE shows output one screen at a time (a file, or whatever is piped in)
do_more() {
    local sz rows
    if [ ! -t 1 ] || ! ( : < /dev/tty ) 2>/dev/null; then
        if [ $# -gt 0 ]; then cat "$@"; else cat; fi
        return
    fi
    sz=$(stty size < /dev/tty 2>/dev/null)
    rows=${sz%% *}
    case "$rows" in ''|*[!0-9]*) rows=24 ;; esac
    [ "$rows" -lt 5 ] && rows=24
    if [ $# -gt 0 ]; then
        cat "$@" | more_pages "$rows"
    else
        more_pages "$rows"
    fi
}

more_pages() {
    local rows=$1 n=0 line key old
    while IFS= read -r line; do
        printf '%s\n' "$line"
        n=$((n + 1))
        if [ $n -ge $((rows - 1)) ]; then
            printf '%s' '-- More -- '
            old=$(stty -g < /dev/tty 2>/dev/null)
            stty -icanon -echo < /dev/tty 2>/dev/null
            key=$(dd bs=1 count=1 < /dev/tty 2>/dev/null)
            if [ -n "$old" ]; then stty "$old" < /dev/tty 2>/dev/null; else stty sane < /dev/tty 2>/dev/null; fi
            printf '\r           \r'
            case "$key" in q|Q) return ;; esac
            n=0
        fi
    done
}

# FIND [/V] [/C] [/N] [/I] "text" [file ...]     (works on a pipe too)
do_find() {
    local gflags="" count=0 str="" got=0 w files="" f n
    while [ $# -gt 0 ]; do
        w=$1
        shift
        case "$w" in
            /[Vv]) gflags="$gflags -v"; continue ;;
            /[Ii]) gflags="$gflags -i"; continue ;;
            /[Nn]) gflags="$gflags -n"; continue ;;
            /[Cc]) count=1; continue ;;
        esac
        if [ $got -eq 0 ]; then
            got=1
            case "$w" in
                \"*)
                    str=${w#\"}
                    while [ "${str%\"}" = "$str" ] && [ $# -gt 0 ]; do
                        str="$str $1"
                        shift
                    done
                    str=${str%\"}
                    ;;
                *) str=$w ;;
            esac
        else
            files="$files $(unixpath "$w")"
        fi
    done
    if [ $got -eq 0 ]; then
        echo "FIND: Parameter format not correct"
        return
    fi
    if [ -z "$files" ]; then
        if [ $count -eq 1 ]; then
            grep -F -c $gflags -e "$str"
        else
            grep -F $gflags -e "$str"
        fi
        return
    fi
    for f in $files; do
        if [ ! -f "$f" ]; then
            echo "File not found - $(uc "${f##*/}")"
            continue
        fi
        if [ $count -eq 1 ]; then
            n=$(grep -F -c $gflags -e "$str" "$f")
            printf '\n---------- %s: %s\n' "$(uc "${f##*/}")" "$n"
        else
            printf '\n---------- %s\n' "$(uc "${f##*/}")"
            grep -F $gflags -e "$str" "$f"
        fi
    done
}

# SORT [/R] [file ...]     (works on a pipe too)
do_sort() {
    local rf=""
    case "$SW" in *r*) rf="-r" ;; esac
    if [ $# -gt 0 ]; then
        cat "$@" | sort_lines $rf
    else
        sort_lines $rf
    fi
}

# sort ignoring case; plain sort if this sort has no -f
sort_lines() { sort -f "$@" 2>/dev/null || sort "$@"; }

# TREE [folder] [/F]
do_tree() {
    local dir=${1:-.} files=0 d
    case "$SW" in *f*) files=1 ;; esac
    if [ ! -d "$dir" ]; then
        echo "Invalid path - $(uc "$dir")"
        return
    fi
    d=$(cd "$dir" && pwd)
    printf 'Folder PATH listing for volume %s\n' "$(drive_label "$(drive_of "$d")")"
    printf '%s\n' "$(dospath "$d")"
    tree_walk "$d" "" "$files" 0
    echo
}

tree_walk() {
    local dir=$1 prefix=$2 files=$3 depth=$4 f nd=0 i=0 bar conn next dirs="" fls="" oldifs
    [ "$depth" -gt 12 ] && return
    case "$dir" in /proc|/sys|/dev|/proc/*|/sys/*|/dev/*) return ;; esac
    for f in "$dir"/*; do
        [ -e "$f" ] || continue
        if [ -d "$f" ]; then
            [ -L "$f" ] && continue
            dirs="$dirs
$f"
        else
            fls="$fls
$f"
        fi
    done
    oldifs=$IFS
    IFS='
'
    set -f
    for f in $dirs; do nd=$((nd + 1)); done
    if [ "$files" = 1 ] && [ -n "$fls" ]; then
        if [ $nd -gt 0 ]; then bar='|'; else bar=' '; fi
        for f in $fls; do
            printf '%s%s   %s\n' "$prefix" "$bar" "$(uc "${f##*/}")"
        done
        if [ $nd -gt 0 ]; then printf '%s|\n' "$prefix"; fi
    fi
    for f in $dirs; do
        i=$((i + 1))
        if [ $i -eq $nd ]; then
            conn='\---'
            next='    '
        else
            conn='+---'
            next='|   '
        fi
        printf '%s%s%s\n' "$prefix" "$conn" "$(uc "${f##*/}")"
        IFS=$oldifs
        set +f
        tree_walk "$f" "$prefix$next" "$files" $((depth + 1))
        IFS='
'
        set -f
    done
    IFS=$oldifs
    set +f
}

# XCOPY source... destination [/S] [/E]    (/S and /E copy sub-folders too)
do_xcopy() {
    local a dest subs=0 n=0 i=1 c f
    case "$SW" in *s*|*e*) subs=1 ;; esac
    if [ $# -lt 2 ]; then
        echo "Required parameter missing"
        return
    fi
    for a in "$@"; do dest=$a; done
    for a in "$@"; do
        [ $i -eq $# ] && break
        i=$((i + 1))
        if [ -d "$a" ]; then
            mkdir -p "$dest" 2>/dev/null || { echo "Unable to create directory"; no_write "$dest"; return; }
            if [ $subs -eq 1 ]; then
                case "$dest" in /*) c=$dest ;; *) c=$PWD/$dest ;; esac
                case "$c" in
                    /mnt/[d-y]|/mnt/[d-y]/*)
                        if [ -t 0 ] && [ $BAT_DEPTH -eq 0 ] && [ -n "$(ls -A "$dest" 2>/dev/null)" ] && is_unlocked "$(drive_of "$c")"; then
                            printf 'Files with the same names in %s will be replaced. Go on (Y/N)? ' "$(dospath "$c")"
                            read -r c
                            case "$c" in [Yy]*) ;; *) continue ;; esac
                        fi ;;
                esac
                if cp -R "$a"/. "$dest"/ 2>/dev/null; then
                    c=$(find "$a" -type f | wc -l)
                    n=$((n + c))
                else
                    no_write "$dest"
                fi
            else
                for f in "$a"/*; do
                    [ -f "$f" ] || continue
                    may_replace "$f" "$dest" || continue
                    if cp "$f" "$dest"/ 2>/dev/null; then
                        n=$((n + 1))
                    else
                        no_write "$dest"
                        break
                    fi
                done
            fi
        elif [ -f "$a" ]; then
            may_replace "$a" "$dest" || continue
            if cp "$a" "$dest" 2>/dev/null; then
                n=$((n + 1))
            else
                no_write "$dest"
            fi
        else
            echo "File not found - $(uc "${a##*/}")"
        fi
    done
    printf '%9d File(s) copied\n' "$n"
}

# ATTRIB [+R | -R] [file ...]     (R = read-only; on FAT/NTFS drives it may not stick)
do_attrib() {
    local mode="" f perms p
    case "${1:-}" in
        +[Rr]) mode=add; shift ;;
        -[Rr]) mode=del; shift ;;
    esac
    if [ $# -eq 0 ]; then
        set -- ./*
        [ -e "$1" ] || return
    fi
    for f in "$@"; do
        if [ ! -e "$f" ]; then
            echo "File not found - $(uc "${f##*/}")"
            continue
        fi
        case "$mode" in
            add) chmod a-w "$f" 2>/dev/null || echo "Access denied - $(uc "${f##*/}")" ;;
            del) chmod u+w "$f" 2>/dev/null || echo "Access denied - $(uc "${f##*/}")" ;;
            *)
                perms=$(ls -ld "$f" 2>/dev/null)
                p=${perms#??}
                p=${p%"${p#?}"}
                if [ "$p" = "-" ]; then
                    printf '  A    R   %s\n' "$(uc "${f##*/}")"
                else
                    printf '  A        %s\n' "$(uc "${f##*/}")"
                fi
                ;;
        esac
    done
}

# PATH shows the search path; PATH C:\DOS;C:\TOOLS puts folders in front of the system ones
do_path() {
    local out="" p new="" oldifs arg
    if [ $# -eq 0 ]; then
        oldifs=$IFS
        IFS=:
        for p in $PATH; do
            [ -n "$p" ] && out="$out;$(dospath "$p")"
        done
        IFS=$oldifs
        printf 'PATH=%s\n' "${out#;}"
        return
    fi
    arg="$*"
    oldifs=$IFS
    IFS=';'
    set -f
    for p in $arg; do
        p=${p#"${p%%[![:space:]]*}"}
        [ -n "$p" ] && new="$new$(unixpath "$p"):"
    done
    set +f
    IFS=$oldifs
    PATH="${new}/bin:/sbin:/usr/bin:/usr/sbin:/apps"
    export PATH
}

# PROMPT $P$G   (codes: $P path  $G >  $N drive  $D date  $T time  $V version  $_ new line  $E escape  $$ dollar)
do_prompt() {
    if [ $# -eq 0 ]; then
        PROMPT_FMT='$P$G'
    else
        PROMPT_FMT="$*"
    fi
}

build_prompt() {
    local f=$PROMPT_FMT out="" c k
    while [ -n "$f" ]; do
        c=${f%"${f#?}"}
        f=${f#?}
        if [ "$c" != '$' ]; then
            out="$out$c"
            continue
        fi
        k=${f%"${f#?}"}
        f=${f#?}
        case "$k" in
            [Pp]) out="$out$(dospath "$PWD")" ;;
            [Gg]) out="$out>" ;;
            [Ll]) out="$out<" ;;
            [Qq]) out="$out=" ;;
            [Bb]) out="$out|" ;;
            [Nn]) out="$out$(uc "$(drive_of "$PWD")")" ;;
            [Vv]) out="${out}JDOS Version $JDOS_VERSION" ;;
            [Dd]) out="$out$(date '+%a %m-%d-%Y')" ;;
            [Tt]) out="$out$(date '+%H:%M:%S')" ;;
            [Ee]) out="$out$ESC_CHAR" ;;
            _) out="$out$NL" ;;
            '$') out="$out\$" ;;
            *) out="$out\$$k" ;;
        esac
    done
    PROMPT_TEXT=$out
}

# colour digit 0-F (DOS order) -> ANSI code, $2 = fg or bg
col_ansi() {
    local v b
    case "$1" in
        [0-9]) v=$1 ;;
        [Aa]) v=10 ;;
        [Bb]) v=11 ;;
        [Cc]) v=12 ;;
        [Dd]) v=13 ;;
        [Ee]) v=14 ;;
        [Ff]) v=15 ;;
    esac
    b=$((v % 8))
    case $b in
        1) b=4 ;;
        3) b=6 ;;
        4) b=1 ;;
        6) b=3 ;;
    esac
    if [ "$2" = fg ]; then
        if [ $v -ge 8 ]; then printf '1;3%s' "$b"; else printf '3%s' "$b"; fi
    else
        if [ $v -ge 8 ]; then printf '10%s' "$b"; else printf '4%s' "$b"; fi
    fi
}

# COLOR 1F = white on blue (background digit, then text digit). COLOR alone resets.
do_color() {
    local a=${1:-} bg fg
    if [ -z "$a" ]; then
        COLOR_SGR=""
        printf '\033[0m\033[2J\033[H'
        return
    fi
    case "$a" in
        [0-9A-Fa-f][0-9A-Fa-f]) ;;
        *) echo "Invalid colour - use two hex digits, like COLOR 1F"; return ;;
    esac
    bg=${a%?}
    fg=${a#?}
    if [ "$(lc "$bg")" = "$(lc "$fg")" ]; then
        echo "The background and text colours must be different"
        return
    fi
    COLOR_SGR=$(printf '\033[0m\033[%s;%sm' "$(col_ansi "$bg" bg)" "$(col_ansi "$fg" fg)")
    printf '%s\033[2J\033[H' "$COLOR_SGR"
}

# ---------------------------------------------------------------- identity

CFG=/c/jdos.cfg
HELPFILE=/usr/share/jdos/help.txt
CR=$(printf '\r')

# HELP shows the list, HELP DIR (or DIR /?) shows details
do_help() {
    local t
    if [ $# -eq 0 ]; then
        if [ -t 1 ]; then help_list | do_more; else help_list; fi
        return
    fi
    t=$(uc "$1")
    if help_exists "$t"; then
        echo
        sed -n "/^\[$t\]\$/,/^\[/{/^\[/d;p;}" "$HELPFILE"
    else
        echo "No help for $t - type HELP for the list of commands."
    fi
}

help_exists() {
    case "$1" in ''|*[!A-Z0-9?]*) return 1 ;; esac
    [ -f "$HELPFILE" ] && grep -q "^\[$1\]\$" "$HELPFILE"
}

# ---- JDOS.CFG: settings read at every start, like CONFIG.SYS

seed_config() {
    cat > "$CFG" <<'EOF'
; JDOS.CFG - settings read every time JDOS starts (like CONFIG.SYS).
; Lines are KEY=VALUE. Lines starting with ; or REM are comments.
; Edit this file with  EDIT C:\JDOS.CFG  or change a setting from the prompt:  CONFIG KEY=VALUE
;
;THEME=blue                      classic, blue, amber, green or norton
;COLOR=1F                        background digit, then text digit (0-F)
;PROMPT=$P$G                     see HELP PROMPT
;PATH=C:\TOOLS                   folders to search for programs
;TZ=EST5EDT,M3.2.0,M11.1.0       time zone for DATE and TIME (this one is US Eastern)
;NAME=JDOS                       the computer's name
EOF
}

cfg_valid() {
    case "$1" in
        COLOR) case "$2" in [0-9A-Fa-f][0-9A-Fa-f]) return 0 ;; esac; return 1 ;;
        THEME) case "$(lc "$2")" in classic|blue|amber|green|norton) return 0 ;; esac; return 1 ;;
        NAME) case "$2" in ''|*[!A-Za-z0-9-]*) return 1 ;; esac; return 0 ;;
        *) return 0 ;;
    esac
}

cfg_apply() {
    case "$1" in
        THEME) apply_theme "$2" ;;
        COLOR) do_color "$2" ;;
        PROMPT) PROMPT_FMT=$2 ;;
        PATH) do_path "$2" ;;
        TZ) TZ=$2; export TZ ;;
        NAME) hostname "$2" 2>/dev/null ;;
        *) echo "JDOS.CFG line $3: unknown setting $1" ;;
    esac
}

load_config() {
    local n=0 line key val
    [ -f "$CFG" ] || seed_config 2>/dev/null
    [ -f "$CFG" ] || return
    while IFS= read -r line || [ -n "$line" ]; do
        n=$((n + 1))
        line=${line%"$CR"}
        line=${line#"${line%%[![:space:]]*}"}
        case "$line" in
            ''|\;*|\#*|[Rr][Ee][Mm]|[Rr][Ee][Mm]\ *) continue ;;
        esac
        case "$line" in
            *=*) ;;
            *) echo "JDOS.CFG line $n: expected KEY=VALUE"; continue ;;
        esac
        key=$(uc "${line%%=*}")
        key=${key%"${key##*[![:space:]]}"}
        val=${line#*=}
        val=${val#"${val%%[![:space:]]*}"}
        if ! cfg_valid "$key" "$val"; then
            echo "JDOS.CFG line $n: bad value for $key"
            continue
        fi
        cfg_apply "$key" "$val" "$n"
    done < "$CFG"
}

# CONFIG shows the settings; CONFIG KEY=VALUE saves and applies one; CONFIG KEY= removes it
do_config() {
    local arg key val tmp
    [ -f "$CFG" ] || seed_config 2>/dev/null
    if [ $# -eq 0 ]; then
        printf '\nSettings file: %s\n\n' "$(dospath "$CFG")"
        if ! grep -v -e '^[[:space:]]*[;#]' -e '^[[:space:]]*$' "$CFG" 2>/dev/null; then
            echo "(nothing set - everything is at its default)"
        fi
        printf '\nSet one:  CONFIG COLOR=1F      Remove one:  CONFIG COLOR=\n'
        printf 'Settings: THEME COLOR PROMPT PATH TZ NAME\n\n'
        return
    fi
    arg="$*"
    case "$arg" in
        *=*) ;;
        *) echo "Use  CONFIG KEY=VALUE"; return ;;
    esac
    key=$(uc "${arg%%=*}")
    key=${key%"${key##*[![:space:]]}"}
    val=${arg#*=}
    val=${val#"${val%%[![:space:]]*}"}
    case "$key" in
        THEME|COLOR|PROMPT|PATH|TZ|NAME) ;;
        *) echo "Unknown setting - $key"; return ;;
    esac
    if [ -n "$val" ] && ! cfg_valid "$key" "$val"; then
        echo "Invalid value for $key - see HELP CONFIG"
        return
    fi
    tmp="$CFG.tmp"
    grep -v -i -e "^[[:space:]]*$key[[:space:]]*=" "$CFG" > "$tmp"
    if [ -n "$val" ]; then
        printf '%s=%s\n' "$key" "$val" >> "$tmp"
    fi
    mv "$tmp" "$CFG"
    if [ -n "$val" ]; then
        cfg_apply "$key" "$val" 0
    else
        echo "$key removed - it goes back to its default at the next start."
    fi
}

# ---- themes

apply_theme() {
    case "$(lc "$1")" in
        classic) do_color 07; PROMPT_FMT='$P$G' ;;
        blue)    do_color 1F; PROMPT_FMT='$E[1;33m$P$G$E[1;37m' ;;
        amber)   do_color 06; PROMPT_FMT='$P$G' ;;
        green)   do_color 02; PROMPT_FMT='$P$G' ;;
        norton)  do_color 1B; PROMPT_FMT='$E[1;33m$P$G$E[1;36m' ;;
        *) echo "Unknown theme - $1 (classic, blue, amber, green, norton)" ;;
    esac
}

do_theme() {
    if [ $# -eq 0 ]; then
        printf '\nThemes: classic  blue  amber  green  norton\n'
        printf 'Try one:  THEME blue        Keep it:  CONFIG THEME=blue\n\n'
        return
    fi
    apply_theme "$1"
}

# ---- about, tips and the rest

do_about() {
    local k v u cpu mem="" up h m dr
    if [ -f /usr/share/jdos/about.txt ]; then
        cat /usr/share/jdos/about.txt
    fi
    cpu=$(sed -n 's/^model name[[:space:]]*: //p' /proc/cpuinfo 2>/dev/null | head -n 1)
    while read -r k v u; do
        [ "$k" = "MemTotal:" ] && mem=$v
    done < /proc/meminfo
    read -r up u < /proc/uptime
    up=${up%%.*}
    h=$((up / 3600))
    m=$((up % 3600 / 60))
    dr=2
    [ -f /tmp/drives ] && dr=$((2 + $(grep -c . /tmp/drives)))
    printf '\n  J-DOS Version %s\n' "$JDOS_VERSION"
    printf '  Kernel     : Linux %s\n' "$(uname -r)"
    printf '  Processor  : %s\n' "${cpu:-unknown}"
    printf '  Memory     : %s K\n' "${mem:-unknown}"
    printf '  Drives     : %s\n' "$dr"
    printf '  Up for     : %s hour(s), %s minute(s)\n' "$h" "$m"
    printf '\n  J-DOS runs on the Linux kernel and BusyBox, which are free software (GPL).\n\n'
}

show_tip() {
    local n t
    n=$(( $(date +%s) / 60 % 9 ))
    case $n in
        0) t="Press F3 to repeat your last command." ;;
        1) t="Press Tab to finish a command or file name. Press it twice to see the choices." ;;
        2) t="Type HELP DIR (or DIR /?) for details about any command." ;;
        3) t="THEME blue changes the look. CONFIG THEME=blue keeps it for next time." ;;
        4) t="TYPE file | MORE shows a long file one page at a time." ;;
        5) t="Plug in a USB stick, then type DRIVES /R to find it." ;;
        6) t="TREE /F draws every folder and file on a drive." ;;
        7) t="The Up arrow brings back earlier commands. HISTORY lists them all." ;;
        8) t="Always type SHUTDOWN before unplugging the stick." ;;
    esac
    printf 'Tip: %s\n\n' "$t"
}

do_chkdsk() {
    local dir=${1:-.} d l
    if [ ! -d "$dir" ]; then
        echo "Invalid drive or path"
        return
    fi
    d=$(cd "$dir" && pwd)
    l=$(drive_of "$d")
    set -- $(df -k "$d" 2>/dev/null | tail -n 1)
    printf '\n Volume %s in drive %s\n\n' "$(drive_label "$l")" "$(uc "$l")"
    printf '%12s K total disk space\n%12s K in use\n%12s K available\n\n' "${2:-?}" "${3:-?}" "${4:-?}"
}

# put the theme colours back after a full-screen program
restore_screen() {
    if [ -n "${COLOR_SGR:-}" ]; then
        printf '%s\033[2J\033[H' "$COLOR_SGR"
    else
        printf '\033[0m\033[2J\033[H'
    fi
}

do_edit() {
    if [ -x /apps/edit ]; then
        /apps/edit "$@"
        restore_screen
        autosync
        return
    fi
    if [ $# -eq 0 ]; then
        echo "Usage: EDIT filename"
        return
    fi
    if [ -z "${EDIT_HINT:-}" ]; then
        EDIT_HINT=1
        printf 'EDIT uses the vi editor for now: press i to type, then Esc and :wq to save and quit\n(Esc then :q! quits without saving).\n'
        printf 'Press Enter to continue... '
        read -r _
    fi
    vi "$@"
    autosync
}

# DOSSHELL: the two-panel file manager. It leaves behind the folder you ended up in and,
# if you pressed Enter on a program or a .BAT file, the command to run.
do_dosshell() {
    local dest cmd
    if [ ! -x /apps/dosshell ]; then
        echo "DOSSHELL is not installed (apps/dosshell is missing)."
        return
    fi
    rm -f /tmp/jdos-run /tmp/jdos-cd
    /apps/dosshell
    restore_screen
    if [ -f /tmp/jdos-cd ]; then
        read -r dest < /tmp/jdos-cd
        rm -f /tmp/jdos-cd
        [ -n "$dest" ] && [ -d "$dest" ] && cd "$dest"
    fi
    autosync
    if [ -f /tmp/jdos-run ]; then
        read -r cmd < /tmp/jdos-run
        rm -f /tmp/jdos-run
        [ -n "$cmd" ] && process_line "$cmd"
    fi
}

# a full-screen program from the apps folder
do_app() {
    local app=$1
    shift
    if [ ! -x "/apps/$app" ]; then
        echo "$(uc "$app") is not installed (apps/$app is missing)."
        return
    fi
    "/apps/$app" "$@"
    LASTRC=$?
    # after a "needs a terminal" or usage message, leave the text on the screen
    [ $LASTRC -eq 0 ] && restore_screen
    autosync
}

# APPS lists the apps folder; the descriptions are the first lines of their help
do_apps() {
    local f n d
    printf '\nPrograms in C:\\APPS - type a name to start one:\n\n'
    for f in /apps/*; do
        [ -x "$f" ] || continue
        n=$(uc "${f##*/}")
        d=$(sed -n "/^\[$n\]\$/{n;p;q;}" "$HELPFILE" 2>/dev/null)
        printf '  %-10s %s\n' "$n" "$d"
    done
    echo
}

do_win() {
    printf '\nWindows is not installed on this computer.\nJ-DOS is not a Windows program. It is a way of life.\n\n'
}

do_format() {
    local ans
    printf '\nWARNING, ALL DATA ON NON-REMOVABLE\nDISK DRIVE %s WILL BE LOST!\nProceed with Format (Y/N)? ' "$(uc "${1:-c:}")"
    read -r ans
    case "$ans" in
        [Yy]*) printf '\nFormatting... 100 percent completed.\nJust kidding - J-DOS never formats a disk. Your files are safe.\n\n' ;;
        *) echo ;;
    esac
}

do_fdisk() {
    printf '\nNice try. J-DOS does not do that.\n\n'
}

# ---------------------------------------------------------------- one simple command

run_simple() {
    local line=$1 cmd w g n rawmode=0 SW=""

    # split into words without expanding wildcards yet
    set -f
    set -- $line
    set +f
    [ $# -eq 0 ] && return

    cmd=$(lc "$1")
    shift

    # allow CD.. and CD\ without a space
    case "$cmd" in
        cd.*|'cd\'*) set -- "${cmd#cd}" "$@"; cmd=cd ;;
    esac

    # C:\APPS\SOL is the same as SOL
    case "$cmd" in
        'c:\apps\'*|'\apps\'*) cmd=${cmd##*\\} ;;
        /c/apps/*|/apps/*) cmd=${cmd##*/} ;;
    esac

    # these commands get their arguments exactly as typed
    case "$cmd" in
        echo|set|rem|if|for|call|goto|shift|pause|find|path|prompt|color|config|format|unlock|lock) rawmode=1 ;;
    esac

    # sort the words into switches (/W, /B ...) and arguments.
    # arguments get: lowercase, backslash -> slash, *.* -> *
    n=$#
    while [ $n -gt 0 ]; do
        w=$1
        shift
        if [ $rawmode -eq 1 ]; then
            set -- "$@" "$w"
        else
            case "$w" in
                /[A-Za-z?])
                    SW="$SW $(lc "${w#/}")"
                    ;;
                *)
                    w=$(unixpath "$w" | sed 's/\*\.\*/*/g')
                    # unquoted on purpose: this is where wildcards expand
                    for g in $w; do set -- "$@" "$g"; done
                    ;;
            esac
        fi
        n=$((n - 1))
    done

    # COMMAND /?  shows help for COMMAND (when there is any)
    if { case " $SW " in *\?*) true ;; *) [ "${1:-}" = "/?" ] ;; esac; } && help_exists "$(uc "$cmd")"; then
        do_help "$cmd"
        return
    fi

    case "$cmd" in
        cls) do_cls ;;
        dir) do_dir "$@" ;;
        cd|chdir) do_cd "$@" ;;
        type) do_type "$@" ;;
        copy) do_copy "$@"; autosync ;;
        del|erase) do_del "$@"; autosync ;;
        ren|rename) do_ren "$@"; autosync ;;
        md|mkdir) do_md "$@"; autosync ;;
        rd|rmdir) do_rd "$@"; autosync ;;
        ver) do_ver ;;
        date) do_date ;;
        time) do_time ;;
        mem) do_mem ;;
        drives|vol) do_drives ;;
        unlock) do_unlock "$@" ;;
        lock) do_lock "$@" ;;
        history|doskey) do_history ;;
        more) do_more "$@" ;;
        find) do_find "$@" ;;
        sort) do_sort "$@" ;;
        tree) do_tree "$@" ;;
        xcopy) do_xcopy "$@"; autosync ;;
        attrib) do_attrib "$@"; autosync ;;
        path) do_path "$@" ;;
        prompt) do_prompt "$@" ;;
        color) do_color "$@" ;;
        config) do_config "$@"; autosync ;;
        theme) do_theme "$@" ;;
        about) do_about ;;
        tip) show_tip ;;
        chkdsk) do_chkdsk "$@" ;;
        edit) do_edit "$@" ;;
        dosshell) do_dosshell ;;
        sol) do_app sol "$@" ;;
        chess) do_app chess "$@" ;;
        sheet) do_app sheet "$@" ;;
        apps) do_apps ;;
        win) do_win ;;
        format) do_format "$@" ;;
        fdisk) do_fdisk ;;
        echo) do_echo "$@" ;;
        echo.) echo ;;
        set) do_set "$@" ;;
        rem) ;;
        call) do_call "$@" ;;
        goto) do_goto "$@" ;;
        if) do_if "$@" ;;
        for) do_for "$@" ;;
        shift) do_shift ;;
        pause) do_pause ;;
        help|'?') do_help "$@" ;;
        exit)
            if [ $BAT_DEPTH -gt 0 ]; then
                BAT_EXIT=1
            else
                echo "This is the root command interpreter. Type SHUTDOWN to power off."
            fi
            ;;
        shutdown|poweroff) do_shutdown ;;
        reboot) do_reboot ;;
        [a-z]:) do_drive "${cmd%:}" ;;
        *)
            if find_batch "$cmd"; then
                run_batch "$BATFILE" "$@"
            else
                run_external "$@"
            fi
            ;;
    esac
}

# ---------------------------------------------------------------- main loop

# AUTOEXEC.BAT runs once at startup, like the real thing
cd /c 2>/dev/null
case " $(cat "${JDOS_CMDLINE:-/proc/cmdline}" 2>/dev/null) " in
    *" jdos.safe=1 "*) SAFE_MODE=1 ;;
    *) SAFE_MODE=0 ;;
esac
if [ "$SAFE_MODE" = 1 ]; then
    printf '\033[1;33mSafe mode: JDOS.CFG and AUTOEXEC.BAT were skipped.\033[0m\n\n'
else
    load_config
    if [ -f /c/autoexec.bat ]; then
        run_batch /c/autoexec.bat
    elif [ -f /autoexec.bat ]; then
        run_batch /autoexec.bat
    fi
fi

JDOS_COMMANDS="cls dir cd chdir type copy del erase ren rename md mkdir rd rmdir ver date time mem drives unlock lock vol echo set rem call goto if for shift pause help history doskey more find sort tree xcopy attrib path prompt color config theme about tip chkdsk edit dosshell sol chess sheet apps win format fdisk exit shutdown poweroff reboot"
export JDOS_COMMANDS
printf 'Type HELP for a list of commands.\n\n'
show_tip

while :; do
    any_unlocked && sync
    build_prompt
    last=$PROMPT_TEXT
    case "$PROMPT_TEXT" in
        *"$NL"*)
            printf '%s\n' "${PROMPT_TEXT%"$NL"*}"
            last=${PROMPT_TEXT##*"$NL"}
            ;;
    esac
    vis=$(printf '%s' "$last" | sed "s/${ESC_CHAR}\[[0-9;]*[A-Za-z]//g")
    if [ -t 0 ] && [ -x /bin/jdosread ]; then
        line=$(JDOS_PROMPT="$last" JDOS_PROMPT_WIDTH="${#vis}" JDOS_HISTFILE=/c/jdos.his /bin/jdosread)
        rc=$?
    else
        printf '%s' "$last"
        read -r line
        rc=$?
    fi
    BAT_BREAK=0
    if [ $rc -ne 0 ]; then
        # Ctrl+C (rc > 128) or Ctrl+D (rc = 1); a closed non-terminal stdin ends the script
        if [ $rc -lt 128 ]; then
            [ -t 0 ] || exit 0
            echo
        fi
        continue
    fi

    expand "$line"
    process_line "$EXP"
done
