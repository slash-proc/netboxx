#!/bin/sh
# The only way to build and test. Spreads the work over two computers and never overloads either:
#   tools/build.sh build [target...]     compile; the program ends up in build/bin/netbox-cxx
#   tools/build.sh test [ctest options]  compile and run the tests, for example: test -R filters
#   tools/build.sh run COMMAND...        something else that is heavy, in the source folder; the program is build/dev/netbox-cxx there
#   tools/build.sh status                who is building where
# Slots, handed out in this order; when all are taken, you wait:
#   main-1, main-2   on the remote build host, in Docker: 6 cores and 8 GB each
#   laptop           here: 6 cores and 7 GB, only while 12 GB of memory are free (tools/light.sh) and nobody else compiles here, and only when the remote host has been busy for 20 seconds
# WHERE=main or WHERE=laptop insists on one of them. The limits are enforced by Docker and systemd, not by good manners.
# On the remote host everything is in ~/netbox-cxx-build and the image netbox-cxx-build.
set -eu
host=${HOST:-}
here=$(cd "$(dirname "$0")/.." && pwd)
name=$(basename "$here")
there=netbox-cxx-build
slots=${XDG_RUNTIME_DIR:?}/netbox-cxx-slots
mkdir -p "$slots"
what=${1:?build, test, run or status}; shift
if [ "$what" = status ]; then
  for s in main-1 main-2 laptop; do if flock -n "$slots/$s" true; then echo "$s: free"; else echo "$s: $(cat "$slots/$s.who" 2>/dev/null)"; fi; done
  exit
fi
# One build at a time per working copy: two would trip over each other's files.
exec 8> "$slots/copy-$name"; flock 8
say() { ssh -o BatchMode=yes -o ConnectTimeout=10 "$host" "$@"; }
free() { [ "$(awk '/^MemAvailable/ {print int($2 / 1048576)}' /proc/meminfo)" -ge 12 ]; }
others() {  # is something else being compiled on this computer? Then the laptop is not ours to load.
  for p in $(pgrep -x 'cc1plus|cc1|rustc|clang|clang\+\+'); do grep -qs nbxlight "/proc/$p/cgroup" || { [ -e "/proc/$p" ] && return 0; }; done
  return 1
}
slot= waited=0
while [ -z "$slot" ]; do
  for s in main-1 main-2 laptop; do
    case $s in ${WHERE:-}*) ;; *) continue ;; esac
    if [ $s = laptop ]; then [ $waited -ge 20 ] || [ -n "${WHERE:-}" ] || continue; free || continue; ! others || continue; fi
    exec 9> "$slots/$s"
    if flock -n 9; then slot=$s; break; fi
  done
  [ -n "$slot" ] || { sleep 2; waited=$((waited + 2)); }
done
echo "$name, $what $*, since $(date +%H:%M:%S)" > "$slots/$slot.who"
echo "[$slot]" >&2

quote() { for a; do printf " '%s'" "$(printf %s "$a" | sed "s/'/'\\\\''/g")"; done; }
steps() {  # $1: compile jobs, $2: test jobs, $3: further cmake options
  prepare="cmake -S . -B build/dev -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_FLAGS_DEBUG=-O1 $3 > /dev/null"
  keep='mkdir -p build/bin && if [ -e build/dev/netbox-cxx ]; then cp -f build/dev/netbox-cxx build/bin/.new && mv build/bin/.new build/bin/netbox-cxx; fi'
}
case $slot in
  laptop)
    steps 5 4 "-DFETCHCONTENT_SOURCE_DIR_SQLITE=${here%/build/copies/*}/build/_deps/sqlite-src"; compile=5 tests=4 ;;
  main-*)
    steps 7 5 ""; compile=7 tests=5 ;;
esac
case $what in
  build) inside="$prepare && ninja -C build/dev -j$compile${1:+$(quote "$@")} && $keep" ;;
  test)  inside="$prepare && ninja -C build/dev -j$compile && $keep && ctest --test-dir build/dev -j$tests --output-on-failure${1:+$(quote "$@")}" ;;
  run)   inside=$(quote "$@") ;;
  *)     echo "unknown: $what" >&2; exit 2 ;;
esac
cd "$here"
if [ "$slot" = laptop ]; then NBX_SLOT=$slot exec tools/light.sh sh -c "$inside"; fi

say "mkdir -p $there/$name/build $there/$name/reference $there/shared/reference $there/ccache"
say "docker image inspect netbox-cxx-build > /dev/null 2>&1" || say "docker build -q -t netbox-cxx-build -" <<'IMAGE'
FROM ubuntu:26.04
RUN apt-get update -q && apt-get install -qy --no-install-recommends g++ cmake ninja-build libssl-dev python3 ca-certificates curl git ccache unzip && rm -rf /var/lib/apt/lists/*
IMAGE
# Passwords, keys and personal data stay here.
rsync -a --delete --exclude=/build --exclude=/reference --exclude=.git --exclude=.env --exclude='*.pepper' --exclude=__pycache__ "$here/" "$host:$there/$name/"
rsync -a --exclude='*.pepper' --exclude='play.sqlite*' --exclude=demo-app "$here/reference/" "$host:$there/shared/reference/"
status=0
# A container left over from a broken connection still holds the slot's name: it goes first.
printf '%s\n' "$inside" | say "docker rm -f netbox-cxx-$slot > /dev/null 2>&1; docker run --rm -i --init --name netbox-cxx-$slot --user \$(id -u):\$(id -g) \
  --cpus 6 --cpu-shares 128 --memory 8g --memory-swap 8g --pids-limit 600 \
  -e NBX_SLOT=$slot -e HOME=/ccache -e CCACHE_DIR=/ccache -e CCACHE_BASEDIR=/src -v \$HOME/$there/ccache:/ccache -v \$HOME/$there/$name:/src -v \$HOME/$there/shared/reference:/src/reference -w /src netbox-cxx-build sh" || status=$?
if [ "$what" != run ]; then mkdir -p build/bin; rsync -az "$host:$there/$name/build/bin/netbox-cxx" build/bin/netbox-cxx 2>/dev/null || true; fi
exit $status
