// The options page and the pictures page.
(() => {
  'use strict';
  const csrf = () => document.querySelector('meta[name=csrf]')?.content ?? '';
  for (const form of document.querySelectorAll('form[data-csrf]')) {
    form.addEventListener('submit', () => {
      let token = form.querySelector('input[name=csrf]');
      if (!token) token = form.appendChild(Object.assign(document.createElement('input'), { type: 'hidden', name: 'csrf' }));
      token.value = csrf();
    });
  }
  const root = document.getElementById('tv-images');
  if (!root) return;
  const save = document.getElementById('tv-images-save'), said = document.getElementById('tv-images-said');
  const changed = new Set();
  // The plugin's own icons are white: they sit on the role's colour, as on the map, and turn black on a light one.
  const paint = (tile) => {
    const own = tile.classList.contains('own');
    tile.style.background = own ? tile.dataset.colour : '';
    const [r, g, b] = (own ? getComputedStyle(tile).backgroundColor.match(/[\d.]+/g) : [0, 0, 0]).map((v) => { v /= 255; return v <= .03928 ? v / 12.92 : ((v + .055) / 1.055) ** 2.4; });
    const light = .2126 * r + .7152 * g + .0722 * b;
    tile.classList.toggle('pale', own && 1.05 / (light + .05) <= (light + .05) / .055 * .72);
  };
  const paintAll = () => root.querySelectorAll('.tv-tile').forEach(paint);
  paintAll();
  new MutationObserver(paintAll).observe(document.documentElement, { attributes: true, attributeFilter: ['data-theme'] });
  matchMedia('(prefers-color-scheme: dark)').addEventListener('change', paintAll);
  root.addEventListener('change', (e) => {
    const select = e.target;
    if (select.tagName !== 'SELECT') return;
    const tile = select.closest('label').querySelector('.tv-tile'), img = tile.querySelector('img');
    tile.dataset.was ??= img.getAttribute('src'), tile.dataset.own ??= tile.classList.contains('own') ? '1' : '';
    img.src = select.value ? root.dataset.static + select.value : tile.dataset.was;
    tile.classList.toggle('own', select.value ? select.value.startsWith('icons/') : !!tile.dataset.own);
    paint(tile);
    if (select.value) changed.add(select);
    else changed.delete(select);
    save.disabled = !changed.size, said.textContent = '';
  });
  save.addEventListener('click', async () => {
    const body = Object.fromEntries([...changed].map((s) => [s.name, root.dataset.static + s.value]));
    const r = await fetch(root.dataset.api, { method: 'POST', headers: { 'X-CSRFToken': csrf(), 'Content-Type': 'application/json', Accept: 'application/json' }, body: JSON.stringify(body) }).catch(() => null);
    const answer = await r?.json().catch(() => null);
    said.textContent = r?.ok ? 'Saved' : answer?.status ?? answer?.detail ?? 'Could not save';
    if (r?.ok) changed.clear(), save.disabled = true;
  });
})();
