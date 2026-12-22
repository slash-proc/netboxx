"""Sign in to our server as admin with the password in NBX_ADMIN_PASSWORD, for the other tools."""
import http.cookiejar, os, urllib.parse, urllib.request


def sign_in(base):
    opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))
    data = urllib.parse.urlencode({'username': 'admin', 'password': os.environ['NBX_ADMIN_PASSWORD']}).encode()
    with opener.open(base + '/login/', data) as r:
        assert not r.url.endswith('/login/'), 'cannot sign in'
    return opener
