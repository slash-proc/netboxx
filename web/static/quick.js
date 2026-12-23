// Markdown fields: Write and Preview tabs. The preview is rendered by the server, as the pages are.
// Without scripts there are no tabs and the field is a plain text box.
const SIGNED_OUT = 'You are signed out. Sign in in another tab, then save again.';
const FAILED = 'Could not reach the server. Check the connection and try again.';
// A message; with signIn, a link to the sign-in page that opens in a new tab, so that the form stays as it is.
function notice(text, signIn) {
  const p = document.createElement('p');
  Object.assign(p, { className: 'notice', textContent: text });
  p.dataset.alert = '';
  p.setAttribute('role', 'alert');
  if (signIn) p.append(' ', Object.assign(document.createElement('a'), { href: '/login/', target: '_blank', rel: 'noopener', textContent: 'Sign in' }));
  return p;
}
function alertIn(dialog, text, signIn) {
  dialog.querySelector('[data-alert]')?.remove();
  (dialog.querySelector('form') ?? dialog).prepend(notice(text, signIn));
}
const tabButton = (label, on) => {
  const b = document.createElement('button');
  Object.assign(b, { type: 'button', role: 'tab', textContent: label });
  b.setAttribute('aria-selected', String(on));
  return b;
};
function markdownTabs(area) {
  const bar = document.createElement('div');
  bar.className = 'md-tabs';
  bar.setAttribute('role', 'tablist');
  const write = tabButton('Write', true), preview = tabButton('Preview', false);
  bar.append(write, preview);
  const view = document.createElement('div');
  view.className = 'written md-preview';
  view.hidden = true;
  area.before(bar);
  area.after(view);
  const show = async (previewing) => {
    write.setAttribute('aria-selected', String(!previewing));
    preview.setAttribute('aria-selected', String(previewing));
    area.hidden = previewing;
    view.hidden = !previewing;
    if (!previewing) return area.focus();
    const body = new FormData();
    body.append('text', area.value);
    body.append('csrf', document.querySelector('input[name=csrf]')?.value ?? '');
    let res = null;
    try { res = await fetch('/render/markdown/', { method: 'POST', body, credentials: 'same-origin' }); } catch {}
    if (res?.redirected) return view.replaceChildren(notice(SIGNED_OUT, true));
    if (res?.ok) view.innerHTML = await res.text();  // escaped by the server
    else view.textContent = 'Preview is not available.';
  };
  write.addEventListener('click', () => show(false));
  preview.addEventListener('click', () => show(true));
}
function enhance(root) {
  for (const area of root.querySelectorAll('textarea[data-markdown]:not([data-md-ready])')) {
    area.dataset.mdReady = '';
    markdownTabs(area);
  }
}
enhance(document);
document.addEventListener('htmx:load', (e) => enhance(e.detail.elt));

// Quick add: the add form of a related type opens in a dialog and is saved as usual (rights, validation, change log).
// The new object is then chosen in the picker; what was typed in the outer form stays. Esc closes; focus goes back to the "+".
// Both forms name their fields alike: the ids in the dialog get a prefix, so that its labels and slugs never reach the form below.
function ownIds(dialog) {
  const ids = new Set([...dialog.querySelectorAll('[id]')].map((n) => n.id));
  const own = (text) => text.split(' ').map((w) => (ids.has(w) ? `quick-${w}` : w[0] === '#' && ids.has(w.slice(1)) ? `#quick-${w.slice(1)}` : w)).join(' ');
  for (const node of dialog.querySelectorAll('*'))
    for (const name of ['id', 'for', 'list', 'aria-describedby', 'aria-controls', 'aria-labelledby', 'data-slug-from', 'data-type-from', 'hx-target', 'hx-include'])
      if (node.hasAttribute(name)) node.setAttribute(name, own(node.getAttribute(name)));
}
function fillDialog(dialog, html) {  // the server escapes what it puts here
  dialog.innerHTML = html;
  ownIds(dialog);
  htmx.process(dialog);
  liveFields(dialog);
  enhance(dialog);
  if (dialog.open) firstField(dialog);
}
// The name first, not a picker, which would open its list.
function firstField(dialog) { (dialog.querySelector('[name=name]') ?? dialog.querySelector('input:not([type=hidden]):not([role=combobox]), select, textarea'))?.focus(); }
document.addEventListener('click', async (e) => {
  const button = e.target.closest?.('[data-quick]');
  if (!button) return;
  const picker = button.closest('[data-picker]');
  const dialog = document.createElement('dialog');
  dialog.className = 'quick-dialog';
  dialog.addEventListener('click', (ev) => { if (ev.target.matches('[data-close]')) dialog.close(); });
  dialog.addEventListener('close', () => { button.focus(); dialog.remove(); });
  dialog.addEventListener('submit', async (ev) => {
    ev.preventDefault();
    const form = ev.target;
    const send = () => fetch(form.action, { method: 'POST', body: new FormData(form), credentials: 'same-origin', headers: { Accept: 'application/json' } });
    let res;
    try {
      res = await send();
      if (res.status === 403 && !res.redirected) {  // a token of an earlier session: take the current one, then save again
        if (!(await freshToken(dialog, button.dataset.quick))) return;
        res = await send();
      }
    } catch {
      return alertIn(dialog, FAILED);
    }
    if (res.redirected) return alertIn(dialog, SIGNED_OUT, true);  // signed out: the form and its text stay
    if (res.status >= 500) return alertIn(dialog, FAILED);
    const text = await res.text();
    if (!res.ok) return fillDialog(dialog, text);  // the form again, with the messages
    dialog.close();
    picker.dispatchEvent(new CustomEvent('quick-added', { detail: JSON.parse(text), bubbles: true }));
  });
  document.body.append(dialog);
  let html = null, signedOut = false;
  try {
    const res = await fetch(button.dataset.quick, { credentials: 'same-origin' });
    signedOut = res.redirected;
    html = res.ok ? await res.text() : null;
  } catch {}
  if (signedOut || html === null) {
    dialog.showModal();
    return alertIn(dialog, signedOut ? SIGNED_OUT : FAILED, signedOut);
  }
  fillDialog(dialog, html);
  dialog.showModal();
  firstField(dialog);
});
// The current token of the session, from the form as the server gives it now; the typed values stay.
async function freshToken(dialog, url) {
  let token = '';
  try {
    const res = await fetch(url, { credentials: 'same-origin' });
    if (res.redirected) return alertIn(dialog, SIGNED_OUT, true), false;
    token = new DOMParser().parseFromString(await res.text(), 'text/html').querySelector('input[name=csrf]')?.value ?? '';
  } catch {}
  if (!token) return alertIn(dialog, FAILED), false;
  for (const input of dialog.querySelectorAll('input[name=csrf]')) input.value = token;
  return true;
}
