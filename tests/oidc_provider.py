"""A small OpenID Connect provider for the sign-in tests: discovery, keys, authorize, token. Local only; RS256 with a made key (openssl)."""
import base64, http.server, json, hashlib, subprocess, tempfile, threading, time, urllib.parse

CLIENT, SECRET = "netbox", "sso-test-secret-91"


def b64(data):
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode()


class Provider:
    def __init__(self):
        self.folder = tempfile.TemporaryDirectory()
        self.key = self.folder.name + "/key.pem"
        subprocess.run(["openssl", "genrsa", "-out", self.key, "2048"], check=True, capture_output=True)
        modulus = subprocess.run(["openssl", "rsa", "-in", self.key, "-noout", "-modulus"], check=True, capture_output=True, text=True).stdout
        self.n = b64(bytes.fromhex(modulus.strip().split("=", 1)[1]))
        self.codes = {}  # code -> what the authorize request asked for
        self.nonce = None  # set to test a wrong nonce in the id token
        self.user = {"sub": "idp-1", "preferred_username": "alice", "email": "alice@example.com", "email_verified": True}
        self.auth_methods = ["client_secret_basic"]  # advertised; the code exchange must use one of these
        self.userinfo = None  # the userinfo answer when it is not the person's own claims
        self.issuer_claim = None  # the iss of the id token, when another issuer is to be tested
        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.server.provider = self
        self.port = self.server.server_address[1]
        self.issuer = f"http://127.0.0.1:{self.port}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def authorize(self, query):
        """The browser's authorize request: keeps the code's nonce and PKCE challenge, returns where the browser goes back to."""
        q = {k: v[0] for k, v in urllib.parse.parse_qs(query).items()}
        code = b64(hashlib.sha256(f"{q.get('state', '')}{time.time()}".encode()).digest())
        self.codes[code] = {"nonce": q.get("nonce", ""), "challenge": q.get("code_challenge", ""), "redirect": q.get("redirect_uri", ""), "user": dict(self.user)}
        return q["redirect_uri"] + "?" + urllib.parse.urlencode({"code": code, "state": q.get("state", "")})

    def token(self, form, auth):
        """The code exchange: client authentication and PKCE checked; the id token is signed with RS256."""
        entry = self.codes.pop(form.get("code", ""), None)
        basic = auth == "Basic " + base64.b64encode(f"{CLIENT}:{SECRET}".encode()).decode()
        posted = form.get("client_id") == CLIENT and form.get("client_secret") == SECRET
        if entry is None or not (posted if self.auth_methods == ["client_secret_post"] else basic):
            return 400, {"error": "invalid_grant"}
        if b64(hashlib.sha256(form.get("code_verifier", "").encode()).digest()) != entry["challenge"]:
            return 400, {"error": "invalid_grant", "error_description": "PKCE"}
        now = int(time.time())
        claims = {**entry["user"], "iss": self.issuer_claim or self.issuer, "aud": CLIENT, "iat": now, "exp": now + 300, "nonce": self.nonce or entry["nonce"]}
        head = b64(json.dumps({"alg": "RS256", "kid": "k1", "typ": "JWT"}).encode())
        body = b64(json.dumps(claims).encode())
        sig = subprocess.run(["openssl", "dgst", "-sha256", "-sign", self.key], input=f"{head}.{body}".encode(), capture_output=True, check=True).stdout
        return 200, {"access_token": "unused", "token_type": "Bearer", "id_token": f"{head}.{body}.{b64(sig)}"}


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, status, data=None, location=""):
        body = json.dumps(data).encode() if data is not None else b""
        self.send_response(status)
        if location:
            self.send_header("Location", location)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        p, idp = self.path.split("?", 1)[0], self.server.provider
        if p == "/.well-known/openid-configuration":
            return self.reply(200, {"issuer": idp.issuer, "authorization_endpoint": idp.issuer + "/authorize", "token_endpoint": idp.issuer + "/token",
                                    "jwks_uri": idp.issuer + "/jwks", "token_endpoint_auth_methods_supported": idp.auth_methods, "userinfo_endpoint": idp.issuer + "/userinfo"})
        if p == "/jwks":
            return self.reply(200, {"keys": [{"kty": "RSA", "kid": "k1", "alg": "RS256", "use": "sig", "n": idp.n, "e": "AQAB"}]})
        if p == "/userinfo":
            return self.reply(200, idp.userinfo or idp.user)
        if p == "/authorize":
            return self.reply(302, location=idp.authorize(self.path.split("?", 1)[1]))
        self.reply(404, {"error": "not_found"})

    def do_POST(self):
        length = int(self.headers.get("Content-Length", 0))
        form = {k: v[0] for k, v in urllib.parse.parse_qs(self.rfile.read(length).decode()).items()}
        if self.path != "/token":
            return self.reply(404, {"error": "not_found"})
        status, data = self.server.provider.token(form, self.headers.get("Authorization", ""))
        self.reply(status, data)
