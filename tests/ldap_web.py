"""Sign-in with LDAP: right, wrong and empty password, a name with filter characters, groups to administrator and taken away, server down with the local administrator."""
import http.client, os, socket, socketserver, sqlite3, sys, threading, time, urllib.parse, web
from web import same, yes
from ldap_server import Directory, start

SENTENCE = "That name and password do not match an account."
LOGGED = [r"^LDAP sign-in for .* refused: ", r"^LDAP sign-in for .* failed: ", r"^LDAP server .* failed: "]
SET = set()


def setting(values):
    """Starts the next server with these settings only."""
    for k in SET:
        os.environ.pop(k, None)
    SET.clear()
    for k, v in values.items():
        SET.add("NBX_" + k.upper())
        os.environ["NBX_" + k.upper()] = v


def send(port, path, headers=(), method="GET", form=None):
    """One request: (status, [(name, value)], text)."""
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=30)
    body = urllib.parse.urlencode(form).encode() if form is not None else None
    conn.request(method, path, body=body, headers={"Content-Type": "application/x-www-form-urlencoded", **dict(headers)} if body is not None else dict(headers))
    r = conn.getresponse()
    text = r.read().decode(errors="replace")
    conn.close()
    return r.status, r.getheaders(), text


def login(port, name, password):
    """(status, session cookie, page text) of the sign-in form."""
    status, headers, text = send(port, "/login/", method="POST", form={"username": name, "password": password})
    cookie = next((v.split(";")[0] for k, v in headers if k.lower() == "set-cookie" and "=" in v), "")
    return status, cookie, text


def signed_in(port, cookie):
    return bool(cookie) and send(port, "/", [("Cookie", cookie)])[0] == 200


def superuser(s, name):
    row = sqlite3.connect(s.db).execute("SELECT is_superuser FROM users_user WHERE username = ?1", (name,)).fetchone()
    return row is not None and row[0] == 1


def groups_of(s, name):
    return [r[0] for r in sqlite3.connect(s.db).execute("SELECT g.name FROM users_user_groups ug JOIN users_group g ON g.id = ug.group_id "
                                                        "JOIN users_user u ON u.id = ug.user_id WHERE u.username = ?1 ORDER BY g.name", (name,)).fetchall()]


def users(s):
    return {u["username"] for u in s.api("GET", "/api/users/users/?limit=500")[1]["results"]}


def closed_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


directory = Directory()
alice = directory.person("alice", "alice-pass", "Alice", "Liddell", "alice@example.org")
carol = directory.person("carol", "carol-pass", "Carol", "Danvers", "carol@example.org")
dave = directory.person("dave", "dave-pass", "Dave", "Lister", "dave@example.org")
directory.group("staff", [alice, carol])
directory.group("admins", [carol])
server = start(directory)
ldap_port = server.server_address[1]

setting({"ldap_uri": f"ldap://127.0.0.1:{ldap_port}", "ldap_user_search_base": "ou=people,dc=example,dc=org",
         "ldap_group_search_base": "ou=groups,dc=example,dc=org", "ldap_mirror_groups": "on", "ldap_require_group": "staff",
         "ldap_superuser_group": "admins"})
with web.Site(sys.argv[1]) as s:
    s.expected_log = LOGGED
    port = s.port

    # Right password: signed in. Wrong and empty password: the usual sentence; an empty one never reaches the server.
    status, cookie, _ = login(port, "alice", "alice-pass")
    same(status, 303, "right password: redirected on")
    yes(signed_in(port, cookie), "right password: the session works")
    status, cookie, text = login(port, "alice", "wrong-pass")
    same(status, 401, "wrong password: refused")
    yes(SENTENCE in text and not cookie, "wrong password: the usual sentence, no session")
    status, cookie, text = login(port, "alice", "")
    same(status, 401, "empty password: refused")
    yes(SENTENCE in text and not cookie, "empty password: the usual sentence, no session")
    same("" in directory.binds, False, "empty password: nothing sent to the server")

    # A name with filter characters is escaped: it matches nobody, and does not match alice either.
    status, cookie, text = login(port, "*)(uid=*", "alice-pass")
    same(status, 401, "filter characters in the name: refused")
    yes(SENTENCE in text and not cookie, "filter characters in the name: the usual sentence")
    yes("*)(uid=*" not in users(s), "filter characters in the name: no account made")

    # Groups: carol is an administrator while she is in admins, and not after she is taken out.
    status, cookie, _ = login(port, "carol", "carol-pass")
    same(status, 303, "group admins: carol signs in")
    same(superuser(s, "carol"), True, "group admins: carol is an administrator")
    directory.group("admins", [])
    status, cookie, _ = login(port, "carol", "carol-pass")
    same(status, 303, "group taken away: carol still signs in")
    same(superuser(s, "carol"), False, "group taken away: carol is no longer an administrator")

    # Required group: dave is not in staff, so he is refused even with the right password.
    status, cookie, text = login(port, "dave", "dave-pass")
    same(status, 401, "required group: dave refused")
    yes(SENTENCE in text and not cookie, "required group: the usual sentence")

    # The local administrator signs in as before.
    same(login(port, "admin", web.PASSWORD)[0], 303, "local administrator signs in")

# The LDAP server is down: the local administrator still gets in, LDAP accounts are refused.
setting({"ldap_uri": f"ldap://127.0.0.1:{closed_port()}", "ldap_user_search_base": "ou=people,dc=example,dc=org"})
with web.Site(sys.argv[1]) as s:
    s.expected_log = LOGGED
    status, cookie, text = login(s.port, "alice", "alice-pass")
    same(status, 401, "server down: an LDAP account is refused")
    yes(SENTENCE in text, "server down: the usual sentence")
    same(login(s.port, "admin", web.PASSWORD)[0], 303, "server down: the local administrator signs in")
# A template without a service account, against a server that refuses searches before a bind: the person binds first.
directory.group("admins", [carol])
directory.search_needs_bind = True
setting({"ldap_uri": f"ldap://127.0.0.1:{ldap_port}", "ldap_user_dn_template": "uid=%(user)s,ou=people,dc=example,dc=org",
         "ldap_group_search_base": "ou=groups,dc=example,dc=org", "ldap_mirror_groups": "on", "ldap_superuser_group": "admins"})
with web.Site(sys.argv[1]) as s:
    s.expected_log = LOGGED
    status, cookie, _ = login(s.port, "carol", "carol-pass")
    same(status, 303, "template without service account: carol signs in")
    same(superuser(s, "carol"), True, "template without service account: groups are read as carol")
    status, cookie, text = login(s.port, "carol", "wrong-pass")
    same(status, 401, "template without service account: wrong password refused")
    yes(SENTENCE in text and not cookie, "template without service account: the usual sentence")
    status, cookie, text = login(s.port, " carol", "carol-pass")
    same(status, 401, "a space at the start of the name: refused")
    yes(SENTENCE in text and not cookie, "a space at the start of the name: the usual sentence")
# Slow servers: one never answers, one sends a byte every 0.5 s. Each one's person and the local administrator sign in at the same time
# (every sign-in asks LDAP first, so this is one 8 s wait, not four); the person is refused within the limit, the administrator gets in.
class Silent(socketserver.BaseRequestHandler):
    def handle(self):
        while self.request.recv(4096): pass


class Drip(socketserver.BaseRequestHandler):
    def handle(self):
        self.request.recv(4096)
        try:
            for _ in range(40):
                self.request.sendall(b"\x30")
                time.sleep(0.5)
        except OSError:
            pass


class Canned(socketserver.BaseRequestHandler):  # sends reply once, then waits for the client to close
    reply = b""

    def handle(self):
        self.request.recv(4096)
        self.request.sendall(self.reply)
        while self.request.recv(4096): pass


def serve(handler):
    server = socketserver.ThreadingTCPServer(("127.0.0.1", 0), handler)
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def canned(reply):
    return serve(type("Replies", (Canned,), {"reply": reply}))


silent, drip = serve(Silent), serve(Drip)
setting({"ldap_uri": f"ldap://127.0.0.1:{drip.server_address[1]}", "ldap_user_search_base": "ou=people,dc=example,dc=org"})
with web.Site(sys.argv[1]) as dripping:
    dripping.expected_log = LOGGED
    setting({"ldap_uri": f"ldap://127.0.0.1:{silent.server_address[1]}", "ldap_user_search_base": "ou=people,dc=example,dc=org",
             "ldap_group_search_base": "ou=groups,dc=example,dc=org", "ldap_mirror_groups": "on"})
    with web.Site(sys.argv[1]) as s:
        s.expected_log = LOGGED
        tries = {"silent person": (s.port, "alice", "alice-pass"), "silent admin": (s.port, "admin", web.PASSWORD),
                 "dripping person": (dripping.port, "alice", "alice-pass"), "dripping admin": (dripping.port, "admin", web.PASSWORD)}
        results = {}

        def attempt(key, port, name, password):
            started = time.time()
            results[key] = (login(port, name, password), time.time() - started)

        workers = [threading.Thread(target=attempt, args=(k, *v)) for k, v in tries.items()]
        for w in workers:
            w.start()
        for w in workers:
            w.join()
        for kind in ("silent", "dripping"):
            (status, cookie, text), took = results[kind + " person"]
            same(status, 401, f"{kind} server: person refused")
            yes(SENTENCE in text and not cookie, f"{kind} server: the usual sentence, no session")
            yes(took < 10, f"{kind} server: answer in {took:.1f} s, within 10 s")
            same(results[kind + " admin"][0][0], 303, f"{kind} server: the local administrator signs in")
silent.shutdown()
drip.shutdown()

# An announced length far beyond the limit, and a message that is not an LDAP answer: each refused at once; the administrator signs in.
for reply in (b"\x30\x84\x7f\xff\xff\xff", b"\x30\x03\x02\x01\x01"):
    replies = canned(reply)
    setting({"ldap_uri": f"ldap://127.0.0.1:{replies.server_address[1]}", "ldap_user_search_base": "ou=people,dc=example,dc=org"})
    with web.Site(sys.argv[1]) as s:
        s.expected_log = LOGGED
        started = time.time()
        status, cookie, text = login(s.port, "alice", "alice-pass")
        took = time.time() - started
        same(status, 401, f"answer {reply[:3].hex()}: refused")
        yes(SENTENCE in text and not cookie, f"answer {reply[:3].hex()}: the usual sentence, no session")
        yes(took < 2, f"answer {reply[:3].hex()}: refused at once ({took:.2f} s)")
        same(login(s.port, "admin", web.PASSWORD)[0], 303, f"answer {reply[:3].hex()}: the local administrator signs in")
    replies.shutdown()
# Groups in groups (ldap_group_type = nested): erin is in ga; ga is in gb and gb in ga (a ring); gb is in gc, the superuser group.
# frank is in gx only. zed is in 60 groups (m00..m59): the second search level has more than 50 groups; top is in m55.
erin = directory.person("erin", "erin-pass", "Erin", "Ripley", "erin@example.org")
frank = directory.person("frank", "frank-pass", "Frank", "Poole", "frank@example.org")
zed = directory.person("zed", "zed-pass", "Zed", "Zee", "zed@example.org")


def group_dn(cn):
    return f"cn={cn},ou=groups,dc=example,dc=org"


directory.group("ga", [erin, group_dn("gb")])
directory.group("gb", [group_dn("ga")])
directory.group("gc", [group_dn("gb")])
directory.group("gx", [frank])
for i in range(60):
    directory.group(f"m{i:02d}", [zed])
directory.group("top", [group_dn("m55")])
directory.search_needs_bind = False  # the template test above set it; these use a service-less search as before
# Two entries for one name: refused, and no account is made from either.
directory.add("uid=twin-1,ou=people,dc=example,dc=org", {"objectClass": ["inetOrgPerson"], "uid": ["twin"], "mail": ["twin1@example.org"]}, "twin-pass")
directory.add("uid=twin-2,ou=people,dc=example,dc=org", {"objectClass": ["inetOrgPerson"], "uid": ["twin"], "mail": ["twin2@example.org"]}, "twin-pass")
setting({"ldap_uri": f"ldap://127.0.0.1:{ldap_port}", "ldap_user_search_base": "ou=people,dc=example,dc=org"})
with web.Site(sys.argv[1]) as s:
    s.expected_log = LOGGED
    status, cookie, text = login(s.port, "twin", "twin-pass")
    same(status, 401, "two entries for one name: refused")
    yes(SENTENCE in text and not cookie, "two entries for one name: the usual sentence, no session")
    yes("twin" not in users(s), "two entries for one name: no account made")
    same(login(s.port, "admin", web.PASSWORD)[0], 303, "two entries for one name: the local administrator signs in")
NESTED = {"ldap_uri": f"ldap://127.0.0.1:{ldap_port}", "ldap_user_search_base": "ou=people,dc=example,dc=org",
          "ldap_group_search_base": "ou=groups,dc=example,dc=org", "ldap_group_type": "nested", "ldap_mirror_groups": "on"}
setting({**NESTED, "ldap_superuser_group": "gc", "ldap_bind_password": "bind-test-secret-55"})
with web.Site(sys.argv[1]) as s:
    s.expected_log = LOGGED
    same(login(s.port, "erin", "erin-pass")[0], 303, "nested: erin signs in")
    same(groups_of(s, "erin"), ["ga", "gb", "gc"], "nested: groups in groups followed, the ring ends")
    same(superuser(s, "erin"), True, "nested: administrator through the outer group gc")
    same(login(s.port, "frank", "frank-pass")[0], 303, "nested: frank signs in")
    same(superuser(s, "frank"), False, "nested: frank, in gx only, is no administrator")
    system = s.page("/core/system/")[1]
    yes("ldap_bind_password" in system and "(set)" in system and "bind-test-secret-55" not in system, "settings page: the LDAP bind password is (set), not shown")
setting({**NESTED, "ldap_superuser_group": "top"})
with web.Site(sys.argv[1]) as s:
    s.expected_log = LOGGED
    same(login(s.port, "zed", "zed-pass")[0], 303, "more than 50 groups: zed signs in")
    same(len(groups_of(s, "zed")), 61, "more than 50 groups: all 60 and top are mirrored")
    same(superuser(s, "zed"), True, "more than 50 groups: administrator through m55, found by the second search")
server.shutdown()
# A group filter that does not name the person would make everyone a member of every group: the server does not start with it.
import subprocess, tempfile
with tempfile.TemporaryDirectory() as folder:
    env = {**os.environ, "NBX_LDAP_GROUP_FILTER": "(objectClass=groupOfNames)"}
    ran = subprocess.run([sys.argv[1], "serve", folder + "/none.sqlite", "1"], env=env, capture_output=True, text=True, timeout=20)
    yes(ran.returncode != 0 and "must contain %(user)s" in ran.stderr + ran.stdout, f"a group filter without the person is refused: {ran.stderr[-200:]}")
web.done()
