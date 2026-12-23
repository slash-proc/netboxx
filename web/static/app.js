const root = document.documentElement;
const find = document.querySelector('.find input');
const menu = document.querySelector('[data-menu]');

document.querySelector('[data-theme-toggle]').addEventListener('click', (e) => {
  e.preventDefault();
  const dark = root.dataset.theme ? root.dataset.theme === 'dark' : matchMedia('(prefers-color-scheme: dark)').matches;
  keepTheme(dark ? 'light' : 'dark');
});
menu.addEventListener('click', () => {
  menu.setAttribute('aria-expanded', String(document.body.classList.toggle('menu-open')));
});
document.addEventListener('keydown', (e) => {
  if (e.key === '/' && !e.target.closest('input, select, textarea')) {
    e.preventDefault();
    find.focus();
  }
  if (e.key === 'Escape') document.querySelector('#found').replaceChildren();
});
document.addEventListener('click', (e) => {
  if (!e.target.closest('.find')) document.querySelector('#found').replaceChildren();
});
// Show the message the server sends with a rejected filter instead of ignoring it.
document.addEventListener('htmx:beforeSwap', (e) => {
  if (e.detail.xhr.status === 400) e.detail.shouldSwap = true;
});

// Copy buttons: data-copy names what they copy.
document.addEventListener("click", e => {
  const b = e.target.closest("[data-copy]"), from = b && document.querySelector(b.dataset.copy);
  if (!from) return;
  navigator.clipboard.writeText(from.textContent).then(() => { const was = b.textContent; b.textContent = "Copied"; setTimeout(() => b.textContent = was, 1500); });
});
// Menus close when something else is clicked or Escape is pressed.
document.addEventListener("click", e => document.querySelectorAll("details.menu[open]").forEach(m => m.contains(e.target) || (m.open = false)));
document.addEventListener("keydown", e => e.key === "Escape" && document.querySelectorAll("details.menu[open]").forEach(m => m.open = false));

// Lists that act as soon as something is chosen.
document.addEventListener("change", e => e.target.matches("[data-submit]") && e.target.form.requestSubmit());

// Narrow a list on the page while typing.
document.addEventListener("input", e => {
  const what = e.target.dataset?.narrow;
  if (!what) return;
  const words = e.target.value.toLowerCase().split(/\s+/).filter(Boolean);
  document.querySelectorAll(what).forEach(x => { x.hidden = !words.every(w => (x.dataset.text ?? x.textContent).toLowerCase().includes(w)); });
  document.querySelectorAll(".api-app").forEach(x => { x.hidden = !x.querySelector(`${what}:not([hidden])`); });
});
