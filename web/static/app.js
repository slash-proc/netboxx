const root = document.documentElement;
const find = document.querySelector('.find input');
const menu = document.querySelector('[data-menu]');

document.querySelector('[data-theme-toggle]').addEventListener('click', () => {
  const dark = root.dataset.theme ? root.dataset.theme === 'dark' : matchMedia('(prefers-color-scheme: dark)').matches;
  root.dataset.theme = dark ? 'light' : 'dark';
  localStorage.setItem('theme', root.dataset.theme);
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
