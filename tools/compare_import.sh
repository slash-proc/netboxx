#!/bin/sh
# compare_import.py with our server on an empty database. The reference must be running (dev/netbox-ref/ref.sh up, then demo).
set -eu
cd "$(dirname "$0")/.."
[ -e dev/netbox-ref/.env ] || { echo "$0: needs the reference NetBox; see dev/netbox-ref/ref.sh" >&2; exit 2; }
dir=$(mktemp -d)
port=${PORT:-8002}  # 8001 is the one of compare_bulk.sh; PORT=8002 for another run
export NBX_ADMIN_PASSWORD=Only-For-This-Check-1 NBX_ROOT=$PWD
"${BINARY:-build/bin/netbox-cxx}" init "$dir/empty.sqlite" > /dev/null
"${BINARY:-build/bin/netbox-cxx}" serve "$dir/empty.sqlite" "$port" > "$dir/log" 2>&1 & server=$!
trap 'kill $server' EXIT
for _ in $(seq 100); do curl -s -o /dev/null http://127.0.0.1:$port/login/ && break; sleep 0.1; done
python3 tools/compare_import.py --port "$port" "$@"
