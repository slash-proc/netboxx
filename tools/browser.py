"""Drive a headless Firefox like a person would: with Browser() as b: p = b.page('http://127.0.0.1:8161'); p.sign_in('admin', pw); p.open('/dcim/sites/add/'); p.fill('Name', 'Rome'); p.save(); p.shot('x.png'); p.problems
By hand: NBX_ADMIN_PASSWORD=... tools/browser.py http://127.0.0.1:8161 /dcim/sites/ [...] [--dark] [--size 1400x1000] [--full] --shots DIR   takes pictures and prints console errors."""
import base64, itertools, json, os, pathlib, re, shutil, signal, socket, struct, subprocess, sys, tempfile, threading, time

PREFS = {'browser.shell.checkDefaultBrowser': False, 'datareporting.policy.dataSubmissionEnabled': False, 'toolkit.telemetry.enabled': False, 'app.update.enabled': False, 'browser.cache.disk.enable': False,
         'browser.sessionstore.resume_from_crash': False, 'dom.ipc.processCount': 2, 'dom.ipc.processPrelaunch.enabled': False, 'network.captive-portal-service.enabled': False, 'network.connectivity-service.enabled': False}
KEYS = {'Enter': '\ue007', 'Tab': '\ue004', 'Escape': '\ue00c', 'Down': '\ue015', 'Up': '\ue013', 'Backspace': '\ue003', 'Shift': '\ue008', 'Control': '\ue009', 'Space': ' '}

# Runs in each page before its own scripts. Finds things by what a person sees: a label, a button's text; or by CSS when it starts with . # [ or has a tag before those.
HELPERS = r'''() => {
  addEventListener('securitypolicyviolation', (e) => console.error(`blocked by the CSP: ${e.violatedDirective} ${e.blockedURI}`));
  addEventListener('htmx:responseError', (e) => console.error(`htmx: ${e.detail.xhr.status} for ${e.detail.pathInfo.requestPath}`));
  addEventListener('htmx:targetError', () => console.error('htmx: no target'));
  addEventListener('error', (e) => { if (e.target !== window) console.error(`cannot load ${e.target.src || e.target.href}`); }, true);
  const seen = (e) => e.getClientRects().length > 0 && getComputedStyle(e).visibility !== 'hidden';
  const words = (e) => (e.innerText || e.getAttribute('aria-label') || '').trim().replace(/\s+/g, ' ');
  const css = (what) => /^([a-z]*[.#[]|[a-z]+[ >:])/.test(what) || /^(h1|main|form|table|body)$/.test(what);
  window.__find = (what, within) => {
    const root = within ? __find(within) : document;
    if (!root) return null;
    if (css(what)) return [...root.querySelectorAll(what)].find(seen) || root.querySelector(what);
    const all = [...root.querySelectorAll('a, button, summary, [role=option], [role=tab], label.tick')].filter(seen);
    return all.find((e) => words(e) === what) || all.find((e) => e.getAttribute('aria-label') === what) || all.find((e) => words(e).startsWith(what)) || null;
  };
  window.__field = (label) => {
    if (css(label)) return document.querySelector(label);
    const plain = (e) => words(e).replace(/\s*\*$/, '');
    const l = [...document.querySelectorAll('label, legend')].filter(seen).find((e) => plain(e) === label);
    if (!l) return [...document.querySelectorAll('input, select, textarea')].find((e) => e.getAttribute('aria-label') === label) || document.getElementsByName(label)[0] || null;
    return l.matches('legend') ? l.parentElement : l.control || document.getElementById(l.htmlFor);
  };
}'''


class Trouble(Exception):
    pass


class Socket:
    """The little of RFC 6455 a local client needs."""
    def __init__(self, port, path):
        self.s = socket.create_connection(('127.0.0.1', port), 10)
        self.s.sendall(f'GET {path} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: {base64.b64encode(os.urandom(16)).decode()}\r\nSec-WebSocket-Version: 13\r\n\r\n'.encode())
        self.f = self.s.makefile('rb')
        if b' 101 ' not in self.f.readline():
            raise Trouble('Firefox refused the connection')
        while self.f.readline().strip():
            pass
        self.s.settimeout(None)
        self.lock = threading.Lock()

    def send(self, text, kind=1):
        data, mask = text.encode() if isinstance(text, str) else text, os.urandom(4)
        n = len(data)
        size = bytes([0x80 | n]) if n < 126 else bytes([0xfe]) + struct.pack('>H', n) if n < 65536 else bytes([0xff]) + struct.pack('>Q', n)
        body = (int.from_bytes(data, 'big') ^ int.from_bytes((mask * (n // 4 + 1))[:n], 'big')).to_bytes(n, 'big')
        with self.lock:
            self.s.sendall(bytes([0x80 | kind]) + size + mask + body)

    def receive(self):
        out = b''
        while True:
            head = self.f.read(2)
            if len(head) < 2:
                return None
            n = head[1] & 127
            if n > 125:
                n = int.from_bytes(self.f.read(2 if n == 126 else 8), 'big')
            data, kind = self.f.read(n), head[0] & 15
            if kind == 8:
                return None
            if kind == 9:
                self.send(data, 10)
            if kind < 3:
                out += data
                if head[0] & 128:
                    return out.decode()


class Browser:
    def __init__(self, size=(1400, 1000)):
        self.size, self.pages, self.waiting, self.ids = size, {}, {}, itertools.count(1)
        self.dir = pathlib.Path(tempfile.mkdtemp(prefix='nbx-firefox-'))
        (self.dir / 'user.js').write_text(''.join(f'user_pref({json.dumps(k)}, {json.dumps(v)});\n' for k, v in PREFS.items()))
        flat = shutil.which('flatpak') and subprocess.run(['flatpak', 'info', 'org.mozilla.firefox'], capture_output=True).returncode == 0
        start = ['flatpak', 'run', f'--filesystem={self.dir}', 'org.mozilla.firefox'] if flat else ['firefox']
        self.process = subprocess.Popen(start + ['--headless', '--no-remote', '--profile', str(self.dir), '--remote-debugging-port=0', f'--width={size[0]}', f'--height={size[1]}'],
                                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
        try:
            found, until = self.dir / 'WebDriverBiDiServer.json', time.time() + 40
            while not (found.exists() and found.stat().st_size):
                if time.time() > until or self.process.poll() is not None:
                    raise Trouble('Firefox did not start')
                time.sleep(.05)
            self.socket = Socket(json.loads(found.read_text())['ws_port'], '/session')
            threading.Thread(target=self.read, daemon=True).start()
            self.ask('session.new', capabilities={'alwaysMatch': {'unhandledPromptBehavior': {'default': 'accept'}}})
            self.ask('session.subscribe', events=['log.entryAdded', 'browsingContext.load', 'browsingContext.navigationStarted', 'browsingContext.navigationFailed', 'browsingContext.downloadWillBegin', 'network.responseCompleted'])
            self.ask('script.addPreloadScript', functionDeclaration=HELPERS)
        except BaseException:
            self.close()
            raise

    def __enter__(self): return self
    def __exit__(self, *_): self.close()

    def close(self):
        try:
            self.ask('browser.close', limit=5)
            self.process.wait(10)
        except Exception:
            pass
        if self.process.poll() is None:
            os.killpg(self.process.pid, signal.SIGKILL)
            self.process.wait()
        shutil.rmtree(self.dir, ignore_errors=True)

    def read(self):
        while (text := self.socket.receive()) is not None:
            m = json.loads(text)
            if 'id' in m and m['id'] in self.waiting:
                slot = self.waiting.pop(m['id'])
                slot[1] = m
                slot[0].set()
            elif m.get('type') == 'event':
                p = m['params']
                page = self.pages.get(p.get('context') or p.get('source', {}).get('context'))
                if page:
                    page.event(m['method'], p)

    def ask(self, method, limit=60, **params):
        slot, n = [threading.Event(), None], next(self.ids)
        self.waiting[n] = slot
        self.socket.send(json.dumps({'id': n, 'method': method, 'params': params}))
        if not slot[0].wait(limit):
            raise Trouble(f'{method}: no answer')
        if slot[1]['type'] == 'error':
            raise Trouble(f"{method}: {slot[1]['error']}: {slot[1]['message']}")
        return slot[1]['result']

    def page(self, base, stranger=True, dark=None, size=None):
        """A new tab; a stranger has cookies of its own."""
        user = self.ask('browser.createUserContext')['userContext'] if stranger is True else stranger or 'default'
        p = Page(self, base, self.ask('browsingContext.create', type='tab', userContext=user)['context'], user)
        w, h = size or self.size
        self.ask('browsingContext.setViewport', context=p.id, viewport={'width': w, 'height': h})
        p.dark = dark
        return p


class Page:
    def __init__(self, browser, base, context, user):
        self.browser, self.base, self.id, self.user = browser, base.rstrip('/'), context, user
        self.loads = self.started = 0
        self.problems, self.slow, self.downloads, self.dark = [], [], [], None
        self.expected = ()  # statuses that are no problem right now
        self.changed = threading.Condition()
        browser.pages[context] = self

    def event(self, name, p):
        with self.changed:
            if name == 'browsingContext.load': self.loads += 1
            elif name == 'browsingContext.navigationStarted': self.started += 1
            elif name == 'browsingContext.navigationFailed': self.started = self.loads
            elif name == 'browsingContext.downloadWillBegin': self.downloads.append(p.get('suggestedFilename')); self.started = self.loads
            elif name == 'log.entryAdded' and p['level'] in ('error', 'warn'):
                if not p['text'].startswith('htmx: 4'): self.problems.append(f"{p['level']}: {p['text']}")
            elif name == 'network.responseCompleted':
                r, t = p['response'], p['request']['timings']
                if r['status'] >= 400 and r['status'] not in self.expected: self.problems.append(f"{r['status']} for {p['request']['method']} {r['url'].removeprefix(self.base)}")
                took = t['responseEnd'] - t['requestStart']
                if took > 500: self.slow.append((round(took), r['url'].removeprefix(self.base)))
            self.changed.notify_all()

    def js(self, code, *args):
        """The value of an expression, or of a function called with args."""
        call = code if re.match(r'\s*(async )?(function|\([\w, ]*\) *=>)', code) else f'() => ({code})'
        r = self.browser.ask('script.callFunction', functionDeclaration=f'async (all) => JSON.stringify(await ({call})(...JSON.parse(all)) ?? null)', arguments=[{'type': 'string', 'value': json.dumps(args)}], target={'context': self.id}, awaitPromise=True, userActivation=True)
        if r['type'] == 'exception':
            raise Trouble(r['exceptionDetails']['text'])
        return json.loads(r['result']['value'])

    def open(self, path):
        before = self.loads
        self.browser.ask('browsingContext.navigate', context=self.id, url=path if '://' in path else self.base + path, wait='complete')
        with self.changed:
            self.changed.wait_for(lambda: self.loads > before, 5)
        return self.settle()

    def settle(self, wait=15):
        """Until pages have loaded and htmx is quiet."""
        time.sleep(.03)
        until = time.time() + wait
        with self.changed:
            if not self.changed.wait_for(lambda: self.loads >= self.started, wait): raise Trouble(f'still loading: {self.path}')
            self.started = self.loads
        while time.time() < until:
            try:
                if self.js("document.readyState === 'complete' && !document.querySelector('.htmx-request, .htmx-swapping, .htmx-settling, [hx-trigger=load]:not(.htmx-added) > .empty:only-child')"): return self
            except Trouble: pass  # the page went away meanwhile
            time.sleep(.03)
        raise Trouble(f'htmx never finished on {self.path}')

    @property
    def path(self): return self.js('location.pathname + location.search')
    @property
    def title(self): return self.js("document.querySelector('h1')?.innerText ?? ''")
    def text(self, what='main'): return self.js('(w) => __find(w)?.innerText ?? ""', what)
    def has(self, what, within=None): return self.js('(w, i) => !!__find(w, i)', what, within)
    def wait(self, code, *args, seconds=10):
        until = time.time() + seconds
        while time.time() < until:
            if got := self.js(code, *args): return got
            time.sleep(.03)
        raise Trouble(f'waited in vain for {code} on {self.path}')

    def spot(self, finder, *args):
        at = self.js('''async (finder, args) => {
          const e = window[finder](...args);
          if (!e) return 'missing';
          e.scrollIntoView({ block: 'center', behavior: 'instant' });
          await new Promise((r) => requestAnimationFrame(r));
          const b = [...e.getClientRects()].find((r) => r.width && r.height);
          if (!b) return 'not visible';
          const x = Math.floor(b.x + b.width / 2), y = Math.floor(b.y + b.height / 2), top = document.elementFromPoint(x, y);
          return top && (e.contains(top) || top.contains(e) || top.closest('label')?.control === e) ? [x, y] : `covered by ${top?.outerHTML.slice(0, 80)}`;
        }''', finder, list(args))
        if isinstance(at, str): raise Trouble(f'{args[0]!r} is {at} on {self.path} ({self.title})')
        return at

    def press_at(self, x, y, times=1):
        acts = [{'type': 'pointerMove', 'x': x, 'y': y}] + [{'type': 'pointerDown', 'button': 0}, {'type': 'pointerUp', 'button': 0}] * times
        self.browser.ask('input.performActions', context=self.id, actions=[{'type': 'pointer', 'id': 'mouse', 'actions': acts}])

    def click(self, what, within=None, times=1):
        self.press_at(*self.spot('__find', what, within), times)
        return self.settle()

    def follow(self, what, within=None, times=1):
        """Click something that leads to another page."""
        before = self.loads
        self.press_at(*self.spot('__find', what, within), times)
        with self.changed:
            if not self.changed.wait_for(lambda: self.loads > before, 15): raise Trouble(f'{what!r} led nowhere from {self.path}')
        return self.settle()

    def keys(self, *keys):
        acts = [{'type': kind, 'value': KEYS.get(k, k)} for k in keys for kind in ('keyDown', 'keyUp')]
        self.browser.ask('input.performActions', context=self.id, actions=[{'type': 'key', 'id': 'keys', 'actions': acts}])
        return self

    def write(self, text):
        """Type into what has the focus. Long or unusual text is pasted."""
        if len(text) < 60 and text.isascii() and '\n' not in text: self.keys(*text)
        else: self.js("(t) => { const e = document.activeElement; e.setRangeText(t, e.selectionStart ?? 0, e.selectionEnd ?? 0, 'end'); e.dispatchEvent(new InputEvent('input', { bubbles: true })); }", text)
        return self

    def fill(self, label, value):
        """Set the field with this label: text, a choice's label, True or False, a list to tick; in a picker the text to search and choose (a list for several); ('Type', 'object') where a type is asked first."""
        kind = self.js('''(l) => { const e = __field(l); if (!e) return 'missing'; if (e.matches('.typed select') ) return 'typed';
          if (e.matches('fieldset')) return 'checks'; if (e.matches('[role=combobox]')) return e.closest('.typed') ? 'typed' : 'pick'; if (e.tagName === 'SELECT') return 'select'; if (e.type === 'checkbox') return 'check'; return ['color', 'date', 'datetime-local'].includes(e.type) ? 'set' : 'text'; }''', label)
        if kind == 'missing': raise Trouble(f'no field {label!r} on {self.path} ({self.title}). There are: ' + ', '.join(self.fields()))
        if kind == 'typed':
            self.js('''(l, t) => { const s = __field(l).closest('.typed').querySelector('select'); const o = [...s.options].find((o) => o.text === t); if (!o) throw Error(`no type ${t}, only ${[...s.options].map((o) => o.text)}`); if (s.value !== o.value) { s.value = o.value; s.dispatchEvent(new Event('change', { bubbles: true })); } }''', label, value[0])
            value = value[1]
        if kind == 'typed' or kind == 'pick':
            for one in value if isinstance(value, list) else [value]: self.pick(label, one)
        elif kind == 'select':
            self.js('''(l, t) => { const s = __field(l), o = [...s.options].find((o) => o.text === t); if (!o) throw Error(`no ${t}, only ${[...s.options].map((o) => o.text)}`); s.value = o.value; s.dispatchEvent(new Event('change', { bubbles: true })); }''', label, value)
        elif kind == 'check':
            if self.js('(l) => __field(l).checked', label) != value: self.press_at(*self.spot('__field', label))
        elif kind == 'checks':
            self.js('''(l, all) => { for (const t of all) { const o = [...__field(l).querySelectorAll('label')].find((o) => o.innerText.trim() === t); if (!o) throw Error(`no ${t} to tick`); if (!o.querySelector('input').checked) o.click(); } }''', label, value)
        elif kind == 'set':
            self.js("(l, t) => { const e = __field(l); e.value = t; for (const n of ['input', 'change']) e.dispatchEvent(new Event(n, { bubbles: true })); }", label, value)
        else:
            self.press_at(*self.spot('__field', label))
            self.js('(l) => { const e = __field(l); e.focus(); e.select(); }', label)
            self.write(str(value)) if value != '' else self.keys('Backspace')
        return self

    def pick(self, label, text):
        box = '''(l) => { const e = __field(l); return e.matches('[role=combobox]') ? e : e.closest('.typed').querySelector('[role=combobox]'); }'''
        self.js(f'(l) => {{ window.__box = () => ({box})(l); __box().scrollIntoView({{ block: "center" }}); __box().focus(); }}', label)
        self.js("() => { const e = __box(); e.select(); }")
        self.write(text)
        try:
            self.wait("() => __box().closest('[data-picker]').dataset.shown === __box().value && !document.querySelector('.htmx-request') && !!__box().closest('[data-picker]').querySelector('[role=option]')", seconds=6)
        except Trouble:
            raise Trouble(f"{label!r} does not offer {text!r} on {self.path}: {self.js('() => __box().closest(`[data-picker]`).querySelector(`ul`).innerText')}")
        exact = self.js("(t) => { const o = [...__box().closest('[data-picker]').querySelectorAll('[role=option]')]; const m = o.find((x) => x.querySelector('span').innerText.trim() === t) ?? o.find((x) => x.dataset.text === t) ?? o[0]; m.scrollIntoView({ block: 'nearest' }); m.click(); return m.dataset.text; }", text)
        return exact

    def fields(self): return self.js("[...document.querySelectorAll('form.edit label:not(.tick .tick), form.edit legend')].map((e) => e.innerText.replace(/\\s*\\*$/, '').trim()).filter((t) => t)")
    def errors(self): return self.js("[...document.querySelectorAll('.field.bad')].map((e) => [e.querySelector('label, legend').innerText.replace(/\\s*\\*$/, '').trim(), e.querySelector('.error').innerText])")
    def notice(self): return self.js("[...document.querySelectorAll('main .notice')].map((e) => e.innerText).join(' ')")

    def save(self, button='Save', refused=False):
        """Press Save; anything but the object's page afterwards is an error, unless a refusal is expected."""
        was, self.expected = self.expected, (400, 409) if refused else self.expected
        self.follow(button, 'form.edit')
        self.expected = was
        bad = self.js("!!document.querySelector('form.edit .bad, form.edit ~ .notice, .notice[role=alert]')")
        if bad != refused: raise Trouble(f"{'accepted' if refused else 'refused'} on {self.path}: {self.notice()} {self.errors()}")
        return self

    def sign_in(self, name, password):
        self.open('/login/')
        self.js("(n, p) => { document.querySelector('[name=username]').value = n; document.querySelector('[name=password]').value = p; }", name, password)
        before = self.loads
        self.js("() => { setTimeout(() => document.querySelector('form').requestSubmit(), 0); }")
        with self.changed: self.changed.wait_for(lambda: self.loads > before, 15)
        self.settle()
        if self.path.startswith('/login/'): raise Trouble('cannot sign in')
        if self.dark is not None: self.theme(self.dark)
        return self

    def theme(self, dark):
        self.js("async (t) => { await keepTheme(t); }", 'dark' if dark else 'light')
        return self

    def back(self): return self.travel(-1)
    def travel(self, by):
        self.browser.ask('browsingContext.traverseHistory', context=self.id, delta=by)
        time.sleep(.1)
        return self.settle()
    def reload(self):
        self.browser.ask('browsingContext.reload', context=self.id, wait='complete')
        return self.settle()

    def shot(self, file, full=False):
        data = self.browser.ask('browsingContext.captureScreenshot', context=self.id, origin='document' if full else 'viewport')['data']
        pathlib.Path(file).write_bytes(base64.b64decode(data))
        return self

    def close(self):
        self.browser.pages.pop(self.id, None)
        self.browser.ask('browsingContext.close', context=self.id)


def main():
    import argparse
    a = argparse.ArgumentParser()
    a.add_argument('base'), a.add_argument('paths', nargs='+'), a.add_argument('--dark', action='store_true'), a.add_argument('--full', action='store_true'), a.add_argument('--size', default='1400x1000'), a.add_argument('--shots')
    a = a.parse_args()
    with Browser(tuple(map(int, a.size.split('x')))) as b:
        p = b.page(a.base, dark=a.dark).sign_in('admin', os.environ['NBX_ADMIN_PASSWORD'])
        for n, path in enumerate(a.paths):
            p.open(path)
            if a.shots: p.shot(f"{a.shots}/{n:02}{re.sub('[^a-z0-9]+', '-', path)[:60].rstrip('-')}.png", a.full)
            print(path, '|', p.title or p.text()[:60], ''.join(f'\n  {x}' for x in p.problems))
            p.problems.clear()


if __name__ == '__main__':
    main()
