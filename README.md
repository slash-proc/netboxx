# netbox-cxx

**netbox-cxx** is an independent C++23 port of [NetBox](https://github.com/netbox-community/netbox), tracking **NetBox 4.7.7** as a single native binary backed by an embedded SQLite database.

Like NetBox, `netbox-cxx` is designed to serve as a source of truth for modeling and documenting network infrastructure—covering DCIM (sites, racks, devices, cables, interfaces, power, cooling), IPAM (aggregates, prefixes, IP addresses, VRFs, VLANs, ASNs), circuits, VPNs, virtualization, wireless, tenancy, and change tracking—without requiring Python, PostgreSQL, or Redis.

> [!NOTE]
> `netbox-cxx` is an independent project derived from NetBox definitions and is not affiliated with or endorsed by the NetBox project.

## Features

`netbox-cxx` generates its SQLite schema and static catalog of **196 models**, **125 menu items**, **331 API routes**, and **1,523 UI routes** across 13 NetBox apps (`account`, `auth`, `circuits`, `contenttypes`, `core`, `dcim`, `extras`, `ipam`, `tenancy`, `users`, `virtualization`, `vpn`, `wireless`) directly from NetBox model and route specifications (`spec/` -> `generated/`).

### Implemented Core Capabilities

- **Web UI**: Server-rendered HTML interface (Inja templates + HTMX) with global search (`/search/`), object list/detail/add/edit/delete pages, live relation pickers (`/pick/`), dark/light theme toggle, site banners, maintenance mode, configuration revisions (`/core/config-revisions/`), and per-user account/password/token management (`/user/`).
- **REST API**: JSON API under `/api/` and `/api/status/`, supporting pagination (`limit`, `offset`), filtering, `ordering`, `brief` representations, `ETag` headers, single and bulk create/update/patch/delete, cable path tracing (`/trace/`), and token provisioning (`/api/users/tokens/provision/`).
- **Authentication & Permissions**: PBKDF2-HMAC-SHA256 password hashing (1,500,000 iterations, matching NetBox 4.7), cookie-backed web sessions, NetBox v1 and v2 (`nbt_<key>.<secret>`) API tokens with write flags and `allowed_ips` restrictions, and object-level permissions (`users.objectpermission`).
- **Domain Rules & Validation**:
  - **IPAM**: Prefix/IP/range/aggregate containment, normalization, and overlap/uniqueness checks.
  - **DCIM**: Device bays, module bays, rack placement, cable termination rules, interface/path moves, and multi-hop cable tracing.
  - **Audit & Events**: Object change logging (`/core/changelog/`), event rules, and webhook/HMAC event delivery.

### Out of Scope & Unimplemented Areas

- **Out of scope by design**: GraphQL, plugins, and user-supplied Python scripts/reports (`extras.script`, `extras.scriptmodule`).
- **Stubbed extension points** (registered in `src/web/parts.cpp` as placeholders, not yet implemented): bulk CSV import/export, IPAM available-prefix/IP endpoints, OpenAPI schema endpoint, export template rendering, data source syncing, rack elevations, device extra tabs, media attachments, personal saved views, and system status pages.

## Requirements

- C++23 compiler (GCC or Clang)
- CMake >= 3.25
- OpenSSL (`Crypto` and `SSL`)
- POSIX threads (`Threads`)
- Python 3 (for the test suite and code generation scripts)
- Internet access on first configure (CMake fetches SQLite 3.55.0, `nlohmann/json` v3.12.0, `pantor/inja` v3.5.0, and `yhirose/cpp-httplib` v0.72.0 with checksum verification)

## Building from Source

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

You can also install the binary and runtime assets (`spec/`, `generated/schema.sql`, `web/`):

```sh
cmake --install build --prefix /usr/local
```

## Quick Start

Initialize a new SQLite database (creates an initial superuser named `admin`; set `NBX_ADMIN_PASSWORD` to choose the password, or omit it to generate a random one):

```sh
./build/netbox-cxx init netbox.sqlite
```

Start the web and API server (default port is `8001`):

```sh
./build/netbox-cxx serve netbox.sqlite 8001
```

Then open `http://127.0.0.1:8001/` in your browser.

### CLI Usage

```text
netbox-cxx init <database> [admin name]
netbox-cxx password <database> <user>
netbox-cxx serve <database> [port]
netbox-cxx menu
netbox-cxx models
netbox-cxx model <app.name>
```

- `NBX_ROOT` overrides the directory containing `spec/`, `generated/schema.sql`, and `web/` (defaults to `.` when run from the source tree, or `<prefix>/share/netbox-cxx` for an installed binary).
- `NBX_ADMIN_PASSWORD` supplies the password non-interactively for `init` and `password`.
- `tools/install.sh [port]` builds, installs to `~/.local/share/netbox-cxx/`, initializes a database if needed, and sets up a `systemd --user` service (`netbox-cxx.service`).

## Testing & Development

Run the test suite with CTest:

```sh
ctest --test-dir build --output-on-failure
```

### Repository Layout

- `src/` — Core engine (`core/`), domain rules (`circuits/`, `dcim/`, `extras/`, `ipam/`), web UI and REST API (`web/`), and CLI entry point (`main.cpp`).
- `spec/` — Extracted NetBox model, connection, and initial data specifications.
- `generated/` — C++ model/route metadata and SQLite DDL generated by `tools/generate.py`.
- `web/` — Inja HTML templates and static CSS/JS assets.
- `tests/` — C++ and Python unit/integration tests.
- `tools/` — Code generation (`generate.py`), spec introspection, reference comparison scripts (`compare_*.py`), and install helpers.
- `dev/netbox-ref/` — Local Docker Compose setup for running an upstream NetBox `v4.7.7` reference instance for spec extraction and parity testing.

## License & Notice

`netbox-cxx` is licensed under the **GNU Affero General Public License v3.0 (AGPL-3.0)** — see [LICENSE](LICENSE).

Portions derived from upstream NetBox (including definitions and generated files under `spec/` and `generated/`) remain subject to the **Apache License 2.0** — see [LICENSE-APACHE](LICENSE-APACHE) and [NOTICE](NOTICE) for full attribution details.
