#!/bin/sh
# PID 1 in the test image. Meson uses a 30 second timeout and an 8x
# multiplier for each of these tests on the emulated target.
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
    busybox timeout 240 "$@" || status=$?
    echo "$name exit $status"
    if [ "$status" -ne 0 ]; then bad=1; fi
}
run clear_zero /bin/test_clear_zero
run schema_parity /bin/test_schema_parity /test/schema-parity
if [ "$bad" -eq 0 ]; then echo "s390x memory checks passed"; fi
busybox poweroff -f
