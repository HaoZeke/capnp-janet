#!/usr/bin/env bash
# User-mode emulation exposes host mappings and stack accounting in /proc.
# Keep the two memory checks on the target kernel, with no network or disk.
set -euo pipefail

build=${2:?missing build directory}
guest="$build/guest"
ram="$guest/ram"

case "$1" in
stage)
    test "$#" -eq 4
    root=${3%/}
    mkdir -p "$ram"/{bin,dev,etc,lib,proc,sys,test,tmp}
    # The package protects its kernel with mode 0600. QEMU runs outside
    # the staging container as an unprivileged user.
    install -m 0644 "$4" "$guest/kernel"
    cp -L "$root/usr/lib/ld64.so.1" "$ram/lib/"
    for lib in libc.so.6 libm.so.6 libgcc_s.so.1; do
        cp -L "$root/usr/lib/s390x-linux-gnu/$lib" "$ram/lib/"
    done
    cp -L "$root/bin/busybox" "$ram/bin/"
    ln -sf busybox "$ram/bin/sh"
    cp "$build/test_clear_zero" "$build/test_schema_parity" "$ram/bin/"
    cp -R test/fixtures/schema-parity "$ram/test/"
    cp scripts/s390x-init.sh "$ram/init"
    chmod 755 "$ram/init"
    ;;
boot)
    guest=$(realpath "$guest")
    cd "${RUNNER_TEMP:-$guest}"
    (cd "$guest/ram" && find . -print0 | cpio --null -o --format=newc --owner=0:0) |
        gzip -1 > initramfs.cpio.gz
    # qemu -nographic reads stdin, and the terminal stops a background process that reads it.
    # The guest allows 240 s and 960 s for its 2 checks. 120 s more covers
    # the kernel boot and the poweroff.
    timeout 1320 qemu-system-s390x -M s390-ccw-virtio -m 768M -smp 1 \
        -nographic -no-reboot -nic none -kernel "$guest/kernel" -initrd initramfs.cpio.gz \
        -append 'console=ttysclp0 panic=-1 quiet' </dev/null 2>&1 | tee guest.log
    tr -d '\r' < guest.log > result.log
    grep -Fx 'clear_zero exit 0' result.log
    grep -Fx 'schema_parity exit 0' result.log
    grep -Fx 's390x memory checks passed' result.log
    ;;
*)
    echo "expected stage or boot" >&2
    exit 2
    ;;
esac
