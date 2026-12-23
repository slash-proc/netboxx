"""Counts of a tree are cumulative, as NetBox's: a group counts the sites of its whole subtree (site-groups list), and a person
sees only the sites he may view in those counts.

Usage: group_counts_web.py BINARY (run by the test runner)"""
import re, sys
import web
from web import same, yes


def count_of(text, name):  # the number in the Sites cell of the row named name
    for row in re.findall(r"<tr.*?</tr>", text, re.S):
        words = re.sub(r"<[^>]+>", " ", row).split()
        if name in words and words.index(name) + 1 < len(words):
            return words[words.index(name) + 1]
    return None


with web.Site(sys.argv[1]) as s:
    status, parent = s.api("POST", "/api/dcim/site-groups/", {"name": "Pg", "slug": "pg"})[:2]
    same(status, 201, "parent group is made")
    child = s.api("POST", "/api/dcim/site-groups/", {"name": "Cg", "slug": "cg", "parent": parent["id"]})[1]
    s.api("POST", "/api/dcim/site-groups/", {"name": "Grandchild", "slug": "gc", "parent": child["id"]})
    s.api("POST", "/api/dcim/sites/", {"name": "ok-deep", "slug": "ok-deep", "group": child["id"]})
    s.api("POST", "/api/dcim/sites/", {"name": "no-top", "slug": "no-top", "group": parent["id"]})
    text = s.page("/dcim/site-groups/?per_page=50")[1]
    same(count_of(text, "Pg"), "2", "the parent counts its own site and the one in the child")
    same(count_of(text, "Cg"), "1", "the child counts the site in it")
    same(count_of(text, "Grandchild"), "0", "a group with nothing in its subtree counts 0")
    pat = s.user("pat", [("view", ["dcim.sitegroup"]), ("view", ["dcim.site"], {"name__startswith": "ok"})])
    text = pat.page("/dcim/site-groups/?per_page=50")[1]
    same(count_of(text, "Pg"), "1", "a person who sees one site counts only that one in the parent")
    same(count_of(text, "Cg"), "1", "and in the child")
web.done()
