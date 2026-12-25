#!/bin/sh
# Install (or update) a personal instance that starts by itself: tools/install.sh [port]
# Program: ~/.local/share/netboxx/app   Data: ~/.local/share/netboxx/data   Service: netboxx (systemd --user)
# Running it again updates the program and keeps the data.
# An installation under the old name, netbox-cxx, is moved here once: its data and backups are renamed, never copied or
# deleted, and if anything fails all is put back and the old service started again. Tried by tests/install_move.py.
set -eu
umask 077
cd "$(dirname "$0")/.."
port=${1:-8080}
share=${XDG_DATA_HOME:-$HOME/.local/share}
units=${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user
home=$share/netboxx
unit=$units/netboxx.service
was=$share/netbox-cxx
was_unit=$units/netbox-cxx.service

stop_here() { echo "$*" >&2; exit 1; }
move=
if [ -d "$was/data" ]; then
  if [ -e "$home/data" ] || [ -L "$home/data" ]; then stop_here "both $was/data and $home/data exist: nothing was touched. Keep the one you want, move the other away and run this again."; fi
  if [ -d "$was/backups" ] && [ -d "$home/backups" ] && [ -n "$(ls -A "$home/backups")" ]; then stop_here "both $was/backups and $home/backups hold files: nothing was touched. Put them in one of the two and run this again."; fi
  if [ -d "$was_unit.d" ] && [ ! -d "$unit.d" ]; then stop_here "the old service has settings of its own in $was_unit.d: nothing was touched. Copy them to $unit.d and run this again."; fi
  there=$home
  [ -d "$there" ] || there=$share
  for d in "$was" "$was/data"; do
    [ "$(stat -c %d "$d")" = "$(stat -c %d "$there")" ] || stop_here "$d and $there are on different file systems, so the data cannot be renamed: nothing was touched."
  done
  move=yes
fi

# Through the coordinator, so the computer stays usable meanwhile. WHERE=laptop builds here.
tools/build.sh release
new=$PWD/build/stage

from=$home
if [ -n "$move" ]; then from=$was; else mkdir -p "$home/data"; fi
mkdir -p "$from/backups" "$units"
# A copy from before every update; the last five are kept. The move removes none.
copy=
if [ -e "$from/data/netbox.sqlite" ]; then
  copy="$from/backups/$(date +%Y-%m-%d-%H%M%S).sqlite"
  NBX_ROOT="$new/share/netboxx" "$new/bin/netboxx" backup "$from/data/netbox.sqlite" "$copy"
  if [ -z "$move" ]; then
    ls -1 "$home/backups" | grep -E '^[0-9-]+\.sqlite$' | sort -r | tail -n +6 | while read -r old; do rm -rf "$home/backups/$old" "$home/backups/$old.pepper" "$home/backups/$old.conf" "$home/backups/$old.media" "$home/backups/$old.scripts" "$home/backups/$old.validators" "$home/backups/$old.plugins"; done
  fi
  echo "saved a copy: $copy"
fi

put_back() {
  trap - EXIT
  trap '' HUP INT TERM
  set +e
  echo "the move did not work: putting everything back" >&2
  if [ -n "$wrote" ]; then
    systemctl --user disable --quiet netboxx
    systemctl --user stop netboxx
    rm -f "$unit"
  fi
  for d in data backups; do
    if [ -e "$home/$d" ] && [ ! -e "$was/$d" ]; then mv -T "$home/$d" "$was/$d" || echo "could not move $home/$d back: move it to $was/$d by hand" >&2; fi
  done
  if [ -z "$had_app" ]; then rm -rf "$home/app"; fi
  rmdir "$home" 2>/dev/null
  systemctl --user daemon-reload
  if [ -n "$was_enabled" ]; then systemctl --user enable --quiet netbox-cxx; fi
  if [ -z "$was_active" ]; then echo "all is back in $was; the old service was not running before and was not started" >&2
  elif systemctl --user start netbox-cxx && systemctl --user --quiet is-active netbox-cxx; then echo "all is back in $was, and the old service netbox-cxx is running again" >&2
  else echo "all is back in $was, but the old service did not start; see: journalctl --user -u netbox-cxx" >&2; fi
  exit 1
}

if [ -n "$move" ]; then
  had_app= wrote= was_active= was_enabled=
  if [ -e "$home/app" ]; then had_app=yes; fi
  if systemctl --user --quiet is-active netbox-cxx; then was_active=yes; fi
  if systemctl --user --quiet is-enabled netbox-cxx; then was_enabled=yes; fi
  trap put_back EXIT
  trap 'exit 1' HUP INT TERM
  if [ -n "$was_active" ] || [ -e "$was_unit" ]; then systemctl --user stop netbox-cxx; fi  # also one that waits to restart
  if [ -n "$was_enabled" ]; then systemctl --user disable --quiet netbox-cxx; fi
  real=$(cd "$was/data" && pwd -P)
  holders=$(find /proc/[0-9]*/fd -lname "$real/*" 2>/dev/null | cut -d/ -f3 | sort -u | tr '\n' ' ')
  [ -z "$holders" ] || stop_here "the database is still open (process $holders): stop that and run this again"
  had_db=
  if [ -e "$was/data/netbox.sqlite" ]; then had_db=yes; fi
  # Whole folders are renamed, so the write-ahead log, .pepper, .conf, .media and the rest go along.
  mkdir -p "$home"
  mv -T "$was/data" "$home/data"
  mv -T "$was/backups" "$home/backups"
  [ -z "$had_db" ] || [ -e "$home/data/netbox.sqlite" ] || stop_here "the database did not come along (is it a link?)"
  # Uploads and scripts are stored by name; data sources and settings may hold whole paths.
  [ -z "$copy" ] || python3 - "$was" "$home/backups/${copy##*/}" "$home/data/netbox.sqlite.conf" <<'PY' || echo "warning: could not look for paths into $was" >&2
import os, sqlite3, sys
old, copy, conf = sys.argv[1:]
for name, url in sqlite3.connect(copy).execute("SELECT name, source_url FROM core_datasource WHERE instr(source_url, ?1) OR instr(parameters, ?1)", (old,)):
    print(f"warning: the data source {name!r} still points into {old}: {url}; change it in the web interface")
if os.path.exists(conf):
    for n, line in enumerate(open(conf, errors="replace"), 1):
        if old in line and not line.lstrip().startswith("#"):
            print(f"warning: {conf} line {n} ({line.split('=')[0].strip()}) still points into {old}; change it there")
PY
elif systemctl --user --quiet is-active netboxx; then systemctl --user stop netboxx; fi

[ -z "$(ss -Hltn "sport = :$port")" ] || stop_here "port $port is in use"
mkdir -p "$home/app/bin" "$home/app/share"
cp --remove-destination "$new/bin/netboxx" "$home/app/bin/"
cp -r --remove-destination "$new/share/netboxx" "$home/app/share/"
[ -e "$home/data/netbox.sqlite" ] || NBX_ROOT="$home/app/share/netboxx" "$home/app/bin/netboxx" init "$home/data/netbox.sqlite"

wrote=yes
cat > "$unit" <<EOF
[Unit]
Description=netboxx on http://127.0.0.1:$port

[Service]
Environment=NBX_ROOT=$home/app/share/netboxx
ExecStart=$home/app/bin/netboxx serve $home/data/netbox.sqlite $port
Restart=on-failure
UMask=0077
NoNewPrivileges=yes
MemoryMax=2G
MemorySwapMax=0

[Install]
WantedBy=default.target
EOF
systemctl --user daemon-reload
systemctl --user enable --quiet netboxx
systemctl --user restart netboxx
answers=
for _ in $(seq 100); do
  if curl -fs --noproxy '*' -o /dev/null "http://127.0.0.1:$port/login/" && systemctl --user --quiet is-active netboxx; then answers=yes; break; fi
  sleep 0.1
done
[ -n "$answers" ] || stop_here "it did not start; see: journalctl --user -u netboxx"

if [ -n "$move" ]; then
  trap - EXIT HUP INT TERM
  # The new service answers, so the old program and its unit can go. Anything else in the old folder stays.
  rm -f "$was_unit"
  rm -rf "$was/app"
  rmdir "$was" 2>/dev/null || echo "left in place: $was"
  systemctl --user daemon-reload
  echo "moved from $was to $home; you will have to sign in again"
fi
echo "running at http://127.0.0.1:$port"
