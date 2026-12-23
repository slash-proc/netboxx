"""Sign-in with an identity provider (OpenID Connect): a new account, the same account the second time, a wrong state, and a name that belongs to an existing account."""
import http.client, sqlite3, sys, urllib.parse, web, oidc_provider
from web import same, yes, done

idp = oidc_provider.Provider()
CONF = f"""sso_testidp_kind = oidc
sso_testidp_issuer = {idp.issuer}
sso_testidp_client_id = {oidc_provider.CLIENT}
sso_testidp_client_secret = {oidc_provider.SECRET}
sso_testidp_title = Test IdP
public_url = http://127.0.0.1:9
"""


def get(port, path, headers=()):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=30)
    conn.request("GET", path, headers=dict(headers))
    r = conn.getresponse()
    text = r.read().decode(errors="replace")
    conn.close()
    return r.status, r.getheaders(), text


def location(headers):
    return next((v for k, v in headers if k.lower() == "location"), "")


def path_of(url):
    u = urllib.parse.urlparse(url)
    return u.path + ("?" + u.query if u.query else "")


def cookie(headers, want):
    """The value of a Set-Cookie whose name matches want (a function of the name); "" when there is none."""
    for k, v in headers:
        if k.lower() == "set-cookie" and want(v.split(";")[0].split("=")[0]) and v.split(";")[0].split("=", 1)[1]:
            return v.split(";")[0]
    return ""


def session_of(headers):
    return cookie(headers, lambda name: not name.endswith("_sso"))


def start(s):
    """Step 1: the browser is sent to the provider. Returns the provider's address and the browser's sign-in cookie."""
    status, headers, _ = get(s.port, "/oauth/login/testidp/?next=/")
    same(status, 303, "sign-in starts with a redirect")
    yes(location(headers).startswith(idp.issuer + "/authorize?"), "sign-in goes to the provider's authorize address")
    return location(headers), cookie(headers, lambda name: name.endswith("_sso"))


def back_from_provider(url):
    """Steps 2 and 3: the provider asks the browser to return with a code; the browser sends it to /oauth/complete/."""
    status, headers, _ = get(idp.port, path_of(url))
    same(status, 302, "provider answers the authorize request with a redirect")
    return path_of(location(headers))


def users(s):
    return {u["username"]: u for u in s.api("GET", "/api/users/users/?limit=500")[1]["results"]}


def groups_of(s, name):
    """Read from the database: the names of the groups the account is in."""
    rows = sqlite3.connect(s.db).execute("SELECT g.name FROM users_user_groups ug JOIN users_group g ON g.id = ug.group_id "
                                         "JOIN users_user u ON u.id = ug.user_id WHERE u.username = ?1 ORDER BY g.name", (name,)).fetchall()
    return [r[0] for r in rows]


def superuser(s, name):
    row = sqlite3.connect(s.db).execute("SELECT is_superuser FROM users_user WHERE username = ?1", (name,)).fetchone()
    return row is not None and row[0] == 1


def sign_in(s, claims):
    """A whole sign-in as the provider describes the person; returns the answer's headers."""
    idp.user = claims
    url, sso = start(s)
    return get(s.port, back_from_provider(url), [("Cookie", sso)])[1]


with web.Site(sys.argv[1], conf=CONF) as s:
    s.expected_log = [r"^sso "]
    before = len(users(s))

    # Good path: a new account is made and signed in.
    url, sso = start(s)
    status, headers, _ = get(s.port, back_from_provider(url), [("Cookie", sso)])
    same(status, 303, "good path: redirect after sign-in")
    same(location(headers), "/", "good path: back to the page asked for")
    session = session_of(headers)
    yes(session, "good path: a session cookie is set")
    yes("alice" in get(s.port, "/", [("Cookie", session)])[2], "good path: the page shows the signed-in account")
    same(len(users(s)), before + 1, "good path: one new account")

    # The second sign-in with the same identity is the same account.
    url, sso = start(s)
    status, headers, _ = get(s.port, back_from_provider(url), [("Cookie", sso)])
    same(status, 303, "second sign-in: redirect")
    yes(session_of(headers), "second sign-in: a session cookie is set")
    same(len(users(s)), before + 1, "second sign-in: no second account")

    # A wrong state is refused: no session, back to the login page with the one sentence.
    url, sso = start(s)
    status, headers, _ = get(s.port, back_from_provider(url).replace("state=", "state=x"), [("Cookie", sso)])
    same(location(headers), "/login/?sso=testidp", "wrong state: back to the login page")
    same(session_of(headers), "", "wrong state: no session")
    status, _, text = get(s.port, "/login/?sso=testidp")
    yes("Sign-in with Test IdP did not work." in text, "wrong state: the sentence is shown")

    # A wrong nonce in the id token is refused.
    idp.nonce = "wrong"
    url, sso = start(s)
    status, headers, _ = get(s.port, back_from_provider(url), [("Cookie", sso)])
    idp.nonce = None
    same(location(headers), "/login/?sso=testidp", "wrong nonce: back to the login page")
    same(session_of(headers), "", "wrong nonce: no session")

    # Without group sync the provider's groups are not used: the local groups stay, and no administrator is made.
    db = sqlite3.connect(s.db)
    db.execute("INSERT INTO users_group (name, description) VALUES ('Local', '')")
    db.execute("INSERT INTO users_user_groups (user_id, group_id) SELECT u.id, g.id FROM users_user u, users_group g WHERE u.username = 'alice' AND g.name = 'Local'")
    db.commit()
    sign_in(s, {"sub": "idp-1", "preferred_username": "alice", "email": "alice@example.com", "email_verified": True, "groups": ["Remote"]})
    same(groups_of(s, "alice"), ["Local"], "sync off: the local groups stay")
    same(superuser(s, "alice"), False, "sync off: no administrator from the provider's groups")

    # A name that belongs to an existing account (the administrator) is not entered: the new identity gets its own account.
    idp.user = {"sub": "idp-2", "preferred_username": "admin", "email": "admin@example.com", "email_verified": False}
    admin_id = users(s)["admin"]["id"]
    url, sso = start(s)
    status, headers, _ = get(s.port, back_from_provider(url), [("Cookie", sso)])
    session = session_of(headers)
    yes(session, "same name as an account: signed in to a new account")
    yes("admin-2" in get(s.port, "/", [("Cookie", session)])[2], "same name as an account: the new account is named with a suffix")
    same(users(s)["admin"]["id"], admin_id, "same name as an account: the administrator is untouched")

    # An account without a usable password is not entered by name either.
    carol = s.add("/api/users/users/", {"username": "carol", "password": "Unusual-pass-1234"})
    db = sqlite3.connect(s.db)
    db.execute("UPDATE users_user SET password = '!unusable' WHERE id = ?1", (carol,))
    db.commit()
    session = session_of(sign_in(s, {"sub": "idp-3", "preferred_username": "carol", "email": "carol@example.com", "email_verified": False}))
    yes(session, "no usable password: signed in to a new account")
    yes("carol-2" in get(s.port, "/", [("Cookie", session)])[2], "no usable password: the new account is named with a suffix")
    same(users(s)["carol"]["id"], carol, "no usable password: the account is untouched")

# Group sync on: the provider's groups replace the local ones; a superuser group makes an administrator, and only while it is in the groups.
CONF_SYNC = CONF + "remote_auth_group_sync = on\nremote_auth_auto_create_groups = on\nremote_auth_superuser_groups = Admins\n"
with web.Site(sys.argv[1], conf=CONF_SYNC) as s:
    s.expected_log = [r"^sso "]
    sign_in(s, {"sub": "idp-1", "preferred_username": "alice", "email": "alice@example.com", "email_verified": True, "groups": ["Remote", "Admins"]})
    same(groups_of(s, "alice"), ["Admins", "Remote"], "sync on: the provider's groups, created when missing")
    same(superuser(s, "alice"), True, "sync on: a superuser group makes an administrator")
    sign_in(s, {"sub": "idp-1", "preferred_username": "alice", "email": "alice@example.com", "email_verified": True, "groups": ["Remote"]})
    same(groups_of(s, "alice"), ["Remote"], "sync on: the groups follow the provider")
    same(superuser(s, "alice"), False, "sync on: no superuser group, no administrator")
    sign_in(s, {"sub": "idp-1", "preferred_username": "alice", "email": "alice@example.com", "email_verified": True, "groups": ["Remote", "Admins"]})
    sign_in(s, {"sub": "idp-1", "preferred_username": "alice", "email": "alice@example.com", "email_verified": True, "_claim_names": {"groups": "src1"}})
    same(superuser(s, "alice"), True, "sync on: too many groups to list changes nothing")
    sign_in(s, {"sub": "idp-1", "preferred_username": "alice", "email": "alice@example.com", "email_verified": True})
    same(groups_of(s, "alice"), [], "sync on: no groups in the answer means none")
    same(superuser(s, "alice"), False, "sync on: no groups, no administrator")
# Answers the provider must not get a sign-in through: another subject at userinfo, another tenant's issuer, an unverified address that
# matches an existing account, and the 5001st open sign-in (the one open before still finishes). Then the settings page.
with web.Site(sys.argv[1], conf=CONF) as s:
    s.expected_log = [r"^sso "]
    before = len(users(s))
    idp.user = {"sub": "idp-9", "preferred_username": "dana"}  # no address in the id token: userinfo is asked
    idp.userinfo = {"sub": "idp-8", "email": "dana@example.com", "email_verified": True}
    url, sso = start(s)
    status, headers, _ = get(s.port, back_from_provider(url), [("Cookie", sso)])
    same(location(headers), "/login/?sso=testidp", "userinfo of another subject: back to the login page")
    same(session_of(headers), "", "userinfo of another subject: no session")
    same(len(users(s)), before, "userinfo of another subject: no account made")
    idp.userinfo = {"sub": "idp-9", "email": "dana@example.com", "email_verified": True}
    url, sso = start(s)
    status, headers, _ = get(s.port, back_from_provider(url), [("Cookie", sso)])
    yes(session_of(headers), "userinfo of the same subject: signed in")
    same(len(users(s)), before + 1, "userinfo of the same subject: one account made")
    idp.userinfo = None
    idp.user = {"sub": "idp-11", "preferred_username": "frank", "email": "frank@example.com", "email_verified": True}
    idp.issuer_claim = "https://login.microsoftonline.com/other-tenant/v2.0"
    url, sso = start(s)
    status, headers, _ = get(s.port, back_from_provider(url), [("Cookie", sso)])
    same(session_of(headers), "", "issuer of another tenant: no session")
    same(len(users(s)), before + 1, "issuer of another tenant: no account made")
    idp.issuer_claim = None
    url, sso = start(s)  # stays open
    db = sqlite3.connect(s.db)
    want = 5000 - db.execute("SELECT count(*) FROM nbx_sso_request").fetchone()[0]
    db.execute(f"WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < {want}) INSERT INTO nbx_sso_request "
               "(key, provider, state, nonce, verifier, next, expires) SELECT 'filler-' || i, 'testidp', 'x', 'x', 'x', '/', datetime('now', '+10 minutes') FROM n")
    db.commit()
    same(db.execute("SELECT count(*) FROM nbx_sso_request").fetchone()[0], 5000, "5000 sign-ins open")
    status, headers, _ = get(s.port, "/oauth/login/testidp/?next=/")
    same(location(headers), "/login/?sso=testidp", "5001st sign-in: refused back to the login page")
    status, headers, _ = get(s.port, back_from_provider(url), [("Cookie", sso)])
    yes(session_of(headers), "5000 open: the one open before still finishes")
    status, text = s.page("/core/system/")
    yes("sso_testidp_client_secret" in text and "(set)" in text, "settings page: the SSO client secret is listed as (set)")
    yes("sso-test-secret-91" not in text, "settings page: the SSO client secret value is not shown")

# An unverified address never links an existing account: the administrator is not entered.
with web.Site(sys.argv[1], conf=CONF + "sso_link_existing = email\n") as s:
    s.expected_log = [r"^sso "]
    admin_id = users(s)["admin"]["id"]
    idp.user = {"sub": "idp-10", "preferred_username": "erin", "email": "admin@example.com", "email_verified": False}
    url, sso = start(s)
    status, headers, _ = get(s.port, back_from_provider(url), [("Cookie", sso)])
    session = session_of(headers)
    yes(session, "unverified address: signed in to a new account")
    yes("erin" in get(s.port, "/", [("Cookie", session)])[2], "unverified address: the new account is the one signed in")
    same(users(s)["admin"]["id"], admin_id, "unverified address: the administrator is untouched")
    same(sqlite3.connect(s.db).execute("SELECT count(*) FROM nbx_identity WHERE user_id = ?1", (admin_id,)).fetchone()[0], 0,
         "unverified address: no identity linked to the administrator")

# A provider that lists only client_secret_post gets the id and secret in the form.
idp.auth_methods = ["client_secret_post"]
idp.user = {"sub": "idp-1", "preferred_username": "alice", "email": "alice@example.com", "email_verified": True}
with web.Site(sys.argv[1], conf=CONF) as s:
    s.expected_log = [r"^sso "]
    url, sso = start(s)
    status, headers, _ = get(s.port, back_from_provider(url), [("Cookie", sso)])
    yes(session_of(headers), "client_secret_post: signed in when the provider lists only that method")
idp.auth_methods = ["client_secret_basic"]

# An unknown provider kind: the login page still opens, without that provider's button; the reason goes to the log.
with web.Site(sys.argv[1], conf=CONF.replace("kind = oidc", "kind = bogus")) as s:
    s.expected_log = [r"^sso settings: "]
    status, _, text = get(s.port, "/login/")
    same(status, 200, "unknown kind: the login page opens")
    yes("Test IdP" not in text and "/oauth/login/testidp/" not in text, "unknown kind: no button for the provider")
done()
