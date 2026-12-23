#!/usr/bin/env python3
"""Sign-in against a real OpenLDAP server (not part of the suite). Usage:
  python3 tests/real_ldap.py build/bin/netbox-cxx [all|trusted|nested|unique|posix|wrongca]
The script does all of it: it makes a CA and a server certificate (made up, in a new temp folder), copies them and the
directory (people alice, bob, ann,lee, jörg, eve*(, dan, frank, carol; groups netbox-users, -admins, -active, netbox-inner)
to ~/nbx-test-signin/ldap on the test host, starts Debian trixie slapd in container nbx-test-ldap (debian:trixie-slim, the
script in START_SH runs slapd there), opens the ssh tunnel (21389 for StartTLS, 21636 for ldaps) and stops both at the end.
"nested" is ldap_group_type = nested (frank gets in and becomes administrator through netbox-inner); "unique" and "posix"
use groupOfUniqueNames and posixGroup. "expired" needs a certificate start_server does not make: not run.
"""
import http.client, os, sqlite3, subprocess, sys, tempfile, time, urllib.parse, web
from web import same, yes

HOST = os.environ.get("NBX_TEST_HOST", "localhost")  # where Docker runs, reached with ssh
CA = os.environ.get("NBX_REAL_CA", "")
BASE = "dc=test,dc=local"
SENTENCE = "That name and password do not match an account."
LOGGED = [r"^LDAP sign-in for .* refused: ", r"^LDAP sign-in for .* failed: ", r"^LDAP server .* failed: "]
PEOPLE = "ou=people,dc=test,dc=local"
GROUPS = "ou=groups,dc=test,dc=local"
COMMON = ["ldap_bind_dn = cn=netbox,dc=test,dc=local", "ldap_bind_password = bindpw",
          f"ldap_user_search_base = {PEOPLE}", "ldap_user_filter = (uid=%(user)s)", f"ldap_group_search_base = {GROUPS}",
          "ldap_group_type = groupOfNames", "ldap_mirror_groups = on", "ldap_require_group = netbox-users",
          "ldap_superuser_group = netbox-admins", "ldap_active_group = netbox-active",
          "ldap_attributes = first_name=givenName, last_name=sn, email=mail"]


def send(port, path, method="GET", form=None, headers=None):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=30)
    body = urllib.parse.urlencode(form).encode() if form is not None else None
    hdr = dict(headers or {})
    if body is not None: hdr["Content-Type"] = "application/x-www-form-urlencoded"
    conn.request(method, path, body=body, headers=hdr)
    r = conn.getresponse()
    text = r.read().decode(errors="replace")
    conn.close()
    return r.status, r.getheaders(), text


def login(port, name, password):
    t = time.time()
    status, headers, text = send(port, "/login/", "POST", {"username": name, "password": password})
    print(f"  {name!r}: {status} in {time.time() - t:.1f} s", flush=True)
    cookie = next((v.split(";")[0] for k, v in headers if k.lower() == "set-cookie" and "=" in v), "")
    return status, cookie, text


def refused(port, name, password, what):
    status, cookie, text = login(port, name, password)
    same(status, 401, f"{what}: refused")
    yes(SENTENCE in text and not cookie, f"{what}: the usual sentence, no session")


def admitted(port, name, password, what):
    status, cookie, _ = login(port, name, password)
    same(status, 303, f"{what}: signed in")
    return cookie


def users(s):
    return {u["username"]: u for u in s.api("GET", "/api/users/users/?limit=500")[1]["results"]}


def is_super(s, name):
    row = sqlite3.connect(s.db).execute("SELECT is_superuser FROM users_user WHERE username = ?1", (name,)).fetchone()
    return row is not None and row[0] == 1


def groups(s):
    return {g["name"] for g in s.api("GET", "/api/users/groups/?limit=500")[1]["results"]}


def mod(ldif):
    """Changes the directory on the test host (test server only)."""
    r = subprocess.run(["ssh", "-o", "BatchMode=yes", HOST, "docker exec -i nbx-test-ldap ldapmodify -x -H ldap://localhost "
                        "-D cn=admin,dc=test,dc=local -w adminpw"], input=ldif, text=True, capture_output=True)
    if r.returncode not in (0, 16, 20):  # 20: value already there, 16: value not there (a run left it so)
        raise RuntimeError(r.stderr)


def member(group, who, add):
    kind = "add" if add else "delete"
    mod(f"dn: cn={group},{GROUPS}\nchangetype: modify\n{kind}: member\nmember: uid={who},{PEOPLE}\n")


def conf(uri, *extra, group_type="groupOfNames", ca=None):
    lines = COMMON + [f"ldap_uri = {uri}", f"ldap_ca_file = {ca or CA}", *extra]
    return "\n".join(l.replace("ldap_group_type = groupOfNames", f"ldap_group_type = {group_type}") for l in lines) + "\n"


PEOPLE_DATA = {"alice": ("alicepw", "Alice", "Liddell"), "bob": ("bobpw", "Bob", "Builder"), "ann,lee": ("annpw", "Ann", "Lee"),
               "jörg": ("joergpw", "Jörg", "Test"), "eve*(": ("evepw", "Eve", "Star"), "dan": ("danpw", "Dan", "Inactive"),
               "frank": ("frankpw", "Frank", "Poole"), "carol": ("carolpw", "Carol", "Danvers")}
START_SH = """#!/bin/sh
# Test server only, in a fresh container: made-up people, groups and certificates.
set -e
export DEBIAN_FRONTEND=noninteractive
printf '%s\\n' 'slapd slapd/no_configuration boolean false' 'slapd slapd/domain string test.local' 'slapd slapd/password1 password adminpw' 'slapd slapd/password2 password adminpw' 'slapd slapd/purge_database boolean true' 'slapd slapd/backend select MDB' | debconf-set-selections
apt-get update -qq >/dev/null
apt-get install -y -qq slapd ldap-utils >/dev/null
install -d -o openldap -g openldap /run/slapd
kill "$(cat /run/slapd/slapd.pid 2>/dev/null)" 2>/dev/null || true
sleep 2
install -d /etc/ldap/tls
cp /work/server.pem /etc/ldap/tls/server.pem
install -o openldap -g openldap -m 600 /work/server.key /etc/ldap/tls/server.key
slapd -h "ldap:/// ldapi:///" -u openldap -g openldap
sleep 2
ldapmodify -Y EXTERNAL -H ldapi:/// -f /work/tls.ldif
ldapadd -x -H ldap://localhost -D cn=admin,dc=test,dc=local -w adminpw -f /work/data.ldif
kill "$(cat /run/slapd/slapd.pid)"
sleep 2
slapd -h "ldap:/// ldaps:/// ldapi:///" -u openldap -g openldap
sleep 2
touch /work/ready
while :; do sleep 3600; done
"""
TLS_LDIF = """dn: cn=config
changetype: modify
add: olcTLSCACertificateFile
olcTLSCACertificateFile: /work/ca.pem
-
add: olcTLSCertificateFile
olcTLSCertificateFile: /etc/ldap/tls/server.pem
-
add: olcTLSCertificateKeyFile
olcTLSCertificateKeyFile: /etc/ldap/tls/server.key
"""


def person_dn(uid):
    return "uid=" + uid.replace(",", "\\,") + "," + PEOPLE


def directory_ldif():
    out = [f"dn: {PEOPLE}\nobjectClass: organizationalUnit\nou: people\n", f"dn: {GROUPS}\nobjectClass: organizationalUnit\nou: groups\n",
           f"dn: cn=netbox,{BASE}\nobjectClass: organizationalRole\ncn: netbox\nuserPassword: bindpw\n"]
    for uid, (password, first, last) in PEOPLE_DATA.items():
        out.append(f"dn: {person_dn(uid)}\nobjectClass: inetOrgPerson\nuid: {uid}\ncn: {first} {last}\nsn: {last}\n"
                   f"givenName: {first}\nmail: {first.lower().replace("ö", "oe")}@test.local\nuserPassword: {password}\n")

    def group(cn, cls, members, attr="member", extra=""):
        out.append(f"dn: cn={cn},{GROUPS}\nobjectClass: {cls}\ncn: {cn}\n" + "".join(f"{attr}: {m}\n" for m in members) + extra)
    people = [person_dn(u) for u in ("alice", "bob", "ann,lee", "jörg", "eve*(", "carol")]
    inner = f"cn=netbox-inner,{GROUPS}"
    group("netbox-inner", "groupOfNames", [person_dn("frank")])  # frank is in this group only
    out[2] = out[2].replace("objectClass: organizationalRole", "objectClass: organizationalRole\nobjectClass: simpleSecurityObject")
    group("netbox-users", "groupOfNames", people + [inner])
    group("netbox-admins", "groupOfNames", [person_dn("alice"), inner])
    group("netbox-active", "groupOfNames", people + [person_dn("frank")])
    group("uniq-admins", "groupOfUniqueNames", [person_dn("alice")], "uniqueMember")
    group("posix-admins", "posixGroup", ["alice"], "memberUid", "gidNumber: 3001\n")
    return "\n".join(out)


def start_server(folder):
    """Makes the certificates (CA, a second CA for wrongca, server) and the data in folder, starts the container on the test host
    and the tunnel; returns the tunnel once slapd has been restarted with ldaps."""
    global CA
    CA = folder + "/ca.pem"
    for name, path in (("ca", CA), ("other", CA + ".other")):
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", f"{folder}/{name}.key", "-out", path,
                        "-days", "2", "-subj", f"/CN=test {name} CA"], check=True, capture_output=True)
    subprocess.run(["openssl", "req", "-newkey", "rsa:2048", "-nodes", "-keyout", folder + "/server.key", "-out", folder + "/server.csr",
                    "-subj", "/CN=127.0.0.1"], check=True, capture_output=True)
    with open(folder + "/san.ext", "w") as f:
        f.write("subjectAltName=IP:127.0.0.1,DNS:localhost\n")
    subprocess.run(["openssl", "x509", "-req", "-in", folder + "/server.csr", "-CA", CA, "-CAkey", folder + "/ca.key", "-CAcreateserial",
                    "-out", folder + "/server.pem", "-days", "2", "-extfile", folder + "/san.ext"], check=True, capture_output=True)
    for name, text in (("start.sh", START_SH), ("tls.ldif", TLS_LDIF), ("data.ldif", directory_ldif())):
        with open(f"{folder}/{name}", "w") as f:
            f.write(text)
    ssh("mkdir -p nbx-test-signin/ldap && rm -f nbx-test-signin/ldap/ready")
    files = ["ca.pem", "server.pem", "server.key", "start.sh", "tls.ldif", "data.ldif"]
    subprocess.run(["scp", "-q", "-o", "BatchMode=yes", *[f"{folder}/{f}" for f in files], f"{HOST}:nbx-test-signin/ldap/"], check=True)
    started = ssh("docker rm -f nbx-test-ldap >/dev/null 2>&1; docker run -d --name nbx-test-ldap --memory 512m -p 127.0.0.1:1389:389 -p 127.0.0.1:1636:636 "
                  "-v $HOME/nbx-test-signin/ldap:/work debian:trixie-slim sh -c 'sh -x /work/start.sh > /work/start.log 2>&1'")
    if started.returncode:
        raise RuntimeError("docker run failed: " + started.stderr[-300:])
    tunnel = subprocess.Popen(["ssh", "-N", "-o", "BatchMode=yes", "-o", "ExitOnForwardFailure=yes", "-L", "127.0.0.1:21389:127.0.0.1:1389",
                               "-L", "127.0.0.1:21636:127.0.0.1:1636", HOST])
    for _ in range(300):
        if ssh("docker exec nbx-test-ldap test -f /work/ready").returncode == 0:
            return tunnel
        if not ssh("docker ps -q -f name=nbx-test-ldap").stdout.strip():
            raise RuntimeError("the container stopped; see start.log in ~/nbx-test-signin/ldap on the test host")
        time.sleep(3)
    tunnel.kill()
    raise RuntimeError("slapd does not start within 15 minutes")


def ssh(command):
    return subprocess.run(["ssh", "-o", "BatchMode=yes", HOST, command], capture_output=True, text=True, timeout=900)


def main(binary, mode):
    if mode == "nested":
        with web.Site(binary, conf=conf("ldaps://127.0.0.1:21636", group_type="nested")) as s:
            s.expected_log = LOGGED
            admitted(s.port, "frank", "frankpw", "nested: frank, in netbox-inner only, signs in")
            yes(is_super(s, "frank"), "nested: frank is administrator through netbox-inner in netbox-admins")
            admitted(s.port, "bob", "bobpw", "nested: bob signs in")
            yes(not is_super(s, "bob"), "nested: bob is no administrator")
            refused(s.port, "dan", "danpw", "nested: dan is not active")
        web.done()
        return
    if mode in ("unique", "posix"):
        group_type, admins = {"unique": ("groupOfUniqueNames", "uniq-admins"), "posix": ("posixGroup", "posix-admins")}[mode]
        text = "\n".join(["ldap_uri = ldaps://127.0.0.1:21636", f"ldap_ca_file = {CA}", "ldap_bind_dn = cn=netbox,dc=test,dc=local",
                          "ldap_bind_password = bindpw", f"ldap_user_search_base = {PEOPLE}", "ldap_user_filter = (uid=%(user)s)",
                          f"ldap_group_search_base = {GROUPS}", f"ldap_group_type = {group_type}", "ldap_mirror_groups = on",
                          f"ldap_superuser_group = {admins}"]) + "\n"
        with web.Site(binary, conf=text) as s:
            s.expected_log = LOGGED
            admitted(s.port, "alice", "alicepw", f"{group_type}: alice signs in")
            yes(is_super(s, "alice"), f"{group_type}: administrator through {admins}")
            admitted(s.port, "bob", "bobpw", f"{group_type}: bob signs in")
            yes(not is_super(s, "bob"), f"{group_type}: bob is no administrator")
        web.done()
        return
    if mode == "expired":
        with web.Site(binary, conf=conf("ldaps://127.0.0.1:21636")) as s:
            s.expected_log = LOGGED
            refused(s.port, "alice", "alicepw", "expired server certificate")
        web.done()
        return
    if mode == "wrongca":
        with web.Site(binary, conf=conf("ldaps://127.0.0.1:21636", ca=CA + ".other")) as s:
            s.expected_log = LOGGED
            refused(s.port, "alice", "alicepw", "ldaps with a wrong CA")
        with web.Site(binary, conf=conf("ldap://127.0.0.1:21389", "ldap_start_tls = on", ca=CA + ".other")) as s:
            s.expected_log = LOGGED
            refused(s.port, "alice", "alicepw", "StartTLS with a wrong CA")
        web.done()
        return

    with web.Site(binary, conf=conf("ldaps://127.0.0.1:21636")) as s:
        s.expected_log = LOGGED
        port = s.port
        admitted(port, "alice", "alicepw", "right password (ldaps, trusted)")
        refused(port, "alice", "wrongpw", "wrong password")
        refused(port, "alice", "", "empty password")
        for name, pw in [("ann,lee", "annpw"), ("jörg", "joergpw"), ("eve*(", "evepw"), ("bob", "bobpw")]:
            admitted(port, name, pw, f"name {name!r}")
        refused(port, "dan", "danpw", "inactive (not in netbox-active)")
        refused(port, "frank", "frankpw", "member of an inner group only, with groupOfNames")
        refused(port, "*)(uid=*", "alicepw", "filter characters in the name")
        u = users(s)
        yes("jörg" in u and "ann,lee" in u and "eve*(" in u, "names with umlauts, comma and *( kept")
        same(u["alice"].get("email"), "alice@test.local", "attribute mail read")
        same(u["alice"].get("first_name"), "Alice", "attribute givenName read")
        yes({"netbox-users", "netbox-admins", "netbox-active"} <= groups(s), "groups mirrored")
        yes(is_super(s, "alice"), "group netbox-admins: alice is administrator")
        member("netbox-admins", "bob", True)
        member("netbox-admins", "alice", False)
        admitted(port, "alice", "alicepw", "after admin group lost")
        yes(not is_super(s, "alice"), "group lost: alice no longer administrator")
        member("netbox-admins", "alice", True)
        admitted(port, "alice", "alicepw", "after admin group regained")
        yes(is_super(s, "alice"), "group regained: alice administrator again")
        member("netbox-users", "bob", False)
        refused(port, "bob", "bobpw", "required group lost")
        member("netbox-users", "bob", True)
        admitted(port, "bob", "bobpw", "required group back")
        mod(f"dn: uid=bob,{PEOPLE}\nchangetype: modify\nreplace: userPassword\nuserPassword: bobnew\n")
        refused(port, "bob", "bobpw", "old password after change")
        admitted(port, "bob", "bobnew", "new password")
        mod(f"dn: uid=bob,{PEOPLE}\nchangetype: modify\nreplace: userPassword\nuserPassword: bobpw\n")
        # The server stopped (paused): an answer within 10 s; the local administrator still gets in.
        t = time.time()
        refused(port, "carol", "wrongpw", "baseline: wrong password, server up")
        print(f"baseline answer {time.time() - t:.1f} s")
        subprocess.run(["ssh", "-o", "BatchMode=yes", HOST, "docker pause nbx-test-ldap"], check=True)
        try:
            t = time.time()
            refused(port, "carol", "carolpw", "server paused")
            took = time.time() - t
            print(f"paused answer {took:.1f} s")
            yes(took < 10.5, f"server paused: answer in {took:.1f} s")
            admitted(port, "admin", web.PASSWORD, "local administrator while the server is paused")
        finally:
            subprocess.run(["ssh", "-o", "BatchMode=yes", HOST, "docker unpause nbx-test-ldap"], check=True)

    with web.Site(binary, conf=conf("ldap://127.0.0.1:21389", "ldap_start_tls = on")) as s:
        s.expected_log = LOGGED
        admitted(s.port, "alice", "alicepw", "StartTLS, trusted")
        refused(s.port, "alice", "wrongpw", "StartTLS wrong password")
    web.done()


if __name__ == "__main__":
    binary, mode = os.path.abspath(sys.argv[1]), sys.argv[2] if len(sys.argv) > 2 else "all"
    if CA: sys.exit(main(binary, mode))  # one of the runs below: the server is there already
    folder = tempfile.mkdtemp(prefix="nbx-ldap-")
    tunnel = start_server(folder)
    try:
        def run(m): return subprocess.Popen([sys.executable, "-u", __file__, binary, m], env={**os.environ, "NBX_REAL_CA": CA}, stdout=open(f"{folder}/{m}.txt", "w"), stderr=subprocess.STDOUT)
        # Those that only read run side by side; "trusted" changes groups and pauses the server, so it runs alone.
        readers = ["nested", "unique", "posix", "wrongca"] if mode == "all" else [mode]
        results = {m: p.wait() for m, p in [(m, run(m)) for m in readers]}
        if mode == "all": results["trusted"] = run("trusted").wait()
        for m, code in results.items():
            lines = open(f"{folder}/{m}.txt").read().splitlines()
            print(m, "ok" if code == 0 else "FAILED", lines[-1] if lines else "", *([] if code == 0 else lines[-15:]), sep="\n   ")
    finally:
        tunnel.kill()
        ssh("docker rm -f nbx-test-ldap; rm -r nbx-test-signin/ldap && rmdir nbx-test-signin")  # made by start_server
    sys.exit(any(results.values()))
