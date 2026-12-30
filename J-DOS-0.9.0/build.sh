#!/bin/bash
# build.sh - builds J-DOS from the files in your home folder.
#
#   ./build.sh               compile, pack the initramfs and UPDATE the image (your files on C: are kept)
#   ./build.sh --new         make a brand new image (this erases C:)
#   ./build.sh --release     also make a clean release in dist/ (compressed image, checksums, sources)
#   ./build.sh --run         boot the image in QEMU when done
#   ./build.sh --help        all options
#
# Where things live can be changed with environment variables, for example:
#   KERNEL=~/linux-7.3.7/arch/x86/boot/bzImage ./build.sh
set -euo pipefail

ROOT="${ROOT:-$HOME/initrd_dir}"                 # the root filesystem tree (init, bin/, etc/ ...)
IMG="${IMG:-$HOME/jdos.img}"                     # the image you test with
KERNEL="${KERNEL:-/mnt/c/Users/12605/Downloads/linux-7.3.7/arch/x86/boot/bzImage}"
KCONFIG="${KCONFIG:-/mnt/c/Users/12605/Downloads/linux-7.3.7/.config}"
BBCONFIG="${BBCONFIG:-$HOME/busybox-1.36.1/.config}"
SRC="${SRC:-$HOME}"                              # jdosread.c, jdosedit.c, jdosshell.c
OUT="${OUT:-$HOME/dist}"                         # releases go here
INITRAMFS="${INITRAMFS:-$HOME/initramfs.cpio.gz}"
SIZE="${SIZE:-512M}"
MBR_BIN="${MBR_BIN:-}"

MODE=update
RELEASE=0
RUN=0
COMPILE=1
YES=0

say() { printf '\033[1;36m==> %s\033[0m\n' "$*"; }
note() { printf '    %s\n' "$*"; }
die() { printf '\033[1;31mERROR: %s\033[0m\n' "$*" >&2; exit 1; }

usage() {
    sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'
    cat <<'EOF'

Options:
  --new          make a brand new image instead of updating the existing one
  --size SIZE    size of a new image (default 512M)
  --yes          do not ask before erasing an image
  --release      make a clean release in dist/ (a fresh image, so none of your files go in it)
  --no-compile   do not rebuild the C programs
  --run          boot the image in QEMU afterwards
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --new) MODE=new ;;
        --size) shift; SIZE="${1:?--size needs a value, like 512M}" ;;
        --yes) YES=1 ;;
        --release) RELEASE=1 ;;
        --no-compile) COMPILE=0 ;;
        --run) RUN=1 ;;
        -h|--help) usage; exit 0 ;;
        *) die "unknown option: $1 (try --help)" ;;
    esac
    shift
done

if [ "$(id -u)" -eq 0 ]; then SUDO=""; else SUDO="sudo"; fi

need() {
    command -v "$1" >/dev/null 2>&1 || die "'$1' is missing. Install it with:  sudo apt install $2"
}

# ---------------------------------------------------------------- checks

say "Checking the tools"
need gcc build-essential
need cpio cpio
need gzip gzip
need fdisk fdisk
need losetup mount
need mkfs.ext4 e2fsprogs
need e2label e2fsprogs
need extlinux extlinux
[ "$RELEASE" -eq 0 ] || { need xz xz-utils; need sha256sum coreutils; }
[ "$RUN" -eq 0 ] || need qemu-system-x86_64 qemu-system-x86

[ -d "$ROOT" ] || die "the root filesystem folder $ROOT does not exist"
[ -f "$KERNEL" ] || die "no kernel at $KERNEL (set KERNEL=/path/to/bzImage)"
[ -x "$ROOT/bin/busybox" ] || die "BusyBox is missing from $ROOT/bin (run its 'make install' into $ROOT)"

if [ -z "$MBR_BIN" ]; then
    for c in /usr/lib/EXTLINUX/mbr.bin /usr/lib/syslinux/mbr/mbr.bin /usr/share/syslinux/mbr.bin \
             /usr/lib/syslinux/bios/mbr.bin; do
        if [ -f "$c" ]; then MBR_BIN=$c; break; fi
    done
fi
[ -f "$MBR_BIN" ] || die "cannot find syslinux's mbr.bin (sudo apt install syslinux-common) or set MBR_BIN"

# ---------------------------------------------------------------- compile

build_c() { # build_c program main.c [other files it depends on]
    local name=$1 main=$2 out="$ROOT/bin/$1" stale=0 dep log
    shift
    [ -f "$out" ] || stale=1
    for dep in "$@"; do
        [ -f "$dep" ] || die "missing source file: $dep"
        [ "$dep" -nt "$out" ] && stale=1
    done
    if [ $stale -eq 1 ]; then
        say "Compiling $name"
        log=$(mktemp)
        if ! gcc -O2 -Wall -static -o "$out" "$main" 2>"$log"; then
            cat "$log"
            rm -f "$log"
            die "$name did not compile"
        fi
        rm -f "$log"
    else
        note "$name is up to date"
    fi
}

if [ "$COMPILE" -eq 1 ]; then
    say "Programs"
    if [ -f "$SRC/jdosread.c" ]; then build_c jdosread "$SRC/jdosread.c" "$SRC/jdosread.c"; fi
    if [ -f "$SRC/jdosedit.c" ]; then
        build_c jdosedit "$SRC/jdosedit.c" "$SRC/jdosedit.c"
        if [ -f "$SRC/jdosshell.c" ]; then
            grep -q bg_paint "$SRC/jdosedit.c" || die "jdosedit.c has not been patched for the shell yet (python3 patch_ui.py jdosedit.c)"
            build_c jdosshell "$SRC/jdosshell.c" "$SRC/jdosshell.c" "$SRC/jdosedit.c"
        fi
    fi
fi

# ---------------------------------------------------------------- scripts

say "Checking the scripts"
for f in init bin/command bin/jdos-storage bin/drivescan; do
    if [ ! -f "$ROOT/$f" ]; then
        [ "$f" = init ] && die "there is no init in $ROOT"
        note "skipping $f (not there)"
        continue
    fi
    sed -i 's/\r$//' "$ROOT/$f"        # Windows line endings would break them
    chmod +x "$ROOT/$f"
    sh -n "$ROOT/$f" || die "syntax error in $f"
    note "$f is OK"
done
VER=$(sed -n 's/^export JDOS_VERSION="\(.*\)".*/\1/p' "$ROOT/init" | head -n 1)
VER=${VER:-dev}
note "version: $VER"

# ---------------------------------------------------------------- initramfs

say "Packing the initramfs"
[ -f "$INITRAMFS" ] && cp -f "$INITRAMFS" "$INITRAMFS.bak"
(cd "$ROOT" && find . | cpio -o -H newc 2>/dev/null | gzip -9 > "$INITRAMFS.new")
mv -f "$INITRAMFS.new" "$INITRAMFS"
note "$(ls -lh "$INITRAMFS" | awk '{print $5}') -> $INITRAMFS"

# ---------------------------------------------------------------- image

MNT=""
LOOP=""
cleanup() {
    set +e
    if [ -n "$MNT" ] && mountpoint -q "$MNT" 2>/dev/null; then $SUDO umount "$MNT"; fi
    if [ -n "$LOOP" ]; then $SUDO losetup -d "$LOOP"; fi
    if [ -n "$MNT" ]; then rmdir "$MNT" 2>/dev/null; fi
}
trap cleanup EXIT

# build_image FILE new|update
build_image() {
    local file=$1 mode=$2 ans
    MNT=$(mktemp -d)
    if [ "$mode" = new ]; then
        if [ -e "$file" ] && [ "$YES" -eq 0 ]; then
            printf 'This erases %s, including everything saved on its C: drive.\nType YES to go on: ' "$file"
            read -r ans
            [ "$ans" = YES ] || die "cancelled - nothing was changed"
        fi
        say "Creating a new $SIZE image: $file"
        rm -f "$file"
        truncate -s "$SIZE" "$file"
        printf 'o\nn\np\n1\n2048\n\na\nw\n' | fdisk "$file" >/dev/null 2>&1
    else
        [ -f "$file" ] || die "there is no image at $file yet - run:  ./build.sh --new"
        say "Updating the image: $file (the files on C: are kept)"
    fi
    LOOP=$($SUDO losetup -f --show -o $((2048 * 512)) "$file")
    if [ "$mode" = new ]; then
        $SUDO mkfs.ext4 -q -F -L JDOS "$LOOP"
    fi
    $SUDO mount "$LOOP" "$MNT"
    $SUDO mkdir -p "$MNT/boot/extlinux" "$MNT/c"
    $SUDO cp "$KERNEL" "$MNT/boot/bzImage"
    $SUDO cp "$INITRAMFS" "$MNT/boot/initramfs.cpio.gz"
    $SUDO tee "$MNT/boot/extlinux/boot.msg" >/dev/null <<'EOF'

 J-DOS boot menu

   jdos   start J-DOS (the default)
   safe   safe mode: skip JDOS.CFG and AUTOEXEC.BAT
   ram    RAM only: do not use the saved disk

 Type a name and press Enter. J-DOS starts by itself in 4 seconds.

EOF
    $SUDO tee "$MNT/boot/extlinux/extlinux.conf" >/dev/null <<'EOF'
DEFAULT jdos
PROMPT 1
TIMEOUT 40
DISPLAY /boot/extlinux/boot.msg
# SERIAL 0 115200
# (remove the # above to see this menu on a serial console; leave it off on PCs without a serial port)

LABEL jdos
  KERNEL /boot/bzImage
  INITRD /boot/initramfs.cpio.gz
  APPEND console=ttyS0 console=tty0 jdos.persist=1

LABEL safe
  KERNEL /boot/bzImage
  INITRD /boot/initramfs.cpio.gz
  APPEND console=ttyS0 console=tty0 jdos.persist=1 jdos.safe=1

LABEL ram
  KERNEL /boot/bzImage
  INITRD /boot/initramfs.cpio.gz
  APPEND console=ttyS0 console=tty0
EOF
    $SUDO e2label "$LOOP" JDOS
    if [ "$mode" = new ] || [ ! -e "$MNT/boot/extlinux/ldlinux.sys" ]; then
        $SUDO extlinux --install "$MNT/boot/extlinux" >/dev/null 2>&1
        dd if="$MBR_BIN" of="$file" bs=440 count=1 conv=notrunc status=none
    fi
    sync
    $SUDO umount "$MNT"
    $SUDO losetup -d "$LOOP"
    LOOP=""
    rmdir "$MNT"
    MNT=""
    note "done: $(ls -lh "$file" | awk '{print $5}') $file"
}

build_image "$IMG" "$MODE"

# ---------------------------------------------------------------- release

make_release() {
    local name="jdos-$VER" stage kv bv f
    local files=(init autoexec.bat bin/command bin/jdos-storage bin/drivescan bin/hello.bat etc/os-release
                 usr/share/jdos/help.txt usr/share/jdos/about.txt)
    say "Making release $VER in $OUT"
    mkdir -p "$OUT"
    # a brand new image, so nothing from your own C: drive ends up in it
    YES=1 build_image "$OUT/$name.img" new
    xz -T0 -6 -f "$OUT/$name.img"
    [ -f "$KCONFIG" ] && cp -f "$KCONFIG" "$OUT/$name-kernel.config"
    [ -f "$BBCONFIG" ] && cp -f "$BBCONFIG" "$OUT/$name-busybox.config"

    stage=$(mktemp -d)
    mkdir -p "$stage/$name/rootfs" "$stage/$name/src"
    for f in "${files[@]}"; do
        [ -e "$ROOT/$f" ] && (cd "$ROOT" && cp --parents "$f" "$stage/$name/rootfs/")
    done
    for f in jdosread.c jdosedit.c jdosshell.c; do
        [ -f "$SRC/$f" ] && cp "$SRC/$f" "$stage/$name/src/"
    done
    cp "$(readlink -f "$0")" "$stage/$name/build.sh"
    for f in README.md CHANGELOG.md LICENSE; do
        [ -f "$SRC/$f" ] && cp "$SRC/$f" "$stage/$name/"
    done
    [ -f "$KCONFIG" ] && cp "$KCONFIG" "$stage/$name/kernel.config"
    [ -f "$BBCONFIG" ] && cp "$BBCONFIG" "$stage/$name/busybox.config"
    kv=$(sed -n '2s/^# Linux\/[^ ]* \(.*\) Kernel Configuration.*/\1/p' "$KCONFIG" 2>/dev/null || true)
    bv=$(sed -n 's/^# Busybox version: //p' "$BBCONFIG" 2>/dev/null | head -n 1 || true)
    cat > "$stage/$name/SOURCES.txt" <<EOF
J-DOS $VER is made of the files in this archive plus two free programs (GPL):

  The Linux kernel ${kv:-(version unknown)}     https://www.kernel.org/   (built with kernel.config)
  BusyBox ${bv:-(version unknown)}              https://busybox.net/      (built with busybox.config, static)

Build it:  put the files where build.sh expects them (see the top of build.sh) and run ./build.sh --new
EOF
    tar -czf "$OUT/$name-src.tar.gz" -C "$stage" "$name"
    rm -rf "$stage"

    (cd "$OUT" && sha256sum "$name.img.xz" "$name-src.tar.gz" \
        $( [ -f "$name-kernel.config" ] && echo "$name-kernel.config" ) \
        $( [ -f "$name-busybox.config" ] && echo "$name-busybox.config" ) > SHA256SUMS)
    note "release files:"
    ls -lh "$OUT" | tail -n +2 | awk '{printf "      %-8s %s\n", $5, $9}'
}

if [ "$RELEASE" -eq 1 ]; then make_release; fi

# ---------------------------------------------------------------- done

say "Done: J-DOS $VER"
if [ "$RUN" -eq 1 ]; then
    say "Booting it in QEMU (Ctrl+A then X quits when it is a serial console)"
    exec qemu-system-x86_64 -drive "file=$IMG,format=raw" -net none
fi
