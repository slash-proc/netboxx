#!/bin/sh
# Regenerate spec/netbox.json and spec/connections.json from the running reference stack (dev/netbox-ref/ref.sh up).
# Usage figures reflect whatever data is loaded. The other files in spec/ come from the other tools/introspect_*.py and *_spec.py.
set -eu
cd "$(dirname "$0")/.."
[ -e dev/netbox-ref/.env ] || { echo "$0: needs the reference NetBox; see dev/netbox-ref/ref.sh" >&2; exit 2; }
mkdir -p spec
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
dump() {
  docker compose -f dev/netbox-ref/compose.yaml exec -T netbox /opt/netbox/venv/bin/python - < "tools/$1" > "$tmp/$2" 2> "$tmp/$2.log" &&
    python3 -m json.tool "$tmp/$2" /dev/null || { tail -20 "$tmp/$2.log" >&2; return 1; }
}
dump introspect.py netbox.json & a=$!
dump introspect_connections.py connections.json & b=$!
wait $a; wait $b
cp "$tmp"/*.json spec/
chmod 644 spec/*.json
