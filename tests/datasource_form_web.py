"""The data source form: the parameters of the chosen backend type, a secret that is never shown and is kept when left empty."""
import json, sqlite3, sys, web
from web import same, yes

SECRET = "Sekret-Key-123"
with web.Site(sys.argv[1]) as s:
    add = s.page("/core/data-sources/add/")[1]
    yes('data-backend="amazon-s3"' in add and 'data-backend="git"' in add, "the form has the parameters of each backend type")
    yes('name="backend_aws_secret_access_key"' in add and 'type="password"' in add, "a secret is a password field")
    yes('name="parameters"' not in add, "and the raw JSON is no longer offered")

    same(s.post("/core/data-sources/add/", {"name": "bucket", "type": "amazon-s3", "source_url": "https://example.com/bucket/",
                                            "backend_aws_access_key_id": "AKIAEXAMPLE", "backend_aws_secret_access_key": SECRET,
                                            "backend_username": "ignored"})[0], 303, "an S3 source is saved")
    source = s.api("GET", "/api/core/data-sources/?name=bucket")[1]["results"][0]["id"]
    edit = s.page(f"/core/data-sources/{source}/edit/")[1]
    yes("AKIAEXAMPLE" in edit, "the access key ID is shown")
    yes(SECRET not in edit and 'value="' + SECRET not in edit, "the secret is never shown")
    yes("Leave empty to keep the current one" in edit, "and the page says it stays unless changed")

    same(s.post(f"/core/data-sources/{source}/edit/", {"name": "bucket", "type": "amazon-s3", "source_url": "https://example.com/bucket/",
                                                       "backend_aws_access_key_id": "AKIANEW", "backend_aws_secret_access_key": ""})[0], 303, "an empty secret is kept")
    with sqlite3.connect(f"file:{s.db}?mode=ro", uri=True) as db:  # the API hides parameters, as it hides every secret
        stored = json.loads(db.execute("SELECT parameters FROM core_datasource WHERE id = ?", (source,)).fetchone()[0])
    same(stored, {"aws_access_key_id": "AKIANEW", "aws_secret_access_key": SECRET}, "an empty secret keeps the stored one")

    same(s.post(f"/core/data-sources/{source}/edit/", {"name": "bucket", "type": "git", "source_url": "https://example.com/repo.git",
                                                       "backend_username": "dana", "backend_password": "", "backend_branch": "main"})[0], 303, "switching to git")
    git = s.api("GET", f"/api/core/data-sources/{source}/")[1]
    same((git["type"]["value"], git["source_url"]), ("git", "https://example.com/repo.git"), "the type changes")
    edit = s.page(f"/core/data-sources/{source}/edit/")[1]
    yes('value="dana"' in edit and 'value="main"' in edit, "the git parameters show")
web.done()
