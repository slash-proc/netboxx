#!/bin/sh
# What the container runs. Given a command, that command. Without one, the server on /etc/netboxx/netbox.sqlite:
# made at the first start, and copied into backups/ before another version of the program first serves it (the last five stay).
set -eu
umask 077
[ $# -eq 0 ] || exec "$@"
dir=/etc/netboxx
db=$dir/netbox.sqlite
version=$(cat /usr/local/share/netboxx.version)
[ -n "${NBX_ADMIN_PASSWORD:-}" ] || unset NBX_ADMIN_PASSWORD  # empty means none was given
[ -w "$dir" ] || { echo "$dir cannot be written by user $(id -u): a data folder must exist and belong to NETBOXX_USER" >&2; exit 1; }
mkdir -p "$dir/backups"  # "netboxx backup" wants the folder to be there
if [ ! -e "$db" ]; then
  # Under another name first, so that a start that was cut short does not leave half a database.
  rm -f "$db.new" "$db.new-wal" "$db.new-shm"
  said=$(netboxx init "$db.new")
  mv "$db.new" "$db"
  printf '%s\n' "$said" | sed 's/\.new$//'
elif [ "$(cat "$dir/program" 2>/dev/null || true)" != "$version" ]; then
  netboxx backup "$db" "$dir/backups/$(date +%Y-%m-%d-%H%M%S).sqlite"
  ls -1 "$dir/backups" | grep -E '^[0-9-]+\.sqlite$' | sort -r | tail -n +6 | while read -r old; do rm -rf "$dir/backups/$old" "$dir/backups/$old".*; done
fi
echo "$version" > "$dir/program"
exec netboxx serve "$db"
