#!/bin/sh
# Single reference NetBox stack (compose project "netbox-ref").
#   ref.sh up      start it, or reuse the one already running
#   ref.sh down    remove containers, network and data volume (images are kept)
#   ref.sh demo    replace the database with NetBox's official demo data (admin password stays the one in .env)
#   ref.sh status
# Passwords and keys are in .env beside this file, which is not in the repository. Make it with four lines of your own:
# DB_PASSWORD=, SECRET_KEY= (50 characters or more), API_TOKEN_PEPPER= (50 or more), ADMIN_PASSWORD=
set -eu
cd "$(dirname "$0")"
[ -e .env ] || { echo "$0: $PWD/.env is missing; the top of this script says what goes in it" >&2; exit 2; }
case "${1:-}" in
  up)     docker compose up -d ;;
  down)   docker compose down -v --remove-orphans ;;
  demo)
    dump=$(mktemp); trap 'rm -f "$dump"' EXIT
    curl -sSfL -o "$dump" https://raw.githubusercontent.com/netbox-community/netbox-demo-data/master/sql/netbox-demo-v4.7.sql
    docker compose stop -t 5 netbox
    docker compose exec -T postgres dropdb -U netbox --force netbox
    docker compose exec -T postgres createdb -U netbox netbox
    # The dump assumes a "postgres" role this image lacks, and clears search_path, which hides ltree's operators
    # from trigger definitions.
    sed -e '/^ALTER SCHEMA public OWNER TO postgres;/d' \
        -e "s/set_config('search_path', '', false)/set_config('search_path', 'public', false)/" "$dump" |
      docker compose exec -T postgres psql -q -v ON_ERROR_STOP=1 -U netbox netbox >/dev/null
    docker compose exec -T redis valkey-cli flushall >/dev/null
    docker compose start netbox
    docker compose exec -T netbox /opt/netbox/venv/bin/python /opt/netbox/netbox/manage.py shell -c '
import os
from users.models import User
u, _ = User.objects.get_or_create(username="admin")
u.is_active = u.is_superuser = True
u.set_password(os.environ["SUPERUSER_PASSWORD"])
u.save()' ;;
  status) docker compose ps ;;
  *)      echo "usage: $0 up|down|demo|status" >&2; exit 2 ;;
esac
