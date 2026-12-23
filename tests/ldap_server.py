"""A small LDAP server for tests: simple bind and search over plain TCP, own BER, a directory kept in memory.

    directory = Directory(); server = start(directory)   # server.server_address[1] is the port
"""
import socketserver, threading

BASE = "dc=example,dc=org"
ENUM = lambda code: tlv(0x0a, bytes([code]))


def tlv(tag, body):
    n = len(body)
    length = bytes([n]) if n < 128 else bytes([0x80 | ((n.bit_length() + 7) // 8)]) + n.to_bytes((n.bit_length() + 7) // 8, "big")
    return bytes([tag]) + length + body


def integer(v):
    return tlv(0x02, v.to_bytes(max(1, (v.bit_length() + 8) // 8), "big", signed=True))


def read_tlv(buf, at=0):
    """(tag, value) of the element at `at`; raises IndexError when it is cut short."""
    tag, n, at = buf[at], buf[at + 1], at + 2
    if n & 0x80:
        k = n & 0x7F
        n, at = int.from_bytes(buf[at:at + k], "big"), at + k
    if at + n > len(buf):
        raise IndexError("cut short")
    return tag, buf[at:at + n]


def items(body):
    out, at = [], 0
    while at < len(body):
        tag, value = read_tlv(body, at)
        out.append((tag, value))
        at += len(tlv(tag, value))
    return out


def split_one(buf):
    """(one complete message, the rest) or None while the bytes are still coming."""
    if len(buf) < 2:
        return None
    n, at = buf[1], 2
    if n & 0x80:
        k = n & 0x7F
        if len(buf) < 2 + k:
            return None
        n, at = int.from_bytes(buf[2:2 + k], "big"), 2 + k
    if len(buf) < at + n:
        return None
    return buf[:at + n], buf[at + n:]


def in_scope(dn, base, scope):
    d, b = dn.lower(), base.lower()
    if scope == 0:
        return d == b
    if scope == 2:
        return d == b or d.endswith("," + b)
    return d.endswith("," + b) and "," not in d[:-len(b) - 1]


def match(tag, value, attrs):
    if tag in (0xA0, 0xA1):
        results = [match(t, v, attrs) for t, v in items(value)]
        return all(results) if tag == 0xA0 else any(results)
    if tag == 0xA2:
        return not match(*items(value)[0], attrs)
    if tag == 0x87:
        return value.decode().lower() in attrs
    if tag == 0xA3:
        (_, name), (_, want) = items(value)
        return any(v.casefold() == want.decode().casefold() for v in attrs.get(name.decode().lower(), []))
    if tag == 0xA4:
        (_, name), (_, subs) = items(value)
        for v in attrs.get(name.decode().lower(), []):
            s, pos, ok = v.casefold(), 0, True
            for t, x in items(subs):
                x = x.decode().casefold()
                if t == 0x80:
                    ok, pos = s.startswith(x), len(x)
                elif t == 0x81:
                    i = s.find(x, pos)
                    ok, pos = i >= 0, i + len(x)
                else:
                    ok = s.endswith(x) and len(s) - len(x) >= pos
                if not ok:
                    break
            if ok:
                return True
        return False
    raise ValueError(f"filter not supported by the test server: {tag:#x}")


class Directory:
    def __init__(self):
        self.entries = {}   # dn -> {attribute in lower case: [values]}
        self.passwords = {}  # dn -> password
        self.binds = []     # the password of each simple bind that reached the server
        self.search_needs_bind = False  # like servers that refuse a search from a connection that has not bound
        self.add("ou=people," + BASE, {"objectClass": ["organizationalUnit"], "ou": ["people"]})
        self.add("ou=groups," + BASE, {"objectClass": ["organizationalUnit"], "ou": ["groups"]})

    def add(self, dn, attrs, password=None):
        self.entries[dn] = {k.lower(): v for k, v in attrs.items()}
        if password is not None:
            self.passwords[dn] = password

    def person(self, uid, password, first, last, mail):
        self.add(f"uid={uid},ou=people,{BASE}", {"objectClass": ["inetOrgPerson"], "uid": [uid], "givenName": [first], "sn": [last], "mail": [mail]}, password)
        return f"uid={uid},ou=people,{BASE}"

    def group(self, cn, members):
        self.add(f"cn={cn},ou=groups,{BASE}", {"objectClass": ["groupOfNames"], "cn": [cn], "member": list(members)})


def answer(msgid, op):
    return tlv(0x30, integer(msgid) + op)


def handle(directory, msgid, op, value, session):
    if op == 0x60:  # bind: an empty password is sent here only by a client that does not check it
        _, name = items(value)[1]
        _, password = items(value)[2]
        name, password = name.decode(), password.decode()
        directory.binds.append(password)
        known = name in directory.passwords and (password == "" or directory.passwords[name] == password)
        session["bound"] = known
        return answer(msgid, tlv(0x61, ENUM(0 if known else 49) + tlv(0x04, b"") + tlv(0x04, b"")))
    if op == 0x63:
        if directory.search_needs_bind and not session["bound"]:
            return answer(msgid, tlv(0x65, ENUM(50) + tlv(0x04, b"") + tlv(0x04, b"")))
        parts = items(value)
        base, scope = parts[0][1].decode(), parts[1][1][0]
        tag, filt = parts[6]
        wanted = [v.decode() for _, v in items(parts[7][1])] if len(parts) > 7 else []
        out = b""
        for dn, attrs in directory.entries.items():
            if in_scope(dn, base, scope) and match(tag, filt, attrs):
                shown = {k: v for k, v in attrs.items() if not wanted or k in [w.lower() for w in wanted]}
                partial = b"".join(tlv(0x30, tlv(0x04, k.encode()) + tlv(0x31, b"".join(tlv(0x04, x.encode()) for x in vals))) for k, vals in shown.items())
                out += answer(msgid, tlv(0x64, tlv(0x04, dn.encode()) + tlv(0x30, partial)))
        return out + answer(msgid, tlv(0x65, ENUM(0) + tlv(0x04, b"") + tlv(0x04, b"")))
    return None  # unbind and anything else: close


def start(directory):
    class Handler(socketserver.BaseRequestHandler):
        def handle(self):
            buf, session = b"", {"bound": False}
            while True:
                data = self.request.recv(65536)
                if not data:
                    return
                buf += data
                while (one := split_one(buf)):
                    msg, buf = one
                    _, body = read_tlv(msg)
                    parts = items(body)
                    msgid = int.from_bytes(parts[0][1], "big", signed=True)
                    op, value = parts[1]
                    reply = handle(directory, msgid, op, value, session)
                    if reply is None:
                        return
                    self.request.sendall(reply)

    server = socketserver.ThreadingTCPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server
