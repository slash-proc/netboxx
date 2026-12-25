#!/bin/sh
# Install (or update) a personal instance that starts by itself: tools/install.sh [port]
# Program: ~/.local/share/netbox-cxx/app   Data: ~/.local/share/netbox-cxx/data   Service: netbox-cxx (systemd --user)
# Running it again updates the program and keeps the data.
set -eu
umask 077
cd "$(dirname "$0")/.."
port=${1:-8080}
home=${XDG_DATA_HOME:-$HOME/.local/share}/netbox-cxx
unit=${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user/netbox-cxx.service

# Through the coordinator, so the computer stays usable meanwhile. WHERE=laptop builds here.
tools/build.sh release
new=$PWD/build/stage
mkdir -p "$home/data" "$home/backups" "$(dirname "$unit")"
# A copy from before every update; the last five are kept.
if [ -e "$home/data/netbox.sqlite" ]; then
  copy="$home/backups/$(date +%Y-%m-%d-%H%M%S).sqlite"
  NBX_ROOT="$new/share/netbox-cxx" "$new/bin/netbox-cxx" backup "$home/data/netbox.sqlite" "$copy"
  ls -1 "$home/backups" | grep -E '^[0-9-]+\.sqlite$' | sort -r | tail -n +6 | while read -r old; do rm -rf "$home/backups/$old" "$home/backups/$old.pepper" "$home/backups/$old.conf" "$home/backups/$old.media" "$home/backups/$old.scripts" "$home/backups/$old.validators" "$home/backups/$old.plugins"; done
  echo "saved a copy: $copy"
fi
if systemctl --user --quiet is-active netbox-cxx; then systemctl --user stop netbox-cxx; fi
if [ -n "$(ss -Hltn "sport = :$port")" ]; then echo "port $port is in use" >&2; exit 1; fi
mkdir -p "$home/app"
cp -r --remove-destination "$new/." "$home/app/"
[ -e "$home/data/netbox.sqlite" ] || NBX_ROOT="$home/app/share/netbox-cxx" "$home/app/bin/netbox-cxx" init "$home/data/netbox.sqlite"

cat > "$unit" <<EOF
[Unit]
Description=netbox-cxx on http://127.0.0.1:$port

[Service]
Environment=NBX_ROOT=$home/app/share/netbox-cxx
ExecStart=$home/app/bin/netbox-cxx serve $home/data/netbox.sqlite $port
Restart=on-failure
UMask=0077
NoNewPrivileges=yes
MemoryMax=2G
MemorySwapMax=0

[Install]
WantedBy=default.target
EOF
systemctl --user daemon-reload
systemctl --user enable --quiet netbox-cxx
systemctl --user restart netbox-cxx
for _ in $(seq 50); do curl -fs -o /dev/null "http://127.0.0.1:$port/login/" && { echo "running at http://127.0.0.1:$port"; exit 0; }; sleep 0.1; done
echo "it did not start; see: journalctl --user -u netbox-cxx" >&2
exit 1
