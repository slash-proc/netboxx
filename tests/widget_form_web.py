"""Each widget kind with a text or Markdown field, sent to its add form with an error (no title): the form comes back with its
fields, not a server error. Without the template fix the form crashed on "f.markdown not found"."""
import sys, web
from web import same, yes

KINDS = {"extras.NoteWidget": 'name="content"', "extras.RSSFeedWidget": 'name="feed_url"',
         "extras.ObjectCountsWidget": 'name="filters"', "extras.ObjectListWidget": 'name="url_params"'}
BAD = {"extras.RSSFeedWidget": {"feed_url": "nope"}, "extras.ObjectCountsWidget": {"filters": "[1"}, "extras.ObjectListWidget": {"url_params": "[1"}}  # one bad value each

with web.Site(sys.argv[1]) as s:
    for kind, field in KINDS.items():
        status, text = s.post("/extras/dashboard/widgets/add/", {"widget_class": kind, "title": "", **BAD.get(kind, {})})  # no title, one bad value: refused
        same(status, 400, kind + ": refused with the form again, not a server error")
        yes("<form" in text and field in text, kind + ": the form is shown again with its " + field)
        yes("not found" not in text.lower(), kind + ": no template error text")
    same(s.page("/")[0], 200, "the overview still answers after the refused adds")
web.done()
