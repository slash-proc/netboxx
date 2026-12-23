"""The program as "cmake --install" leaves it: every file it reads while running is there."""
import os, subprocess, sys, tempfile, web
from web import same, yes

with tempfile.TemporaryDirectory() as folder:
    subprocess.run(["cmake", "--install", os.path.dirname(os.path.abspath(sys.argv[1])), "--prefix", folder], check=True, stdout=subprocess.DEVNULL)
    os.environ["NBX_ROOT"] = folder + "/share/netbox-cxx"
    with web.Site(folder + "/bin/netbox-cxx") as s:
        status, html = s.page("/dcim/sites/import/")
        yes(status == 200 and "time_zone" in html, "import knows its columns")
        ids = [s.add("/api/dcim/sites/", {"name": n, "slug": n}) for n in ("a", "b")]
        yes("/dcim/sites/edit/" in s.page("/dcim/sites/")[1], "lists offer to edit several")
        status, html = s.post("/dcim/sites/edit/", {"pk": ids})
        yes(status == 200 and 'name="status"' in html, "bulk edit knows its fields")
        for name, value in (("IATA", "MUC"), ("ISO_3166", "DE"), ("UN_LOCODE", "DE-MUC")):
            chosen = s.add("/api/extras/custom-field-choice-sets/", {"name": name, "base_choices": name, "extra_choices": []})
            status, found = s.api("GET", f"/api/extras/custom-field-choice-sets/{chosen}/choices/?q={value}")
            yes(status == 200 and value in [x["id"] for x in found["results"]], f"the list {name}")
            yes(s.api("GET", f"/api/extras/custom-field-choice-sets/{chosen}/")[1]["choices_count"] >= found["count"], f"{name}: counted")
        same([p for p in ("/", "/core/api/", "/static/app.css", "/static/app.js", "/static/drawings.css") if s.page(p)[0] != 200], [], "pages and styles")
web.done()
