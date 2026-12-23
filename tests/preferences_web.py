"""Preferences take effect: page length, paginator placement, striped rows, CSV separator and saved columns, over HTTP."""
import re, sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    for i in range(1, 31):
        s.add("/api/dcim/sites/", {"name": f"Site {i:02d}", "slug": f"site-{i:02d}"})

    def rows(text):
        return len(set(re.findall(r'href="/dcim/sites/(\d+)/"', text)))

    same(rows(s.page("/dcim/sites/")[1]), 30, "without a preference, the usual page length")
    s.post("/user/preferences/", {"pagination.per_page": "25"})
    text = s.page("/dcim/sites/")[1]
    same(rows(text), 25, "page length from the preference")
    yes("1–25 of 30" in text, "the pager agrees")
    same(rows(s.page("/dcim/sites/?per_page=10")[1]), 10, "an explicit per_page wins")
    status, made = s.api("GET", "/api/dcim/sites/")
    same(len(made["results"]), 30, "the REST API does not use the preference")

    base = s.page("/dcim/sites/")[1].count('class="pager"')
    s.post("/user/preferences/", {"pagination.placement": "both"})
    text = s.page("/dcim/sites/")[1]
    same(text.count('class="pager"'), base * 2, "paginator above and below")
    s.post("/user/preferences/", {"pagination.placement": "top"})
    text = s.page("/dcim/sites/")[1]
    yes(text.index('class="pager"') < text.index('class="scroll'), "paginator above the table")
    same(text.count('class="pager"'), base, "only one paginator")
    s.post("/user/preferences/", {"pagination.placement": "bottom"})

    yes("striped" not in s.page("/dcim/sites/")[1], "no striping by default")
    s.post("/user/preferences/", {"ui.tables.striping": "true"})
    yes('class="scroll striped"' in s.page("/dcim/sites/")[1], "striped rows")
    s.post("/user/preferences/", {"ui.tables.striping": ""})
    yes("striped" not in s.page("/dcim/sites/")[1], "striping off again")

    s.post("/user/preferences/", {"csv_delimiter": "semicolon"})
    first = s.page("/dcim/sites/?export=table")[1].split("\n")[0]
    yes(";" in first and "," not in first, "CSV with semicolons")
    s.post("/user/preferences/", {"csv_delimiter": "default"})
    first = s.page("/dcim/sites/?export=table")[1].split("\n")[0]
    yes("," in first, "CSV back to commas")

    before = s.page("/dcim/sites/")[1].count("<th")
    s.post("/dcim/sites/columns/", {"column": ["name"]})
    after = s.page("/dcim/sites/")[1].count("<th")
    yes(after < before, "saved columns change the table")
    s.post("/user/preferences/?clear=SiteTable", {})
    same(s.page("/dcim/sites/")[1].count("<th"), before, "clear brings back the standard columns")
web.done()
