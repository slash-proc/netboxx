#!/bin/sh
# Print pages of our server as administrator, on a throwaway copy of the demo data: tools/try.sh PORT /dcim/sites/2/ [...]
# BINARY picks the program, DATA the database to copy.
set -eu
cd "$(dirname "$0")/.."
port=${1:?usage: tools/try.sh PORT /path [...]}; shift
[ -e "${DATA:-reference/demo.sqlite}" ] || { echo "$0: no database to copy: set DATA, or make reference/demo.sqlite with tools/import_reference.py" >&2; exit 2; }
dir=$(mktemp -d); trap 'kill $server 2>/dev/null || true; rm -rf "$dir"' EXIT
cp "${DATA:-reference/demo.sqlite}" "$dir/d.sqlite"
export NBX_ADMIN_PASSWORD=Only-For-This-Check-1
binary=${BINARY:-build/dev/netbox-cxx}
"$binary" password "$dir/d.sqlite" admin > /dev/null
"$binary" serve "$dir/d.sqlite" "$port" >&2 & server=$!
for _ in $(seq 100); do curl -s -o /dev/null "http://127.0.0.1:$port/login/" && break; sleep 0.1; done
curl -s -o /dev/null -c "$dir/jar" --data-urlencode "password=$NBX_ADMIN_PASSWORD" -d username=admin "http://127.0.0.1:$port/login/"
for path; do echo "== $path"; curl -s -g -b "$dir/jar" -w '\n-- %{http_code} %{content_type} %{time_total}s\n' "http://127.0.0.1:$port$path"; done
