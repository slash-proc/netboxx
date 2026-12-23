// Tick boxes on lists. Ticked rows are remembered across pages; "all that match" means the whole filter.
(() => {
  const picked = new Set();
  let everything = false;
  const bar = () => document.getElementById('bulk');
  const picks = () => [...document.querySelectorAll('#results [data-pick]')];
  const total = () => Number(document.querySelector('#results [data-total]')?.dataset.total || 0);

  const sync = () => {
    const boxes = picks();
    boxes.forEach((box) => { box.checked = everything || picked.has(box.dataset.pick); });
    const all = document.querySelector('#results [data-select-page]');
    if (all) all.checked = boxes.length > 0 && boxes.every((box) => box.checked);
    const b = bar();
    if (!b) return;
    const n = everything ? total() : picked.size;
    b.hidden = n === 0;
    b.querySelector('.count').textContent = everything ? `All ${n} selected` : `${n} selected`;
    const more = b.querySelector('[data-select-matching]');
    more.hidden = b.dataset.pageOnly !== undefined || everything || boxes.length === 0 || !all?.checked || total() <= boxes.length;
    more.textContent = `Select all ${total()}`;
  };

  document.addEventListener('change', (e) => {
    const t = e.target;
    if (t.matches('#results [data-pick]')) {
      everything = false;
      if (t.checked) picked.add(t.dataset.pick);
      else picked.delete(t.dataset.pick);
    } else if (t.matches('#results [data-select-page]')) {
      everything = false;
      picks().forEach((box) => (t.checked ? picked.add(box.dataset.pick) : picked.delete(box.dataset.pick)));
    } else return;
    sync();
  });

  document.addEventListener('click', (e) => {
    if (e.target.closest('[data-select-matching]')) everything = true;
    else if (e.target.closest('[data-clear]')) picked.clear(), everything = false;
    else return;
    sync();
  });

  // Sent with the bar's buttons: the ticked ids, or the whole filter: of the tab, or in the address.
  document.addEventListener('submit', (e) => {
    const form = e.target;
    if (form.id !== 'bulk') return;
    form.querySelectorAll('[data-sent]').forEach((x) => x.remove());
    if (!everything && picked.size === 0) return e.preventDefault();
    const add = (name, value) => {
      const input = Object.assign(document.createElement('input'), { type: 'hidden', name, value });
      input.dataset.sent = '';
      form.append(input);
    };
    if (everything) {
      add('_all', '1');
      const query = new URLSearchParams(form.dataset.filter || location.search);
      for (const k of ['page', 'sort', 'per_page', 'embed', 'exclude']) query.delete(k);
      for (const [k, v] of query) add(k, v);
    } else for (const id of picked) add('pk', id);
  });

  document.addEventListener('htmx:afterSettle', sync);
  sync();
})();

// The order of columns.
document.addEventListener('click', (e) => {
  const button = e.target.closest('[data-order] [data-up], [data-order] [data-down]');
  if (!button) return;
  const row = button.closest('li'), up = button.matches('[data-up]'), other = up ? row.previousElementSibling : row.nextElementSibling;
  if (other) up ? other.before(row) : other.after(row);
  button.focus();
});
