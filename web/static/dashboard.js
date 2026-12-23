// The overview while customising: drag a block by its Move handle, or focus the handle and use the arrow keys (with Shift, left and right change the width).
// Each change is saved by one POST; the server answers with the places it chose, so nothing is left overlapping.
(() => {
  const board = document.querySelector('.board.editing');
  if (!board) return;
  const cols = 12, tallest = 30;

  const here = (tile) => {  // zero-based, as the server counts
    const v = (name) => Number(tile.style.getPropertyValue(name));
    return { x: v('--x') - 1, y: v('--y') - 1, w: v('--w'), h: v('--h') };
  };
  const clamp = (p) => {
    p.w = Math.min(cols, Math.max(1, p.w)), p.h = Math.min(tallest, Math.max(1, p.h));
    p.x = Math.min(cols - p.w, Math.max(0, p.x)), p.y = Math.max(0, p.y);
    return p;
  };
  const put = (tile, p) => {
    tile.style.setProperty('--x', p.x + 1), tile.style.setProperty('--y', p.y + 1);
    tile.style.setProperty('--w', p.w), tile.style.setProperty('--h', p.h);
    const width = tile.querySelector('select[name=width]');
    if (width) width.value = String(p.w);
  };
  // Where a block let go at this point belongs: level with the top or just below the nearest other block.
  const cell = (tile, left, top) => {
    const box = board.getBoundingClientRect(), gap = parseFloat(getComputedStyle(board).columnGap) || 0;
    let y = 0, near = Math.abs(top - box.top);
    for (const other of board.querySelectorAll('.tile[data-id]')) {
      if (other === tile) continue;
      const b = other.getBoundingClientRect(), p = here(other);
      for (const [edge, row] of [[b.top, p.y], [b.bottom + gap, p.y + p.h]])
        if (Math.abs(top - edge) < near) near = Math.abs(top - edge), y = row;
    }
    return { x: Math.round((left - box.left) / ((board.clientWidth + gap) / cols)), y };
  };

  const save = async (moved) => {  // the moved one goes first: where two want the same place, it gets it
    const tiles = [...board.querySelectorAll('.tile[data-id]')].sort((a, b) => (b === moved) - (a === moved));
    const layout = tiles.map((t) => ({ id: t.dataset.id, ...here(t) }));
    const body = new URLSearchParams({ csrf: board.dataset.csrf, layout: JSON.stringify(layout) });
    const answer = await fetch(board.dataset.layoutUrl, { method: 'POST', body, credentials: 'same-origin', headers: { 'X-CSRFToken': board.dataset.csrf } });
    if (!answer.ok) return location.reload();  // refused or signed out: show what is stored
    for (const p of await answer.json()) {
      const tile = [...board.querySelectorAll('.tile[data-id]')].find((t) => t.dataset.id === p.id);
      if (tile) put(tile, p);
    }
  };
  const change = (tile, next) => { put(tile, clamp(next)); save(tile); };

  board.addEventListener('pointerdown', (e) => {
    const grip = e.target.closest('.grip');
    if (!grip || e.button !== 0) return;
    const tile = grip.closest('.tile'), from = { x: e.clientX, y: e.clientY };
    grip.setPointerCapture(e.pointerId), tile.classList.add('moving'), e.preventDefault();
    const over = new AbortController(), on = (type, f) => grip.addEventListener(type, f, { signal: over.signal });
    const stop = () => { over.abort(), tile.classList.remove('moving'), tile.style.translate = ''; };
    on('pointermove', (m) => { tile.style.translate = `${m.clientX - from.x}px ${m.clientY - from.y}px`; });
    on('pointercancel', stop);
    on('pointerup', () => {
      const { left, top } = tile.getBoundingClientRect(), p = here(tile), to = cell(tile, left, top);
      stop();
      if (to.x !== p.x || to.y !== p.y) change(tile, { ...p, ...to });
    });
  });

  board.addEventListener('keydown', (e) => {
    const grip = e.target.closest('.grip');
    const step = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] }[e.key];
    if (!grip || !step) return;
    e.preventDefault();
    const tile = grip.closest('.tile'), p = here(tile);
    change(tile, e.shiftKey ? { ...p, w: p.w + step[0] } : { ...p, x: p.x + step[0], y: p.y + step[1] });
  });

  board.addEventListener('change', (e) => {
    const width = e.target.closest('select[name=width]');
    if (!width) return;
    const tile = width.closest('.tile'), p = here(tile);
    change(tile, { ...p, w: Number(width.value) });
  });
})();
