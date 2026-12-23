"""Amazon S3 as a data source, over HTTP. A small S3 server here checks every signature itself, with the example keys of AWS's documentation."""
import hashlib, hmac, http.server, json, os, re, sys, threading, time, urllib.parse
from xml.sax.saxutils import escape
import web
from web import same, yes

ACCESS, SECRET = "AKIAIOSFODNN7EXAMPLE", "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY"
BUCKET, EMPTY = "nbx-test-bucket", hashlib.sha256(b"").hexdigest()
OBJECTS = {"configs/base.yaml": b"ntp: [10.0.0.1]\n", "configs/sub/router.j2": b"hostname {{ device.name }}\n", "configs/with space & more.txt": b"and more",
           "configs/picture.bin": b"\xff\x00\xfe", "configs/.hidden": b"no", "configs/skip.log": b"no", "configs/folder/": b"", "other/x.yaml": b"outside"}
seen = {"lists": 0, "gets": 0, "refused": 0, "endless": 0}


def expected(path, query, headers, names, secret):
    """The signature as AWS defines it, written here separately from the program's own code."""
    canonical = "\n".join(["GET", path, "&".join(sorted(p for p in query.split("&") if p)), "".join(f"{n}:{headers[n].strip()}\n" for n in names), ";".join(names), EMPTY])
    day = headers["x-amz-date"][:8]
    scope = f"{day}/us-east-1/s3/aws4_request"
    to_sign = f"AWS4-HMAC-SHA256\n{headers['x-amz-date']}\n{scope}\n{hashlib.sha256(canonical.encode()).hexdigest()}"
    key = ("AWS4" + secret).encode()
    for part in (day, "us-east-1", "s3", "aws4_request"):
        key = hmac.new(key, part.encode(), hashlib.sha256).digest()
    signature = hmac.new(key, to_sign.encode(), hashlib.sha256).hexdigest()
    return f"AWS4-HMAC-SHA256 Credential={ACCESS}/{scope}, SignedHeaders={';'.join(names)}, Signature={signature}"


class Bucket(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def answer(self, status, body, kind="application/xml"):
        self.send_response(status), self.send_header("Content-Type", kind), self.send_header("Content-Length", str(len(body))), self.end_headers(), self.wfile.write(body)

    def refuse(self):
        seen["refused"] += 1
        self.answer(403, b"<Error><Code>SignatureDoesNotMatch</Code><Message>The request signature we calculated does not match the signature you provided.</Message></Error>")

    def do_GET(self):
        raw, _, query = self.path.partition("?")
        headers = {k.lower(): v.strip() for k, v in self.headers.items()}
        auth = headers.get("authorization", "")
        signed = re.search(r"SignedHeaders=([^,]+)", auth)
        names = signed[1].split(";") if signed else []
        if not auth.startswith(f"AWS4-HMAC-SHA256 Credential={ACCESS}/") or not {"host", "x-amz-date", "x-amz-content-sha256"} <= set(names):
            return self.refuse()
        if auth != expected(raw, query, headers, names, SECRET):
            return self.refuse()
        if raw == "/nbx-redirect":  # a redirect to the real bucket, which must not be followed
            self.send_response(302), self.send_header("Location", f"http://127.0.0.1:{self.server.server_port}/{BUCKET}/configs"), self.send_header("Content-Length", "0"), self.end_headers()
            return
        if raw == "/nbx-endless":  # a listing that never ends: every page is empty and says there is more
            seen["endless"] += 1
            token = int(urllib.parse.parse_qs(query).get("continuation-token", ["0"])[0])
            return self.answer(200, f"<ListBucketResult><IsTruncated>true</IsTruncated><NextContinuationToken>{token + 1}</NextContinuationToken></ListBucketResult>".encode())
        if raw == "/nbx-big":  # the listing says 3 bytes; the object goes on for 64 MB
            return self.answer(200, b"<ListBucketResult><IsTruncated>false</IsTruncated><Contents><Key>configs/big.bin</Key><Size>3</Size></Contents></ListBucketResult>")
        if raw == "/nbx-big/configs/big.bin":
            try:
                self.send_response(200), self.send_header("Content-Type", "application/octet-stream"), self.end_headers()
                for _ in range(64):
                    self.wfile.write(b"x" * (1 << 20))
            except OSError:
                pass  # the client stopped reading at its limit
            return
        if raw == f"/{BUCKET}":
            seen["lists"] += 1
            params = {k: urllib.parse.unquote(v) for k, _, v in (p.partition("=") for p in query.split("&"))}
            prefix, start = params.get("prefix", ""), int(params.get("continuation-token", "0"))
            keys = sorted(k for k in OBJECTS if k.startswith(prefix))
            page = keys[start:start + 2]  # two per page, so that paging is used
            more = start + 2 < len(keys)
            body = "".join(f"<Contents><Key>{escape(k)}</Key><Size>{len(OBJECTS[k])}</Size></Contents>" for k in page)
            body += f"<NextContinuationToken>{start + 2}</NextContinuationToken>" if more else ""
            return self.answer(200, f'<?xml version="1.0"?><ListBucketResult><Name>{BUCKET}</Name><IsTruncated>{"true" if more else "false"}</IsTruncated>{body}</ListBucketResult>'.encode())
        if raw.startswith(f"/{BUCKET}/"):
            seen["gets"] += 1
            key = urllib.parse.unquote(raw[len(BUCKET) + 2:])
            if key in OBJECTS:
                return self.answer(200, OBJECTS[key], "application/octet-stream")
            return self.answer(404, b"<Error><Code>NoSuchKey</Code><Message>The specified key does not exist.</Message></Error>")
        self.answer(404, b"<Error><Code>NoSuchBucket</Code><Message>The specified bucket does not exist.</Message></Error>")


bucket = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Bucket)
threading.Thread(target=bucket.serve_forever, daemon=True).start()
url = f"http://127.0.0.1:{bucket.server_port}/{BUCKET}/configs"
keys = {"aws_access_key_id": ACCESS, "aws_secret_access_key": SECRET}


def settle(s, id):
    for _ in range(300):
        got = s.api("GET", f"/api/core/data-sources/{id}/")[1]
        if got["status"]["value"] not in ("queued", "syncing"):
            return got
        time.sleep(0.1)
    return got


# Internal networks are refused unless the owner allows them (private_feeds, shared with news feeds)
os.environ.pop("NBX_PRIVATE_FEEDS", None)
with web.Site(sys.argv[1]) as s:
    source = s.add("/api/core/data-sources/", {"name": "s3", "type": "amazon-s3", "source_url": url, "parameters": keys})
    s.api("POST", f"/api/core/data-sources/{source}/sync/")
    got = settle(s, source)
    same(got["status"]["value"], "failed", "a bucket on this computer is refused by default")
    yes("internal networks" in s.page(f"/core/data-sources/{source}/")[1], "and the page says why")
os.environ["NBX_PRIVATE_FEEDS"] = "on"

with web.Site(sys.argv[1]) as s:
    post = lambda **d: s.api("POST", "/api/core/data-sources/", {"name": "x", "type": "amazon-s3", **d})[0]
    same(post(source_url=url), 400, "the keys are needed")
    same(post(source_url=url, parameters={"aws_access_key_id": ACCESS}), 400, "and the secret")
    same(post(source_url=url, parameters={**keys, "username": "me"}), 400, "no other parameters")
    same(post(source_url="https://u:p@s3.eu-central-1.amazonaws.com/bucket", parameters=keys), 400, "no credentials in the address")
    same(post(source_url="https://s3.eu-central-1.amazonaws.com/", parameters=keys), 400, "a bucket is needed")
    same(post(source_url="ftp://x/bucket", parameters=keys), 400, "http or https only")
    same(post(source_url=url + "?x=1", parameters=keys), 400, "no query")

    # A bucket with paging, ignore rules and keys that need encoding
    source = s.add("/api/core/data-sources/", {"name": "s3", "type": "amazon-s3", "source_url": url, "ignore_rules": "*.log", "parameters": keys})
    s.api("POST", f"/api/core/data-sources/{source}/sync/")
    got = settle(s, source)
    same((got["status"]["value"], got["file_count"]), ("completed", 4), "done")
    files = {f["path"]: f["id"] for f in s.api("GET", f"/api/core/data-files/?source_id={source}")[1]["results"]}
    same(sorted(files), ["configs/base.yaml", "configs/picture.bin", "configs/sub/router.j2", "configs/with space & more.txt"], "the files; hidden, ignored and folder keys are left out")
    yes(seen["lists"] >= 2, "a listing of several pages")
    yes("ntp: [10.0.0.1]" in s.page(f"/core/data-files/{files['configs/base.yaml']}/")[1], "the content of a file")
    yes(s.api("GET", f"/api/core/data-files/{files['configs/picture.bin']}/")[0] == 200, "a binary one too")

    # A wrong secret, then the right one
    s.api("PATCH", f"/api/core/data-sources/{source}/", {"parameters": {**keys, "aws_secret_access_key": "not-the-secret"}})
    s.api("POST", f"/api/core/data-sources/{source}/sync/")
    got = settle(s, source)
    same(got["status"]["value"], "failed", "a wrong secret fails")
    yes("SignatureDoesNotMatch" in s.page(f"/core/data-sources/{source}/")[1], "and the answer is said")
    s.api("PATCH", f"/api/core/data-sources/{source}/", {"parameters": keys})
    s.api("POST", f"/api/core/data-sources/{source}/sync/")
    same(settle(s, source)["status"]["value"], "completed", "the right one works again")

    # A redirect is not followed; a listing that never ends stops at a limit; an object that goes on stops at the size limit
    lists = seen["lists"]
    redirect = s.add("/api/core/data-sources/", {"name": "redirect", "type": "amazon-s3", "source_url": url.replace(BUCKET, "nbx-redirect"), "parameters": keys})
    s.api("POST", f"/api/core/data-sources/{redirect}/sync/")
    same(settle(s, redirect)["status"]["value"], "failed", "a redirect fails")
    same(seen["lists"], lists, "and is not followed")
    endless = s.add("/api/core/data-sources/", {"name": "endless", "type": "amazon-s3", "source_url": url.replace(BUCKET, "nbx-endless"), "parameters": keys})
    s.api("POST", f"/api/core/data-sources/{endless}/sync/")
    same(settle(s, endless)["status"]["value"], "failed", "a listing that never ends fails")
    yes("more than 500 pages" in s.page(f"/core/data-sources/{endless}/")[1], "at a limit of pages")
    yes(seen["endless"] <= 501, "and the server is asked no more than that")
    big = s.add("/api/core/data-sources/", {"name": "big", "type": "amazon-s3", "source_url": url.replace(BUCKET, "nbx-big"), "parameters": keys})
    s.api("POST", f"/api/core/data-sources/{big}/sync/")
    same(settle(s, big)["status"]["value"], "failed", "an object larger than its stated size fails")
    yes("32 MB" in s.page(f"/core/data-sources/{big}/")[1], "at the size limit")

    # The secret stays out of pages and of the change log; the API shows what the original shows
    entries = [c["id"] for c in s.api("GET", "/api/core/object-changes/?limit=200")[1]["results"]]
    log = "".join(s.ask("GET", f"/api/core/object-changes/{i}/")[1] + s.page(f"/core/changelog/{i}/")[1] for i in entries)
    yes(SECRET not in log and "not-the-secret" not in log, "the secret is not in the change log")
    yes("***CHANGED***" in log and "********" in log, "where it is marked")
    yes(SECRET not in s.page(f"/core/data-sources/{source}/")[1], "and not on the page")
    yes(SECRET not in s.page(f"/core/data-files/{files['configs/base.yaml']}/")[1], "nor on the file's page")
    same(s.api("POST", f"/api/core/data-sources/{source}/sync/")[0], 200, "and it can be synced again")
yes(SECRET not in s.log and "not-the-secret" not in s.log, "the secret is in no server log")
web.done()
