# netboxx

Formerly netbox-cxx; `tools/install.sh` moves an installation of that name over, data included.

**netboxx** is an independent C++23 port of [NetBox](https://github.com/netbox-community/netbox), tracking **NetBox 4.7.7** as a single native binary backed by an embedded SQLite database.

Like NetBox, it is a source of truth for network infrastructure: DCIM (sites, racks, devices, cables, interfaces, power, cooling), IPAM (aggregates, prefixes, IP addresses, VRFs, VLANs, ASNs), circuits, VPNs, virtualization, wireless, tenancy, and change tracking. It runs without PostgreSQL or Redis, and needs Python only if you switch on custom scripts.

> [!NOTE]
> `netboxx` is an independent project derived from NetBox definitions and is not affiliated with or endorsed by the NetBox project.

## Features

- **Web UI**: its own interface, rendered on the server (Inja templates and HTMX), dark and light. Lists with filters, saved filters and chosen columns; add, edit, clone, quick add; bulk edit, rename and delete; import from CSV, JSON and YAML; export as CSV, or YAML for device and module types; global search; rack elevations and cable traces; journal, image attachments, contacts, bookmarks, notifications; a dashboard each person can arrange.
- **REST API**: NetBox's API below `/api/`, with its filters, ordering, pagination, brief form, bulk operations, `ETag` headers, available prefixes, addresses and VLANs, cable tracing, token provisioning, and an OpenAPI schema at `/api/schema/`.
- **Accounts and permissions**: object permissions with constraints, groups, v1 and v2 API tokens, password hashes as in NetBox 4.7 (PBKDF2-SHA256, 1,500,000 iterations). Sign-in with a local password, LDAP or Active Directory, OpenID Connect, GitHub, or a reverse proxy.
- **History**: change log, and configuration revisions you can go back to.
- **Automation**: event rules with webhooks, notifications and scripts; config contexts; config and export templates in a built-in Jinja; data sources from a local folder, Git or Amazon S3; background jobs; custom fields, links and validation rules; Prometheus metrics.
- **Custom scripts and reports** in Python, run in a process of their own. Off by default.
- **[Plugins](#plugins)** in Luau. Topology views, a map of devices and their cables, comes with the program.

### Not included

GraphQL, SAML, databases other than SQLite, and languages other than English. NetBox's Python plugins do not run. There is no import of an existing NetBox database; objects can be moved with the API or CSV.

See [Differences from NetBox](#differences-from-netbox) for the smaller ones.

## Requirements

- A C and C++23 compiler (developed with GCC 15), CMake 3.25 or newer with Make or Ninja, OpenSSL with its headers
- Python 3 at build time, because CMake looks for it to set up the tests
- Internet access for the first configure: CMake fetches SQLite 3.55.0, `nlohmann/json` 3.12.0, `inja` 3.5.0, `cpp-httplib` 0.72.0 and Luau 0.751 and checks their checksums
- When running: `git` for data sources from Git, Python 3 for custom scripts

Developed and tested on Linux.

## Build and start

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4 --target netboxx
./build/netboxx init netbox.sqlite
./build/netboxx serve netbox.sqlite 8001
```

`init` creates the administrator `admin` and prints a made-up password, or uses the one in `NBX_ADMIN_PASSWORD`. Then open `http://127.0.0.1:8001/`.

`cmake --install build --prefix /usr/local` installs the binary and the files it needs.

### As a service for yourself

```sh
tools/install.sh 8080
```

This builds, installs to `~/.local/share/netboxx/` and starts a `systemd --user` service. Run it again to update: your data stays, and a copy is saved first (the last five are kept). It also needs Ninja, and waits until 12 GB of memory are free, because it builds with limits that keep the computer usable.

## Running it

```text
netboxx init <database> [name]                 make a new database with an administrator
netboxx serve <database> [port] [settings]     start the server
netboxx backup <database> <file>               copy all the files below, also while the server runs
netboxx password <database> <user>             set a new password
netboxx script <database> <file> <class> ...   run a custom script
netboxx                                        list all commands and server settings
```

| File | |
|---|---|
| `netbox.sqlite` | The database |
| `netbox.sqlite.pepper` | Belongs to the database: without it, v2 API tokens stop working |
| `netbox.sqlite.conf` | Server settings, optional |
| `netbox.sqlite.media` | Uploaded files |
| `netbox.sqlite.scripts` | Uploaded scripts |
| `netbox.sqlite.validators` | Your own validation classes |
| `netbox.sqlite.plugins` | Your own plugins |

Server settings are lines of `name = value` in the `.conf` file, or variables such as `NBX_LISTEN`; the `sso_` and `plugin_` settings go in the file only. They are read at the start. Everything else is in the web UI under Admin → Configuration History.

`NBX_ROOT` names the folder with `web/`, `spec/`, `generated/`, `python/` and `plugins/`, if the program does not find it by itself.

**Opening it to others:** by default only the computer it runs on can reach the server. Put a proxy that speaks HTTPS in front and set `allowed_hosts`, `trusted_proxies` and `https`.

## LDAP and Active Directory

The login page asks LDAP first, then checks the local password, so a local administrator still gets in when the LDAP server is down. Groups are named by their short name (`cn`).

OpenLDAP:

```ini
ldap_uri = ldaps://ldap.example.org
ldap_ca_file = /etc/ssl/certs/example-ca.pem
ldap_bind_dn = cn=netbox,dc=example,dc=org
ldap_bind_password = SECRET
ldap_user_search_base = ou=people,dc=example,dc=org
ldap_user_filter = (uid=%(user)s)
ldap_group_search_base = ou=groups,dc=example,dc=org
ldap_group_type = groupOfNames
ldap_require_group = netbox-users
ldap_superuser_group = netbox-admins
ldap_mirror_groups = on
```

Active Directory:

```ini
ldap_uri = ldaps://dc1.example.com ldaps://dc2.example.com
ldap_bind_dn = CN=netbox,OU=Services,DC=example,DC=com
ldap_bind_password = SECRET
ldap_user_search_base = DC=example,DC=com
ldap_user_filter = (sAMAccountName=%(user)s)
ldap_group_search_base = DC=example,DC=com
ldap_group_type = nested
ldap_active_group = netbox-active
```

- `ldap_group_type` is `groupOfNames`, `groupOfUniqueNames`, `posixGroup`, or `nested`, which also follows groups inside groups.
- Plain `ldap://` is refused unless the server is this computer, `ldap_start_tls = on` is set, or `ldap_allow_plain = on`.
- New accounts are created unless `ldap_create_users = off`. An account that has a local password is never taken over.

Tested against OpenLDAP, not against a real Active Directory.

## Single sign-on

Each provider is a block of lines in the settings file; the name (here `company`) is yours to choose:

```ini
public_url = https://netbox.example.com
sso_company_kind = keycloak
sso_company_issuer = https://sso.example.com/realms/main
sso_company_client_id = netbox
sso_company_client_secret = SECRET
sso_company_title = Company
```

Register `https://netbox.example.com/oauth/complete/company/` as the return address with the provider.

| Kind | Also needs |
|---|---|
| `keycloak`, `okta`, `oidc` (any other OpenID Connect provider) | `_issuer` |
| `microsoft-entra-id` | `_tenant`, the directory ID |
| `google`, `github` | nothing |

- New accounts are created unless `oidc_create_users = off`. `sso_link_existing = username` or `email` links existing accounts; it is off by default.
- With `remote_auth_group_sync = on`, the provider's groups replace the account's groups, and members of `remote_auth_superuser_groups` are administrators.
- `login_form_hidden = on` hides the password form; `/login/?local=1` still shows it.

Tested against Keycloak. The others follow the same code but have not been tried with real accounts.

For a proxy that signs people in, see the `remote_auth` settings.

## Plugins

A plugin is a folder of YAML, [Luau](https://luau.org) and templates that adds object types, pages, API addresses, panels and rules on saving. Topology views comes with the program; see [its README](plugins/netbox_topology_views/README.md).

Name the plugins in the settings file and restart. Settings of a plugin are lines `plugin_NAME_KEY`:

```ini
plugins = netbox_topology_views
plugin_netbox_topology_views_allow_coordinates_saving = on
```

Your own go in `netbox.sqlite.plugins/NAME/`. Administrators find those that are on under Plugins in the Admin menu and at `/api/plugins/installed-plugins/`.

A plugin's Luau code reaches only the types it names, with the rights of the person using it, and has 5 seconds and 128 MB a call. Its scripts for the browser can do whatever the signed-in person can, so install only plugins you trust. NetBox's Python plugins do not run here.

How to write one, with an example: [docs/plugins.md](docs/plugins.md).

## Custom scripts, reports and validation

Set `scripts = on` and restart.

> [!WARNING]
> Whoever may upload a script can run any code as the user the server runs as. Give that right only to people you trust.

Scripts are written as for NetBox (`from extras.scripts import Script`) and run from the web UI, the API, a schedule, an event rule or the command line. Each runs in a separate process with the rights of the person who started it, for at most `script_time_limit` seconds (300) and `script_memory` MB (1024). Without "commit", every change is undone at the end. While a script is changing data, other people's saves wait, and after five seconds are told to try again.

They work with a stand-in for Django's models, not with Django itself:

| | |
|---|---|
| Works | `filter`, `exclude`, `Q`, `order_by`, `get`, `first`, `count`, `exists`, `values`, `values_list`, slices, `create`, `get_or_create`, `bulk_create`, `save`, `update`, `delete`, related objects such as `device.site.name`, `*.choices` classes, script variables, the log |
| Missing | Reverse relations such as `site.devices`, `.all()` on many-to-many fields, `F`, `aggregate`, `annotate`, raw SQL, `last()` without `order_by()`, custom fields through `.cf`, filtering, ordering, `update` or `delete` on a slice, `distinct("field")` |

A script that uses something missing stops with an error that names it, and its changes are undone.

`CUSTOM_VALIDATORS` and `PROTECTION_RULES` take NetBox's rules. With `scripts = on` they also take `module.ClassName` from `netbox.sqlite.validators/module.py`. If such a class fails or takes longer than two seconds, the change is refused.

## API

```sh
curl -H "Authorization: Bearer nbt_KEY.TOKEN" http://127.0.0.1:8001/api/dcim/devices/
```

## Differences from NetBox

- **Filters:** a value that makes no sense is refused with an error; NetBox ignores some of them.
- **Regular expressions** in filters and conditions have no back-references.
- **Rights:** in the web UI only administrators change the members of a group, and the rules that protect administrator accounts are stricter.
- **Settings without a counterpart:** `BASE_PATH`, CORS, `HTTP_PROXIES`, `FIELD_CHOICES`, `JINJA_FILTERS`, `DEFAULT_DASHBOARD`, Sentry, and retries of webhooks.

## Development

```sh
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

| | |
|---|---|
| `src/core` | Database, queries, permissions, rules, serialization, sign-in |
| `src/circuits`, `src/dcim`, `src/ipam`, `src/extras` | What is special about each area |
| `src/web`, `web/` | Pages, REST API, templates, styles |
| `src/plugins` | Plugins: their types, and running their Luau code |
| `plugins/` | The plugins that come with the program |
| `docs/` | How to write a plugin |
| `python/` | What custom scripts import |
| `spec/`, `generated/` | NetBox's definitions, and the C++ and SQL that `tools/generate.py` makes from them |
| `tests/` | Unit tests and tests over HTTP; `browser_*.py` and `real_*.py` need a browser or Docker and run by hand |
| `tools/` | Building, installing, and comparing with the original |
| `dev/netbox-ref/` | The original NetBox 4.7.7 in Docker, for comparison |

`tools/build.sh` builds and tests within limits on memory and processor cores, here or on a second computer; its first lines explain it.

## License

`netboxx` is licensed under the **GNU Affero General Public License v3.0 (AGPL-3.0)**, see [LICENSE](LICENSE).

Portions derived from NetBox, including the definitions and generated files under `spec/` and `generated/`, remain subject to the **Apache License 2.0**, see [LICENSE-APACHE](LICENSE-APACHE) and [NOTICE](NOTICE).
