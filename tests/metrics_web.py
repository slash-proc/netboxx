"""Prometheus metrics at /metrics: off answers 404; on answers text format 0.0.4, checked line by line."""
import os, re, sys, urllib.error, urllib.request, web
from web import same, yes

SAMPLE = re.compile(r'^([a-zA-Z_:][a-zA-Z0-9_:]*)(\{[a-zA-Z_][a-zA-Z0-9_]*="(?:[^"\\]|\\.)*"(?:,[a-zA-Z_][a-zA-Z0-9_]*="(?:[^"\\]|\\.)*")*\})? (\S+)$')
TYPES = {"counter", "gauge", "histogram", "summary", "untyped"}


def scrape(port):
    """Status, content type and text; no login, as Prometheus asks."""
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/metrics", timeout=10) as r:
            return r.status, r.headers.get("Content-Type"), r.read().decode()
    except urllib.error.HTTPError as why:
        return why.code, why.headers.get("Content-Type"), ""


def value(text, name, labels=""):
    """The number of one sample, 0 when it is not there."""
    for line in text.splitlines():
        m = SAMPLE.match(line)
        if m and m[1] == name and (m[2] or "") == labels:
            return float(m[3])
    return 0.0


# Off: no metrics at all, and no hint that they exist.
os.environ["NBX_METRICS"] = "off"
with web.Site(sys.argv[1]) as s:
    status, kind, text = scrape(s.port)
    same(status, 404, "off: /metrics is not there")
    same(s.page("/dcim/sites/")[0], 200, "off: the server works")

os.environ["NBX_METRICS"] = "on"
with web.Site(sys.argv[1]) as s:
    status, kind, before = scrape(s.port)
    same(status, 200, "on: /metrics answers")
    yes(kind == "text/plain; version=0.0.4; charset=utf-8", "on: content type of text format 0.0.4")
    yes(before.endswith("\n"), "on: the text ends with a newline")
    gets = value(before, "rest_api_requests_total_by_method_total", '{method="GET"}')
    for _ in range(3):
        s.api("GET", "/api/dcim/sites/")
    s.page("/dcim/sites/")
    missing = s.page("/no-such-page-here/")[0]
    _, _, text = scrape(s.port)
    same(value(text, "rest_api_requests_total_by_method_total", '{method="GET"}') - gets, 3, "on: API GETs are counted, one by one")
    same(value(text, "django_http_responses_total_by_status_total", f'{{status="{missing}"}}') >= 1, True, "on: responses by status")
    same(value(text, "django_http_responses_total_by_status_total", '{status="200"}') >= 4, True, "on: 200s counted")

    # Every line is a comment or a sample; every family is declared before its samples; labels are few.
    declared, families, last = {}, set(), ""
    for n, line in enumerate(text.splitlines(), 1):
        if line.startswith("# HELP "):
            yes(len(line.split(" ", 3)) >= 3, f"line {n}: HELP has a name")
        elif line.startswith("# TYPE "):
            _, _, name, kind_ = line.split(" ")
            yes(kind_ in TYPES and name not in declared, f"line {n}: TYPE {name} {kind_} is new and known")
            declared[name] = kind_
        else:
            m = SAMPLE.match(line)
            yes(m is not None, f"line {n}: a sample: {line[:80]}")
            if not m: continue
            name = m[1]
            base = re.sub(r"_(bucket|sum|count)$", "", name) if declared.get(re.sub(r"_(bucket|sum|count)$", "", name)) == "histogram" else name
            yes(base in declared, f"line {n}: {name} has a TYPE before it")
            try:
                float(m[3])
                ok = True
            except ValueError:
                ok = m[3] in ("+Inf", "-Inf", "NaN")
            yes(ok, f"line {n}: value {m[3]} is a number")
            families.add(name)
            yes(len(m[2] or "") < 200 and "127.0.0.1" not in line, f"line {n}: no address in labels")
    for name in ["django_http_requests_total_by_method_total", "rest_api_requests_total_by_method_total", "django_http_responses_total_by_status_total",
                 "rest_api_requests_total_by_view_method_total", "django_http_responses_total_by_status_view_method_total", "django_http_requests_latency_including_middlewares_seconds_bucket",
                 "django_http_requests_latency_seconds_by_view_method_bucket", "process_resident_memory_bytes", "process_virtual_memory_bytes",
                 "process_cpu_seconds_total", "process_open_fds", "database_size_bytes", "jobs_by_status"]:
        yes(any(f == name or f.startswith(name) for f in families), f"on: {name} is there")

    # Histograms: buckets never go down, and the +Inf bucket is the count.
    series = {}
    for line in text.splitlines():
        m = SAMPLE.match(line) if not line.startswith("#") else None
        if m and m[1] == "django_http_requests_latency_seconds_by_view_method_bucket":
            key = re.sub(r',le="[^"]*"', "", m[2])
            series.setdefault(key, []).append(float(m[3]))
    yes(series, "on: latency has series after requests")
    for key, counts in series.items():
        same(counts, sorted(counts), f"latency buckets grow for {key}")
        same(counts[-1], value(text, "django_http_requests_latency_seconds_by_view_method_count", key), f"+Inf bucket is the count for {key}")

    # The same time steps as django-prometheus, so that dashboards made for NetBox fit
    steps = re.findall(r'latency_including_middlewares_seconds_bucket\{le="([^"]*)"\}', text)
    same(steps, "0.01 0.025 0.05 0.075 0.1 0.25 0.5 0.75 1.0 2.5 5.0 7.5 10.0 25.0 50.0 75.0 +Inf".split(), "time steps of the original")
    total = sum(float(x) for x in re.findall(r"by_view_method_count\{[^}]*\} (\S+)", text))
    same(float(re.search(r"including_middlewares_seconds_count (\S+)", text)[1]), total, "the whole is the sum of its parts")

web.done()
