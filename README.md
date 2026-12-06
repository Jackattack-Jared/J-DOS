[README.md](https://github.com/user-attachments/files/35949031/README.md)

# JDOS. Jackson's-DOS, Just-DOS, Your-DOS.

A tiny hand-built Linux distro: a custom minimal kernel, a static BusyBox userland, and a bootable disk image that starts with extlinux.

> \*\*Status:\*\* boots to a shell in QEMU (legacy BIOS). Not yet tested on real hardware. Eventually will nearly completely mirror the quirks of an older Disc operating system. So far, it's mostly just an itty bitty Linux distro.



# Why?

I made J-DOS because I was tired of the options available in modern operating systems. You can use the obese, bloated Windows with virtually no direct hardware access; you can use Mac OS, but you must buy a $ 1,200 system; or you can use Linux, which is very hard to get into and understand. As of version 0.1, a few negligible changes have been made to make the distro feel more user-friendly and akin to older MS-DOS systems that basically everyone knows how to operate. Much more is planned in the future, but for now you can enjoy the very small file size (thanks, tinyconfig)



## What's in it

|Part|Details|
|-|-|
|Kernel|Linux 7.3.7, custom minimal ("tiny") config, built with GCC 15|
|Userland|BusyBox 1.36.1, statically linked (no libc or shared libraries needed)|
|Init|Small `/init` shell script that mounts `/proc`, `/sys` and `/dev`, then starts a shell|
|Bootloader|extlinux (SYSLINUX 6.04) on an MBR-partitioned image|
|Root filesystem|Loaded into RAM from an initramfs (`initramfs.cpio.gz`)|
|Build host|Ubuntu under WSL|

## How it boots

1. BIOS reads the MBR on the image and starts extlinux.
2. extlinux loads `/boot/bzImage` (the kernel) and `/boot/initramfs.cpio.gz` from the ext4 partition.
3. The kernel unpacks the initramfs into RAM and runs `/init`.
4. `/init` mounts the pseudo-filesystems and drops to a shell.

The ext4 partition on the image only holds the bootloader, kernel and initramfs. The running system lives in RAM, so the kernel does not need any disk or filesystem drivers to boot.

## Repository layout (working directory)

```
bzImage             kernel image
busybox-1.36.1/     BusyBox source (static build)
initrd\_dir/         root filesystem tree that gets packed into the initramfs
initramfs.cpio.gz   packed root filesystem
jdos.img            final bootable disk image
```

## Building

### 1\. BusyBox (static)

```bash
cd busybox-1.36.1
make defconfig
make menuconfig        # Settings -> Build static binary (no shared libs)
make -j$(nproc)
make CONFIG\_PREFIX=$HOME/initrd\_dir install
```

### 2\. Root filesystem and initramfs

Create the directories the kernel expects and write `/init`:

```bash
cd \~/initrd\_dir
mkdir -p proc sys dev etc root tmp
sudo mknod -m 600 dev/console c 5 1
sudo mknod -m 666 dev/null c 1 3

cat > init <<'EOF'
#!/bin/sh
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev 2>/dev/null
echo "Welcome to JDOS"
exec setsid cttyhack /bin/sh
EOF
chmod +x init

find . | cpio -o -H newc | gzip > ../initramfs.cpio.gz
```

### 3\. Disk image

```bash
cd \~
truncate -s 256M jdos.img
printf 'o\\nn\\np\\n1\\n2048\\n\\na\\nw\\n' | fdisk jdos.img    # one bootable partition

LOOP=$(sudo losetup -fP --show jdos.img)
sudo mkfs.ext4 -F ${LOOP}p1
mkdir -p \~/mnt\_jdos
sudo mount ${LOOP}p1 \~/mnt\_jdos

sudo mkdir -p \~/mnt\_jdos/boot/extlinux
sudo cp bzImage initramfs.cpio.gz \~/mnt\_jdos/boot/
sudo extlinux --install \~/mnt\_jdos/boot/extlinux

sudo tee \~/mnt\_jdos/boot/extlinux/extlinux.conf >/dev/null <<'EOF'
DEFAULT jdos
LABEL jdos
  KERNEL /boot/bzImage
  INITRD /boot/initramfs.cpio.gz
  APPEND console=ttyS0 console=tty0
EOF

# write the MBR boot code (path may differ on your system)
sudo dd if=/usr/lib/EXTLINUX/mbr.bin of=$LOOP bs=440 count=1 conv=notrunc

sync
sudo umount \~/mnt\_jdos
sudo losetup -D
```

## Running

In QEMU, with a window:

```bash
qemu-system-x86\_64 -drive file=jdos.img,format=raw -net none
```

In QEMU, in the terminal (serial console; quit with `Ctrl+A` then `X`):

```bash
qemu-system-x86\_64 -drive file=jdos.img,format=raw -nographic -net none
```

## Booting on real hardware

* The image uses **legacy BIOS (MBR)** boot. UEFI-only machines (most laptops or PCs from about 2020 on) will not boot it.
* Enable Legacy/CSM boot in firmware setup and turn Secure Boot off.
* Write the image to a USB stick with balenaEtcher, or Rufus in DD Image mode. This erases the stick.
* The kernel needs PCI, USB host controller (EHCI/XHCI) and USB HID drivers built in for a USB keyboard to work. PS/2 keyboards work with the current config.
* `console=tty0` sends output to the screen; `console=ttyS0` sends it to a serial port. The last `console=` listed is the one the shell uses.
* I haven't done any true ARM support, so you PI lovers will have to wait a little while, or you can do it yourself; it likely wouldn't be TOO hard.
* Don't expect this to work on real hardware without some... difficulty. If it does, great! Tell me, as my test OptiPlex has given up the ghost.

## 

## Troubleshooting notes

These all came up while building the image.

* **`Kernel panic - Requested init /init failed (error -2)`**: error -2 means "no such file". It means `/init` was not found in the root the kernel was using, not necessarily that the file is missing from the image. Check that the root was actually mounted or that an initramfs was loaded. A script `/init` also fails this way if its interpreter (`/bin/sh`) is missing or its line endings are Windows-style (CRLF).
* **Kernel boots but never finds the disk**: a tiny kernel config has no PCI, ATA or ext4 support. Either boot from an initramfs (what JDOS does) or enable those drivers.
* **`Loading <name>... failed: No such file or directory` from SYSLINUX**: the `DEFAULT` line in `extlinux.conf` must match a `LABEL` name exactly.
* **`sudo bash -c '... \~/...'` writes to the wrong place**: inside `sudo`, `\~` expands to `/root`. Use `$HOME`, a full path, or `sudo tee`.
* **`fdisk -l` shows garbage and `loop0p1` doesn't exist**: the image has no partition table. Create one before formatting.
* **`umount: target is busy`**: your shell is probably inside the mount point. `cd \~` first.
* **QEMU "Failed to get write lock"**: the image is still attached via `losetup` or mounted. Run `sudo umount` and `sudo losetup -D`.
* **Always `sync`, unmount and detach the loop device** before booting or copying the image.



