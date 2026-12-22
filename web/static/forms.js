// Object pickers, rows of port mappings, colours and slugs in edit forms.
const pickerOf = (el) => el.closest?.('[data-picker]');
const boxOf = (picker) => picker.querySelector('[role=combobox]');
const optionsOf = (picker) => [...picker.querySelectorAll('[role=option]')];

function closeList(picker) {
  const box = boxOf(picker);
  picker.querySelector('ul').replaceChildren();
  box.setAttribute('aria-expanded', 'false');
  box.removeAttribute('aria-activedescendant');
}
function mark(picker, option) {
  for (const o of optionsOf(picker)) o.setAttribute('aria-selected', String(o === option));
  if (!option) return;
  boxOf(picker).setAttribute('aria-activedescendant', option.id);
  option.scrollIntoView({ block: 'nearest' });
}
function typeOf(picker) {
  return picker.dataset.typeFrom ? document.getElementById(picker.dataset.typeFrom).value : picker.dataset.to;
}
function choose(picker, value, text) {
  const chosen = picker.querySelector('.chosen');
  const many = 'many' in picker.dataset;
  if ('typed' in picker.dataset) value = `${typeOf(picker)}:${value}`;
  if (many && [...chosen.querySelectorAll('input')].some((i) => i.value === value)) return closeList(picker);
  const chip = document.createElement('span');
  chip.className = 'choice';
  const label = document.createElement('span');
  label.textContent = text;
  const remove = document.createElement('button');
  remove.type = 'button';
  remove.textContent = '×';
  remove.setAttribute('aria-label', `Remove ${text}`);
  chip.append(label, remove);
  if (many) {
    const input = document.createElement('input');
    Object.assign(input, { type: 'hidden', name: picker.dataset.picker, value });
    chip.append(input);
    chosen.append(chip);
  } else {
    picker.querySelector('[data-value]').value = value;
    chosen.replaceChildren(chip);
  }
  boxOf(picker).value = '';
  closeList(picker);
}
function clear(picker) {
  picker.querySelector('.chosen').replaceChildren();
  picker.querySelector('[data-value]').value = '';
  closeList(picker);
}

// "$site" in a filter stands for what the form says; without a value the filter is left out.
document.addEventListener('htmx:configRequest', (e) => {
  const picker = pickerOf(e.target);
  if (!picker) return;
  const type = typeOf(picker);
  if (!type) return e.preventDefault();
  const query = new URLSearchParams({ q: e.target.value.trim() });
  const form = new FormData(picker.closest('form'));
  for (const [name, values] of Object.entries(JSON.parse(picker.dataset.filters || '{}'))) {
    const real = values.map((v) => (String(v).startsWith('$') ? form.get(v.slice(1)) : v));
    if (real.every((v) => v !== null && v !== '')) for (const v of real) query.append(name, v);
  }
  picker.dataset.asked = e.target.value;
  e.detail.path = `/pick/${type}/?${query}`;
});
document.addEventListener('htmx:afterSwap', (e) => {
  const picker = pickerOf(e.target);
  if (!picker) return;
  const box = boxOf(picker);
  if (document.activeElement !== box) return closeList(picker);
  box.setAttribute('aria-expanded', 'true');
  optionsOf(picker).forEach((o, i) => { o.id = `${box.id}-${i}`; });
  picker.dataset.shown = picker.dataset.asked;
  const first = box.value ? optionsOf(picker)[0] : null;
  if ('waiting' in picker.dataset && picker.dataset.shown === box.value) {  // Enter came before the answer
    delete picker.dataset.waiting;
    if (first) return choose(picker, first.dataset.value, first.dataset.text);
  }
  mark(picker, first);
});
document.addEventListener('keydown', (e) => {
  const picker = e.target.matches('[role=combobox]') && pickerOf(e.target);
  if (!picker) return;
  const options = optionsOf(picker);
  const now = options.findIndex((o) => o.getAttribute('aria-selected') === 'true');
  if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
    e.preventDefault();
    if (!options.length) return e.target.dispatchEvent(new Event('focus'));
    const step = e.key === 'ArrowDown' ? 1 : -1;
    mark(picker, options[(now + step + options.length) % options.length] ?? options[0]);
  } else if (e.key === 'Enter') {
    e.preventDefault();  // choosing is not saving
    if (e.target.value !== picker.dataset.shown && e.target.value) picker.dataset.waiting = '';
    else if (now >= 0) choose(picker, options[now].dataset.value, options[now].dataset.text);
  } else if (e.key === 'Escape') {
    closeList(picker);
  } else if (e.key === 'Backspace' && !e.target.value) {
    picker.querySelector('.choice:last-child button')?.click();
  }
});
document.addEventListener('mousedown', (e) => {
  if (e.target.closest('[role=listbox]')) e.preventDefault();  // keep the focus in the box
});
document.addEventListener('focusout', (e) => {
  if (!e.target.matches('[role=combobox]')) return;
  delete pickerOf(e.target).dataset.waiting;
  closeList(pickerOf(e.target));
});
document.addEventListener('click', (e) => {
  const option = e.target.closest('[role=option]');
  if (option) return choose(pickerOf(option), option.dataset.value, option.dataset.text);
  const chip = e.target.closest('.choice button')?.parentElement;
  if (chip) {
    const picker = pickerOf(chip);
    if (!('many' in picker.dataset)) picker.querySelector('[data-value]').value = '';
    chip.remove();
    return boxOf(picker).focus();
  }
  if (e.target.matches('[data-more]')) {
    const rows = e.target.parentElement.querySelector('.mappings');
    const row = rows.lastElementChild.cloneNode(true);
    const id = `${boxOf(row).id}x`;
    boxOf(row).id = id;
    boxOf(row).setAttribute('aria-controls', `${id}-list`);
    row.querySelector('ul').id = `${id}-list`;
    for (const i of row.querySelectorAll('input')) i.value = '';
    clear(row.querySelector('[data-picker]'));
    rows.append(row);
    htmx.process(row);
    row.querySelector('input').focus();
  }
});
document.addEventListener('change', (e) => {
  for (const picker of document.querySelectorAll(`[data-type-from="${CSS.escape(e.target.id)}"]`)) if (e.target.id) clear(picker);
});

const slug = (s) => s.normalize('NFKD').replace(/[^\w\s.-]/g, '').trim().toLowerCase().replace(/[\s.]+/g, '-').slice(0, 100);
for (const box of document.querySelectorAll('[data-slug-from]')) {
  const from = document.getElementById(box.dataset.slugFrom);
  let last = slug(from?.value ?? '');
  from?.addEventListener('input', () => {
    if (box.value === '' || box.value === last) box.value = slug(from.value);
    last = slug(from.value);
  });
}
for (const swatch of document.querySelectorAll('[data-colour]')) {
  const text = swatch.nextElementSibling;
  swatch.addEventListener('input', () => { text.value = swatch.value.slice(1); });
  text.addEventListener('input', () => {
    const hex = text.value.replace('#', '');
    if (/^[0-9a-f]{6}$/i.test(hex)) swatch.value = `#${hex}`;
  });
}
document.querySelector('form.edit .bad')?.scrollIntoView({ block: 'center' });
