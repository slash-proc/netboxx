#!/bin/sh
# Run something heavy (a build, tests) without disturbing the computer: tools/light.sh COMMAND...
# Everything started this way shares one box: 7 GB of memory and 6 processor cores in total, enforced by systemd.
# Only one command runs at a time; others wait. LANE=browser is a second lane, for one headless browser. Beyond the limit the command itself is killed, never other programs.
# It refuses to start when less than 9 GB of memory is free.
set -eu
exec 7> "${XDG_RUNTIME_DIR:?}/netbox-cxx-${LANE:-light}.lock"
flock 7  # not 9: build.sh holds its slot with that
free=$(awk '/^MemAvailable/ {print int($2 / 1048576)}' /proc/meminfo)
if [ "$free" -lt 9 ]; then echo "only $free GB of memory free: not starting" >&2; exit 75; fi
systemctl --user set-property --runtime nbxlight.slice MemoryMax=${MEM:-7}G MemorySwapMax=0 CPUQuota=600% CPUWeight=10 IOWeight=10 TasksMax=300
exec systemd-run --user --scope --quiet --collect --slice=nbxlight.slice -p OOMPolicy=kill -- nice -n 15 "$@"
