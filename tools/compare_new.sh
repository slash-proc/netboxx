#!/bin/sh
# compare_new.py: objects of the types without demo rows, made in our server (an empty database) and imported into the reference.
# The reference is written to, so the run holds its lock and deletes what it made there.
set -eu
cd "$(dirname "$0")/.."
[ -e dev/netbox-ref/.env ] || { echo "$0: needs the reference NetBox; see dev/netbox-ref/ref.sh" >&2; exit 2; }
dir=$(mktemp -d)
port=${PORT:-8002}  # 8001 is the one of compare_bulk.sh; PORT=8002 for another run
export NBX_ADMIN_PASSWORD=Only-For-This-Check-1 NBX_ROOT=$PWD
build/bin/netbox-cxx init "$dir/empty.sqlite" > /dev/null
build/bin/netbox-cxx serve "$dir/empty.sqlite" "$port" > "$dir/log" 2>&1 & server=$!
trap 'kill $server' EXIT
for _ in $(seq 100); do curl -s -o /dev/null http://127.0.0.1:$port/login/ && break; sleep 0.1; done
flock reference/ref.lock python3 tools/compare_new.py --port "$port" "$@"
