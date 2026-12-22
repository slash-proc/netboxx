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

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release > /dev/null
ninja -C build netbox-cxx
mkdir -p "$home/data" "$(dirname "$unit")"
if systemctl --user --quiet is-active netbox-cxx; then systemctl --user stop netbox-cxx; fi
if [ -n "$(ss -Hltn "sport = :$port")" ]; then echo "port $port is in use" >&2; exit 1; fi
cmake --install build --prefix "$home/app" --strip > /dev/null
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

[Install]
WantedBy=default.target
EOF
systemctl --user daemon-reload
systemctl --user enable --quiet netbox-cxx
systemctl --user restart netbox-cxx
for _ in $(seq 50); do curl -fs -o /dev/null "http://127.0.0.1:$port/login/" && { echo "running at http://127.0.0.1:$port"; exit 0; }; sleep 0.1; done
echo "it did not start; see: journalctl --user -u netbox-cxx" >&2
exit 1
