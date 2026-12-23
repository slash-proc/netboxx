"""Login through a reverse proxy (remote_auth): the header counts only from trusted proxies, refused values, accounts, groups, CSRF."""
import http.client, json, os, re, sqlite3, sys, web
from web import same, yes

SET = set()


def setting(values):
    """Starts the next server with these settings only."""
    for k in SET:
        os.environ.pop(k, None)
    SET.clear()
    for k, v in values.items():
        SET.add("NBX_" + k.upper())
        os.environ["NBX_" + k.upper()] = v


def send(port, path, headers=(), source="127.0.0.1", method="GET", body=None):
    """One request as a client or a proxy sends it: (status, [(name, value)], text). Source is the address it connects from."""
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=30, source_address=(source, 0))
    conn.putrequest(method, path, skip_host=True, skip_accept_encoding=True)
    conn.putheader("Host", f"127.0.0.1:{port}")
    conn.putheader("Content-Length", str(len(body or b"")))
    for name, value in headers:
        conn.putheader(name, value)
    conn.endheaders(body)
    r = conn.getresponse()
    text = r.read().decode(errors="replace")
    conn.close()
    return r.status, r.getheaders(), text


def cookie_of(headers):
    """The session cookie a response sets, as name=value; "" when there is none."""
    for name, value in headers:
        if name.lower() == "set-cookie" and "=" in value:
            return value.split(";")[0]
    return ""


def location_of(headers):
    return next((v for k, v in headers if k.lower() == "location"), "")


def users(s):
    return {u["username"]: u for u in s.api("GET", "/api/users/users/?limit=500")[1]["results"]}


def superuser(s, name):
    """Read from the database: the API does not show this flag."""
    row = sqlite3.connect(s.db).execute("SELECT is_superuser FROM users_user WHERE username = ?1", (name,)).fetchone()
    return row is not None and row[0] == 1


LOGGED = [r"^ignored the user header from ", r"^refused the user header from ", r"^group .* from the proxy does not exist$"]


setting({"remote_auth": "on", "remote_auth_auto_create": "on", "remote_auth_group_sync": "on", "remote_auth_auto_create_groups": "on",
         "remote_auth_superuser_groups": "Admins"})
with web.Site(sys.argv[1]) as s:
    s.expected_log = LOGGED
    port = s.port
    # A trusted proxy names alice: she gets an account and a session.
    status, headers, text = send(port, "/", [("Remote-User", "alice")])
    same(status, 200, "trusted proxy: the page opens for the named user")
    yes("alice" in text, "trusted proxy: the page shows the named user")
    alice = cookie_of(headers)
    yes(alice, "trusted proxy: a session cookie is set")
    same(send(port, "/", [("Cookie", alice), ("Remote-User", "alice")])[0], 200, "same name with its cookie: still signed in")
    same(superuser(s, "alice"), False, "new account: not an administrator")

    # Only the address that connects counts: a forged forwarding header from elsewhere is ignored.
    status, headers, _ = send(port, "/", [("Remote-User", "mallory"), ("X-Forwarded-For", "127.0.0.1")], source="127.0.0.2")
    same(status, 303, "untrusted address with X-Forwarded-For: header ignored")
    yes(location_of(headers).startswith("/login/"), "untrusted address: asked to sign in")
    yes("mallory" not in users(s), "untrusted address: no account made")

    # A header sent twice, empty, too long or with a control character is refused, not guessed at.
    same(send(port, "/", [("Remote-User", "bob"), ("Remote-User", "carol")])[0], 403, "header sent twice: refused")
    same(send(port, "/", [("Remote-User", "")])[0], 403, "empty header: refused")
    yes(send(port, "/", [("Remote-User", "bob\x7fx")])[0] in (400, 403), "header with a control character: refused")
    same(send(port, "/", [("Remote-User", "b" * 151)])[0], 403, "header longer than 150 characters: refused")
    yes("carol" not in users(s), "refused header: no account made")

    # The session follows the name: alice's cookie stops working once the proxy names bob.
    _, headers, _ = send(port, "/", [("Cookie", alice), ("Remote-User", "bob")])
    bob = cookie_of(headers)
    yes(bob and bob != alice, "other name: a new session replaces the old one")
    same(send(port, "/", [("Cookie", alice)])[0], 303, "old cookie without the header: asked to sign in")

    # Groups follow the header, and only the superuser groups make an administrator.
    send(port, "/", [("Remote-User", "bob"), ("Remote-User-Group", "Viewers|Staff")])
    same(superuser(s, "bob"), False, "groups without a superuser group: not an administrator")
    send(port, "/", [("Remote-User", "bob"), ("Remote-User-Group", "Admins")])
    same(superuser(s, "bob"), True, "superuser group in the header: administrator")
    send(port, "/", [("Remote-User", "bob"), ("Remote-User-Group", "Viewers")])
    same(superuser(s, "bob"), False, "superuser group gone from the header: no longer administrator")

    # Changing requests need the session's token: the header alone is refused as CSRF.
    same(send(port, "/api/dcim/sites/", [("Remote-User", "bob"), ("Content-Type", "application/json")], method="POST", body=b"{}")[0], 403,
         "API write with the header only: refused")
    _, headers, text = send(port, "/", [("Cookie", bob), ("Remote-User", "bob")])
    token = re.search(r'name="csrf" value="([^"]+)', text)
    yes(token, "a page carries the session's token")
    status, _, text = send(port, "/api/dcim/sites/", [("Cookie", bob), ("Remote-User", "bob"), ("X-CSRFToken", token[1] if token else ""),
                                                      ("Content-Type", "application/json")], method="POST", body=b"{}")
    yes("CSRF" not in text, "API write with the session's token: not refused as CSRF")
    same(json.loads(send(port, "/api/users/config/", [("Remote-User", "bob")])[2]), {}, "API: reading with the header is reading as that user")
    _, headers, text = send(port, "/", [("Remote-User", "bob"), ("Remote-User-Group", "Admins")])
    chief, token = cookie_of(headers), re.search(r'name="csrf" value="([^"]+)', text)[1]
    write = lambda name, *more: send(port, "/api/dcim/sites/", [("Remote-User", "bob"), ("Remote-User-Group", "Admins"), ("Content-Type", "application/json"), *more],
                                     method="POST", body=json.dumps({"name": name, "slug": name}).encode())[0]
    same(write("rome"), 403, "API: an administrator's write with the headers alone is refused")
    same(write("rome", ("Cookie", chief)), 403, "nor with the cookie alone")
    same(write("rome", ("Cookie", chief), ("X-CSRFToken", token)), 201, "with the session's token it is done")

    # Inactive accounts are refused; API tokens and the normal sign-in keep working.
    s.api("PATCH", "/api/users/users/" + str(users(s)["bob"]["id"]) + "/", {"is_active": False})
    same(send(port, "/", [("Remote-User", "bob")])[0], 403, "inactive account named by the proxy: refused")
    s.api("PATCH", "/api/users/users/" + str(users(s)["bob"]["id"]) + "/", {"is_active": True})
    made = s.api("POST", "/api/users/tokens/", {"user": 1})[1]
    yes(made.get("token"), "an API token can be made")
    auth = f"Bearer nbt_{made['key']}.{made['token']}"
    same(send(port, "/api/status/", [("Authorization", auth), ("Remote-User", "mallory")], source="127.0.0.2")[0], 200,
         "API token: works, header from elsewhere ignored")
    status, headers, _ = send(port, "/login/", [("Content-Type", "application/x-www-form-urlencoded")], method="POST",
                              body=f"username=admin&password={web.PASSWORD}&next=/".encode())
    same(status, 303, "the normal sign-in still works")

yes("ignored the user header from 127.0.0.2: not a trusted proxy" in s.log, "the ignored header is logged with its address")
yes("refused the user header from 127.0.0.1" in s.log, "the refused header is logged")

setting({"remote_auth": "on", "remote_auth_auto_create": "on", "remote_auth_auto_create_groups": "on", "remote_auth_default_groups": "Staff"})
with web.Site(sys.argv[1]) as s:
    s.expected_log = LOGGED
    s.api("POST", "/api/users/groups/", {"name": "Staff", "description": ""})
    # Without group sync the header never changes groups, and default groups go to new accounts.
    send(s.port, "/", [("Remote-User", "frank"), ("Remote-User-Group", "Admins")])
    same(superuser(s, "frank"), False, "no group sync: header cannot make an administrator")
    same(s.api("GET", "/api/users/groups/?name=Staff")[1]["results"][0]["user_count"], 1, "new account: gets the default group")

setting({"remote_auth": "on", "remote_auth_auto_create": "on", "remote_auth_group_sync": "on", "remote_auth_auto_create_groups": "on"})
with web.Site(sys.argv[1]) as s:
    s.expected_log = LOGGED
    # Groups the header names are not administrators unless superuser groups say so; names are case sensitive.
    send(s.port, "/", [("Remote-User", "eve"), ("Remote-User-Group", "Admins|superuser|admins")])
    same(superuser(s, "eve"), False, "no superuser groups set: header cannot make an administrator")
    send(s.port, "/", [("Remote-User", "admin"), ("Remote-User-Group", "Viewers")])
    same(superuser(s, "admin"), True, "no superuser groups set: an administrator stays one")

setting({"remote_auth": "on", "remote_auth_auto_create": "off"})
with web.Site(sys.argv[1]) as s:
    s.expected_log = LOGGED
    same(send(s.port, "/", [("Remote-User", "ghost")])[0], 303, "unknown name without auto create: not signed in")
    yes("ghost" not in users(s), "unknown name without auto create: no account made")
    mine = web.Client(s.port, "admin", web.PASSWORD).cookie
    same(send(s.port, "/api/users/users/", [("Cookie", mine), ("Remote-User", "ghost")])[0], 403, "unknown name with another's cookie: the API does not answer as that one")
    same(send(s.port, "/", [("Cookie", mine), ("Remote-User", "ghost")])[0], 303, "unknown name with another's cookie: signed out")
    same(send(s.port, "/", [("Cookie", mine)])[0], 303, "and that session has ended")
    same(send(s.port, "/", [("Remote_User", "admin")])[0], 303, "a look-alike header with an underscore does not count")
    # Reading takes no place for writing: it works while another program holds it
    busy = sqlite3.connect(s.db, isolation_level=None)
    busy.execute("BEGIN IMMEDIATE")
    same(send(s.port, "/api/dcim/sites/", [("Remote-User", "admin")])[0], 200, "a known name is only read")
    busy.execute("ROLLBACK")

# As Authelia sends it, and with the header written as in NetBox's configuration
setting({"remote_auth": "on", "remote_auth_auto_create": "on", "remote_auth_group_sync": "on", "remote_auth_auto_create_groups": "on",
         "remote_auth_header": "HTTP_REMOTE_USER", "remote_auth_group_header": "Remote-Groups", "remote_auth_group_separator": ",", "remote_auth_superuser_groups": "admins"})
with web.Site(sys.argv[1]) as s:
    s.expected_log = LOGGED
    same(send(s.port, "/", [("Remote-User", "john"), ("Remote-Groups", "dev,admins")])[0], 200, "groups separated by commas")
    same(superuser(s, "john"), True, "the second of them makes an administrator")

# The list of trusted proxies replaces the loopback default: from loopback the header is then ignored.
setting({"remote_auth": "on", "remote_auth_trusted_proxies": "10.0.0.0/8"})
with web.Site(sys.argv[1]) as s:
    s.expected_log = LOGGED
    same(send(s.port, "/", [("Remote-User", "alice")])[0], 303, "trusted list without loopback: header from loopback ignored")

setting({"remote_auth": "off"})
with web.Site(sys.argv[1]) as s:
    same(send(s.port, "/", [("Remote-User", "alice")])[0], 303, "off: header ignored, asked to sign in")
    same(send(s.port, "/", [("Remote-User", "")])[0], 303, "off: empty header ignored too")

web.done()
