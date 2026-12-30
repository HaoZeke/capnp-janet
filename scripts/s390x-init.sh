#!/bin/sh
# PID 1 in the test image. Full-system emulation also translates kernel
# memory accounting. Each check gets 8 times its meson timeout, the same
# multiplier as the user-mode cases.
set -eu
export PATH=/bin LD_LIBRARY_PATH=/lib
busybox mount -t devtmpfs devtmpfs /dev
busybox mount -t proc proc /proc
busybox mount -t sysfs sysfs /sys
busybox uname -a
test "$(busybox uname -m)" = s390x
test -r /proc/self/smaps
bad=0
run() {
    name="$1"
    limit="$2"
    shift 2
    status=0
    busybox timeout "$limit" "$@" || status=$?
    echo "$name exit $status"
    if [ "$status" -ne 0 ]; then bad=1; fi
}
run clear_zero 240 /bin/test_clear_zero
run schema_parity 960 /bin/test_schema_parity /test/schema-parity
if [ "$bad" -eq 0 ]; then echo "s390x memory checks passed"; fi
busybox poweroff -f
