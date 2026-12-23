"""Sign-in with a real Keycloak 26.0 on the test host, reached through an ssh tunnel with the same port on both sides.

Usage, from the copy's root, after build/bin/netbox-cxx is built and ssh to NBX_TEST_HOST (where Docker runs) works without a prompt:

  python3 tests/real_oidc.py build/bin/netbox-cxx

The script does all of it: it writes the realm file (users alice, bob, carol; groups nbx-users and nbx-admins; client netbox
with PKCE S256 and a groups claim), copies it to ~/nbx-oidc-test/realm on the test host and runs

  docker run -d --rm --name nbx-test-idp --memory 1g -p 127.0.0.1:18080:8080 -v ~/nbx-oidc-test/realm:/opt/keycloak/data/import:ro
    -e KC_BOOTSTRAP_ADMIN_USERNAME=admin -e KC_BOOTSTRAP_ADMIN_PASSWORD=... quay.io/keycloak/keycloak:26.0 start-dev --import-realm

then ssh -N -L 127.0.0.1:18080:127.0.0.1:18080, runs the tests, and stops the container and the tunnel. Set NBX_KC_HEAP to a
value such as -XX:MaxRAMPercentage=50 to pass it as JAVA_OPTS_KC_HEAP. All passwords here are made up for the test.
"""
import html, http.client, json, os, re, subprocess, sys, tempfile, time, urllib.error, urllib.parse, urllib.request
import sqlite3
import web
from web import same, yes, done

HOST, PORT, REALM = os.environ.get("NBX_TEST_HOST", "localhost"), 18080, "nbx"  # the host where Docker runs, reached with ssh
BASE = f"http://127.0.0.1:{PORT}"
PW = {"alice": "alice-test-pass", "bob": "bob-test-pass", "carol": "carol-test-pass"}
ADMIN_PASS = "admin-test-pass"
SECRET = "netbox-test-secret"
CONF = f"""sso_kc_kind = keycloak
sso_kc_issuer = {BASE}/realms/{REALM}
sso_kc_client_id = netbox
sso_kc_client_secret = {SECRET}
sso_kc_title = Keycloak
remote_auth_group_sync = on
remote_auth_auto_create_groups = on
remote_auth_superuser_groups = nbx-admins
public_url = http://127.0.0.1:9
"""


def realm():
    def user(name, groups, enabled=True):
        return {"username": name, "enabled": enabled, "email": f"{name}@example.com", "emailVerified": True,
                "firstName": name.title(), "lastName": "Test", "groups": groups,
                "credentials": [{"type": "password", "value": PW[name], "temporary": False}]}
    mapper = {"name": "groups", "protocol": "openid-connect", "protocolMapper": "oidc-group-membership-mapper",
              "config": {"claim.name": "groups", "full.path": "false", "id.token.claim": "true",
                         "access.token.claim": "true", "userinfo.token.claim": "true"}}
    client = {"clientId": "netbox", "enabled": True, "protocol": "openid-connect", "publicClient": False, "secret": SECRET,
              "standardFlowEnabled": True, "directAccessGrantsEnabled": False, "webOrigins": [],
              "redirectUris": ["http://127.0.0.1:9/oauth/complete/*"], "attributes": {"pkce.code.challenge.method": "S256"},
              "protocolMappers": [mapper]}
    return {"realm": REALM, "enabled": True, "sslRequired": "none", "groups": [{"name": "nbx-users"}, {"name": "nbx-admins"}],
            "users": [user("alice", ["/nbx-users", "/nbx-admins"]), user("bob", ["/nbx-users"]),
                      user("carol", ["/nbx-users"], enabled=False)], "clients": [client]}


def ssh(command):
    return subprocess.run(["ssh", "-o", "BatchMode=yes", HOST, command], capture_output=True, text=True, timeout=900)


def start_idp(folder):
    with open(folder + "/nbx.json", "w") as f:
        json.dump(realm(), f)
    ssh("mkdir -p nbx-oidc-test/realm")
    subprocess.run(["scp", "-q", "-o", "BatchMode=yes", folder + "/nbx.json", f"{HOST}:nbx-oidc-test/realm/nbx.json"], check=True)
    heap = f"-e JAVA_OPTS_KC_HEAP={os.environ['NBX_KC_HEAP']} " if os.environ.get("NBX_KC_HEAP") else ""
    started = ssh(f"docker run -d --rm --name nbx-test-idp --memory 1g -p 127.0.0.1:{PORT}:8080 {heap}"
                  f"-e KC_BOOTSTRAP_ADMIN_USERNAME=admin -e KC_BOOTSTRAP_ADMIN_PASSWORD={ADMIN_PASS} "
                  f"-v $HOME/nbx-oidc-test/realm:/opt/keycloak/data/import:ro quay.io/keycloak/keycloak:26.0 start-dev --import-realm")
    if started.returncode:
        raise RuntimeError("docker run failed: " + started.stderr[-300:])
    tunnel = subprocess.Popen(["ssh", "-N", "-o", "BatchMode=yes", "-o", "ExitOnForwardFailure=yes",
                               "-L", f"127.0.0.1:{PORT}:127.0.0.1:{PORT}", HOST])
    for _ in range(150):
        try:
            if urllib.request.urlopen(f"{BASE}/realms/{REALM}/.well-known/openid-configuration", timeout=5).status == 200:
                return tunnel
        except OSError:
            pass  # not up yet: refused, reset or an error page
        time.sleep(2)
    tunnel.kill()
    raise RuntimeError("Keycloak does not answer within 5 minutes")


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


OPENER = urllib.request.build_opener(NoRedirect)
JAR = {}  # the browser's cookies at the provider


def idp(url, form=None):
    """The browser at the provider: (status, headers, text). Keeps its cookies."""
    data = None if form is None else urllib.parse.urlencode(form).encode()
    req = urllib.request.Request(url, data=data, headers={"Cookie": "; ".join(f"{k}={v}" for k, v in JAR.items())})
    try:
        with OPENER.open(req, timeout=60) as r:
            status, headers, text = r.status, r.headers, r.read().decode()
    except urllib.error.HTTPError as e:
        status, headers, text = e.code, e.headers, e.read().decode()
    for c in headers.get_all("Set-Cookie") or []:
        name, _, value = c.split(";")[0].partition("=")
        JAR[name] = value
    return status, headers, text


def admin(method, path, body=None):
    form = urllib.parse.urlencode({"grant_type": "password", "client_id": "admin-cli", "username": "admin", "password": ADMIN_PASS})
    token = json.loads(urllib.request.urlopen(f"{BASE}/realms/master/protocol/openid-connect/token", data=form.encode(), timeout=60).read())["access_token"]
    req = urllib.request.Request(f"{BASE}/admin/realms/{REALM}{path}", data=None if body is None else json.dumps(body).encode(), method=method,
                                 headers={"Authorization": "Bearer " + token, "Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=60) as r:
        return r.read().decode()


def set_admin(user, on):
    uid = json.loads(admin("GET", f"/users?username={user}&exact=true"))[0]["id"]
    gid = next(g["id"] for g in json.loads(admin("GET", "/groups")) if g["name"] == "nbx-admins")
    admin("PUT" if on else "DELETE", f"/users/{uid}/groups/{gid}")


def app(s, path, cookie=""):
    conn = http.client.HTTPConnection("127.0.0.1", s.port, timeout=30)
    conn.request("GET", path, headers={"Cookie": cookie} if cookie else {})
    r = conn.getresponse()
    text, headers = r.read().decode("utf-8", "replace"), r.getheaders()
    conn.close()
    return r.status, headers, text


def header(headers, name):
    return next((v for k, v in headers if k.lower() == name), "")


def cookie_of(headers, want):
    for k, v in headers:
        pair = v.split(";")[0] if k.lower() == "set-cookie" else ""
        name, _, value = pair.partition("=")
        if pair and value and want(name):
            return pair
    return ""


def session(headers):
    return cookie_of(headers, lambda n: not n.endswith("_sso") and "_theme_" not in n)


def path_of(url):
    u = urllib.parse.urlparse(url)
    return u.path + ("?" + u.query if u.query else "")


def sign_in(s, user, password):
    """The whole browser path: our sign-in, the provider's login form, the return to our callback."""
    JAR.clear()  # a new browser at the provider: no session left from the last person
    status, headers, _ = app(s, "/oauth/login/kc/?next=/")
    same(status, 303, f"{user}: sign-in starts with a redirect")
    auth, sso = header(headers, "location"), cookie_of(headers, lambda n: n.endswith("_sso"))
    status, _, text = idp(auth)
    found = re.search(r'action="([^"]*login-actions[^"]*)"', text)
    if not found:
        return {"ok": False, "status": status, "text": text, "auth": auth}
    status, headers, text = idp(html.unescape(found[1]), {"username": user, "password": password, "credentialId": ""})
    loc = headers.get("Location", "") if status == 302 else ""
    if not loc:
        return {"ok": False, "status": status, "text": text, "auth": auth}
    status, headers, text = app(s, path_of(loc), sso)
    return {"ok": True, "status": status, "headers": headers, "text": text, "auth": auth, "sso": sso, "loc": loc,
            "session": session(headers)}


def groups_of(s, name):
    rows = sqlite3.connect(s.db).execute("SELECT g.name FROM users_user_groups ug JOIN users_group g ON g.id = ug.group_id "
                                         "JOIN users_user u ON u.id = ug.user_id WHERE u.username = ?1 ORDER BY g.name", (name,)).fetchall()
    return [r[0] for r in rows]


def superuser(s, name):
    row = sqlite3.connect(s.db).execute("SELECT is_superuser FROM users_user WHERE username = ?1", (name,)).fetchone()
    return row is not None and row[0] == 1


def accounts(s):
    return sqlite3.connect(s.db).execute("SELECT COUNT(*) FROM users_user").fetchone()[0]


def run_tests(binary):
    with web.Site(binary, conf=CONF) as s:
        s.expected_log = [r"^sso "]

        # The whole way: PKCE, a new account with groups; administrator by group.
        r = sign_in(s, "alice", PW["alice"])
        yes("code_challenge_method=S256" in r["auth"] and "code_challenge=" in r["auth"], "PKCE: the authorize request sends an S256 challenge")
        same(r["ok"] and r["status"], 303, "alice: redirect after sign-in")
        yes(bool(r["session"]), "alice: a session cookie is set")
        same(groups_of(s, "alice"), ["nbx-admins", "nbx-users"], "alice: groups mirrored from the provider")
        same(superuser(s, "alice"), True, "alice: administrator by group nbx-admins")

        # Wrong password at the provider: the provider answers with its form, no callback reaches us.
        r = sign_in(s, "bob", "wrong-pass")
        same(r["ok"], False, "wrong password: no return to us")
        yes("Invalid username or password" in r["text"], "wrong password: the provider says so")

        # A person disabled at the provider is refused.
        r = sign_in(s, "carol", PW["carol"])
        same(r["ok"], False, "disabled at the provider: no return to us")
        yes("disabled" in r["text"].lower(), "disabled at the provider: the provider says so")

        # Bob signs in: an ordinary member, not an administrator.
        r = sign_in(s, "bob", PW["bob"])
        same(r["ok"], True, "bob: signs in")
        same(groups_of(s, "bob"), ["nbx-users"], "bob: group mirrored")
        same(superuser(s, "bob"), False, "bob: not an administrator")
        users_before = accounts(s)

        # Administrator taken away at the provider, then given back.
        set_admin("alice", False)
        r = sign_in(s, "alice", PW["alice"])
        same(superuser(s, "alice"), False, "group taken away: no administrator on the next sign-in")
        same(groups_of(s, "alice"), ["nbx-users"], "group taken away: the mirrored group is gone")
        set_admin("alice", True)
        r = sign_in(s, "alice", PW["alice"])
        same(superuser(s, "alice"), True, "group given back: administrator again")

        # Sign out, then sign in again: same account, the old session is gone.
        old = r["session"]
        app(s, "/logout/", old)
        yes("alice" not in app(s, "/", old)[2], "sign out: the old session no longer shows the account")
        r = sign_in(s, "alice", PW["alice"])
        yes(bool(r["session"]), "sign in again after sign out: signed in")
        same(accounts(s), users_before, "sign in again: the same account, no new one")

        # Cancelled at the provider (error=access_denied): our sign-in page with one sentence.
        status, headers, _ = app(s, "/oauth/login/kc/?next=/")
        auth = header(headers, "location")
        state = urllib.parse.parse_qs(urllib.parse.urlparse(auth).query)["state"][0]
        status, headers, _ = app(s, f"/oauth/complete/kc/?error=access_denied&state={state}", cookie_of(headers, lambda n: n.endswith("_sso")))
        same(header(headers, "location"), "/login/?sso=kc", "cancelled: back to the sign-in page")
        yes("Sign-in with Keycloak did not work." in app(s, "/login/?sso=kc")[2], "cancelled: the sentence is shown")

        # Signing key rotated in the realm: the next sign-in still works.
        admin("POST", "/components", {"name": "rotated", "providerId": "rsa-generated", "providerType": "org.keycloak.keys.KeyProvider",
                                      "parentId": REALM, "config": {"priority": ["200"], "enabled": ["true"], "active": ["true"],
                                                                    "keySize": ["2048"], "algorithm": ["RS256"]}})
        r = sign_in(s, "alice", PW["alice"])
        same(r["ok"], True, "key rotated: the next sign-in is answered")
        yes(bool(r["session"]), "key rotated: signed in with the new key")

        # The same callback used twice is refused the second time.
        r = sign_in(s, "bob", PW["bob"])
        status, headers, _ = app(s, path_of(r["loc"]), r["sso"])
        same(session(headers), "", "state used twice: no session the second time")
        same(header(headers, "location"), "/login/?sso=kc", "state used twice: back to the sign-in page")
    done()


def main():
    binary = os.path.abspath(sys.argv[1])
    tunnel = start_idp(tempfile.mkdtemp(prefix="nbx-kc-"))
    try:
        run_tests(binary)
    finally:
        tunnel.kill()
        ssh("docker rm -f nbx-test-idp")


if __name__ == "__main__":
    main()
