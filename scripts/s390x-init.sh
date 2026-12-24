#!/bin/sh
# PID 1 in the test image. Full-system emulation also translates kernel
# memory accounting. Allow 12 times the native 30 seconds for each command.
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
    shift
    status=0
    busybox timeout 360 "$@" || status=$?
    echo "$name exit $status"
    if [ "$status" -ne 0 ]; then bad=1; fi
}
run clear_zero /bin/test_clear_zero
run schema_parity /bin/test_schema_parity /test/schema-parity
if [ "$bad" -eq 0 ]; then echo "s390x memory checks passed"; fi
busybox poweroff -f
