#!/bin/sh
# Start our server on a copy of the demo data, compare its API with the reference NetBox's recorded answers, and load every page.
set -u
cd "$(dirname "$0")/.."
[ -e reference/demo.sqlite ] || { echo "$0: reference/demo.sqlite is missing: it is data from the reference NetBox (dev/netbox-ref/ref.sh, tools/import_reference.py), not part of the repository" >&2; exit 2; }
binary=${BINARY:-build/netbox-cxx}
port=8001
dir=$(mktemp -d)
cp reference/demo.sqlite "$dir/demo.sqlite"
export NBX_ADMIN_PASSWORD=Only-For-This-Check-1
"$binary" password "$dir/demo.sqlite" admin
"$binary" serve "$dir/demo.sqlite" $port > "$dir/log" 2>&1 & server=$!
trap 'kill $server 2>/dev/null; rm -rf "$dir"' EXIT
for _ in $(seq 100); do curl -s -o /dev/null http://127.0.0.1:$port/login/ && break; sleep 0.1; done
python3 tools/check_pages.py $port > "$dir/pages" & pages=$!
python3 tools/compare_api.py --port $port "$@"; api=$?
wait $pages; pages=$?
cat "$dir/pages"
grep -v '^http://127' "$dir/log" | sort | uniq -c | sort -rn | head -15
[ $api = 0 ] && [ $pages = 0 ]
