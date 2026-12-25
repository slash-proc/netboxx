#!/bin/sh
# compare_bulk.py with our server on a copy of the demo data. The reference must be running (dev/netbox-ref/ref.sh up, then demo).
set -eu
cd "$(dirname "$0")/.."
[ -e reference/demo.sqlite ] || { echo "$0: reference/demo.sqlite is missing: it is data from the reference NetBox (dev/netbox-ref/ref.sh, tools/import_reference.py), not part of the repository" >&2; exit 2; }
dir=$(mktemp -d)
cp reference/demo.sqlite "$dir/demo.sqlite"
port=${PORT:-8001}  # 8001 unless taken; PORT=8002 for another run
export NBX_ADMIN_PASSWORD=Only-For-This-Check-1 NBX_ROOT=$PWD
"${BINARY:-build/bin/netbox-cxx}" password "$dir/demo.sqlite" admin > /dev/null
"${BINARY:-build/bin/netbox-cxx}" serve "$dir/demo.sqlite" "$port" > "$dir/log" 2>&1 & server=$!
trap 'kill $server' EXIT
for _ in $(seq 100); do curl -s -o /dev/null http://127.0.0.1:$port/login/ && break; sleep 0.1; done
python3 tools/compare_bulk.py --port "$port" "$@"
