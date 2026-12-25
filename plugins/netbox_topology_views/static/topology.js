// The map. Data comes as fields from api/.../topology/; all text reaches the page through textContent or the canvas.
(() => {
  'use strict';
  const root = document.getElementById('tv');
  if (!root) return;
  const $ = (id) => document.getElementById(id);
  const box = $('tv-map'), panel = $('tv-panel'), card = $('tv-card'), state = $('tv-state');
  const calm = matchMedia('(prefers-reduced-motion: reduce)');
  const csrf = () => document.querySelector('meta[name=csrf]')?.content ?? '';

  const el = (tag, text, attrs = {}) => {
    const e = document.createElement(tag);
    if (text != null) e.textContent = text;
    for (const [k, v] of Object.entries(attrs)) e.setAttribute(k, v);
    return e;
  };
  const toast = (text) => {
    const t = $('tv-toast');
    t.textContent = text, t.hidden = false;
    clearTimeout(toast.timer), toast.timer = setTimeout(() => { t.hidden = true; }, 5000);
  };

  // ---- the panel: folds away, remembers that; long lists get a field to narrow them ----
  const toggle = $('tv-panel-toggle');
  const openPanel = (open, keep) => {
    root.classList.toggle('open', open), toggle.setAttribute('aria-expanded', open);
    if (keep) localStorage.setItem('tv-panel', open ? 'open' : 'closed');
  };
  const wanted = localStorage.getItem('tv-panel');
  openPanel(innerWidth > 720 && (wanted ? wanted === 'open' : !root.hasAttribute('data-draw') || innerWidth > 1500));
  toggle.addEventListener('click', () => openPanel(!root.classList.contains('open'), true));
  panel.addEventListener('keydown', (e) => { if (e.key === 'Escape') { openPanel(false, true); toggle.focus(); } });
  for (const pick of panel.querySelectorAll('.tv-pick')) {
    const list = pick.querySelector('div'), rows = [...list.querySelectorAll('label')];
    if (rows.length > 8) {
      const narrow = el('input', null, { type: 'search', placeholder: 'Narrow…', 'aria-label': 'Narrow this list' });
      narrow.addEventListener('input', () => {
        const q = narrow.value.toLowerCase();
        for (const r of rows) r.style.display = r.textContent.toLowerCase().includes(q) ? '' : 'none';
      });
      narrow.addEventListener('keydown', (e) => { if (e.key === 'Enter') e.preventDefault(); });
      list.prepend(narrow);
    }
    pick.addEventListener('change', () => { pick.querySelector('summary b').textContent = list.querySelectorAll('input:checked').length || ''; });
  }
  const idle = () => [...panel.elements].filter((e) => (e.name === 'q' && !e.value) || (e.name === 'group' && !e.value) || (e.name === 'grid_size' && !+e.value));
  panel.addEventListener('submit', () => { for (const e of idle()) e.disabled = true; });
  $('tv-keep')?.addEventListener('click', async () => {
    const form = new URLSearchParams(new FormData(panel));
    form.set('from', 'map'), form.set('csrf', csrf());
    const r = await fetch(root.dataset.options, { method: 'POST', body: form, headers: { 'X-CSRFToken': csrf() } }).catch(() => null);
    toast(r?.ok ? 'Saved as your default' : 'Could not save');
  });

  $('tv-full').addEventListener('click', () => (document.fullscreenElement ? document.exitFullscreen() : root.requestFullscreen()));
  document.addEventListener('fullscreenchange', () => $('tv-full').setAttribute('aria-pressed', !!document.fullscreenElement));

  if (root.dataset.warning) toast(root.dataset.warning);
  if (!root.hasAttribute('data-draw')) return;

  // ---- colours of the theme, resolved to what a canvas understands ----
  const probe = root.appendChild(el('span', null, { hidden: '' }));
  const canvas2d = document.createElement('canvas').getContext('2d', { willReadFrequently: true });
  const rgb = (css) => {
    canvas2d.canvas.width = canvas2d.canvas.height = 1;
    canvas2d.fillStyle = '#000', canvas2d.fillStyle = css, canvas2d.fillRect(0, 0, 1, 1);
    return [...canvas2d.getImageData(0, 0, 1, 1).data].slice(0, 3);
  };
  const theme = {};
  const readTheme = () => {
    for (const name of ['bg', 'card', 'ink', 'soft', 'line', 'coral', 'violet', 'sky', 'amber', 'pink', 'blue', 'hue']) {
      probe.style.color = `var(--${name})`;
      theme[name] = getComputedStyle(probe).color;
    }
  };
  const lum = (c) => {
    const [r, g, b] = c.map((v) => { v /= 255; return v <= .03928 ? v / 12.92 : ((v + .055) / 1.055) ** 2.4; });
    return .2126 * r + .7152 * g + .0722 * b;
  };
  const contrast = (a, b) => (Math.max(lum(a), lum(b)) + .05) / (Math.min(lum(a), lum(b)) + .05);
  const mix = (a, b, share) => `rgb(${a.map((v, i) => Math.round(v + (b[i] - v) * share)).join(',')})`;
  // A cable may be black or white: on a background of the same kind it is shifted until it can be seen.
  const visible = (colour) => {
    const c = rgb(colour), bg = rgb(theme.bg), ink = rgb(theme.ink);
    for (let share = 0; share < 1; share += .15) {
      const mixed = c.map((v, i) => Math.round(v + (ink[i] - v) * share));
      if (contrast(mixed, bg) >= 1.8) return mix(c, ink, share);
    }
    return theme.ink;
  };

  // ---- icons: the plugin's own are single-coloured and take black or white, as the tile needs ----
  let network = null;
  const pictures = new Map(), tinted = new Map();
  const picture = (url) => {
    let img = pictures.get(url);
    if (!img) {
      img = new Image();
      img.onload = () => network?.redraw();
      img.src = url;
      pictures.set(url, img);
    }
    return img.complete && img.naturalWidth ? img : null;
  };
  const glyph = (url, colour) => {
    const key = `${url} ${colour}`;
    if (!tinted.has(key)) {
      const img = picture(url);
      if (!img) return null;
      const c = document.createElement('canvas');
      c.width = c.height = 96;
      const g = c.getContext('2d');
      g.drawImage(img, 0, 0, 96, 96);
      g.globalCompositeOperation = 'source-in', g.fillStyle = colour, g.fillRect(0, 0, 96, 96);
      tinted.set(key, c);
    }
    return tinted.get(key);
  };

  // ---- drawing ----
  const SIZE = 46, FONT = 'Inter, system-ui, sans-serif';
  const byId = new Map(), near = new Map();
  let data, nodes, edges, focus = null, matches = null, exporting = false;
  const kindColour = { c: 'sky', p: 'amber', f: 'pink' };
  const nodeColour = (n) => n['color.border'] || theme[kindColour[String(n.id)[0]] ?? 'violet'];
  const short = (t) => (t.length > 28 ? `${t.slice(0, 27)}…` : t);

  const drawNode = (n) => ({ ctx, x, y, state: s }) => {
    const dim = focus && !focus.has(n.id);
    const lit = focus && focus.has(n.id) && (s.hover || s.selected);
    return {
      drawNode() {
        const colour = nodeColour(n), c = rgb(colour), half = SIZE / 2;
        ctx.save();
        ctx.globalAlpha = dim ? .16 : 1;
        if (lit || matches?.has(n.id)) ctx.shadowColor = colour, ctx.shadowBlur = 26 * network.getScale() * devicePixelRatio;
        const tile = () => { ctx.beginPath(); ctx.roundRect(x - half, y - half, SIZE, SIZE, 13); };
        const own = n.glyph !== false;
        tile(), ctx.fillStyle = own ? colour : '#eceaf1', ctx.fill();
        ctx.shadowBlur = 0;
        const shine = ctx.createLinearGradient(x, y - half, x, y + half);
        shine.addColorStop(0, 'rgba(255,255,255,.22)'), shine.addColorStop(.5, 'rgba(255,255,255,0)'), shine.addColorStop(1, 'rgba(0,0,0,.14)');
        tile(), ctx.fillStyle = shine, ctx.fill();
        // A rim that separates the tile from the background, also when the role's colour is close to it.
        ctx.lineWidth = own ? 1 : 3.5, ctx.strokeStyle = own ? (contrast(c, rgb(theme.bg)) < 1.6 ? theme.soft : 'rgba(128,128,128,.35)') : colour, ctx.stroke();
        if (s.selected) {
          ctx.beginPath(), ctx.roundRect(x - half - 4.5, y - half - 4.5, SIZE + 9, SIZE + 9, 16);
          ctx.lineWidth = 2.5, ctx.strokeStyle = theme.hue, ctx.stroke();
        }
        const img = n.image && (own ? glyph(n.image, contrast(c, [255, 255, 255]) > contrast(c, [16, 14, 22]) * .72 ? '#fff' : '#100e16') : picture(n.image));
        const side = own ? 30 : 42;  // the original pictures have room around them
        if (img) ctx.drawImage(img, x - side / 2, y - side / 2, side, side);
        ctx.restore();
      },
      drawExternalLabel() {
        // Zoomed far out only the busy nodes keep a name, drawn large enough to be read.
        const scale = network.getScale(), lone = focus && focus.has(n.id);
        const all = scale >= .55 || (data.nodes.length <= 90 && scale >= .34);
        if (!n.label || (!exporting && !all && !lone && !((near.get(n.id)?.size ?? 0) >= 6 && scale >= .16))) return;
        const k = exporting ? 1 : Math.min(3, Math.max(1, .74 / scale));
        ctx.save();
        ctx.globalAlpha = dim ? .12 : 1;
        ctx.textAlign = 'center', ctx.textBaseline = 'top';
        n.label.split('\n').forEach((line, i) => {
          ctx.font = `${i ? 400 : 600} ${(i ? 11 : 12.5) * k}px ${FONT}`;
          const text = short(line), top = y + SIZE / 2 + 6 + i * 15 * k;
          ctx.lineJoin = 'round', ctx.lineWidth = 4 * k, ctx.strokeStyle = theme.bg;
          ctx.strokeText(text, x, top);
          ctx.fillStyle = i ? theme.soft : theme.ink;
          ctx.fillText(text, x, top);
        });
        ctx.restore();
      },
      nodeDimensions: { width: SIZE, height: SIZE },
    };
  };

  const tip = (first, second) => {
    const e = el('div');
    e.append(el('b', first));
    if (second) e.append(el('span', second));
    return e;
  };
  const fact = (n, label) => n.title?.find((f) => f[0] === label)?.[1];

  const nodeItem = (n) => ({
    id: n.id, shape: 'custom', ctxRenderer: drawNode(n), size: SIZE / 2,
    title: tip(n.name ?? '', fact(n, 'Role') ?? fact(n, 'Type') ?? fact(n, 'Power Panel') ?? ''),
  });

  const edgeColour = (e) => visible(e.color || '#2b7ce9');
  const edgeLook = (e, faded) => {
    const colour = edgeColour(e);
    return { color: colour, highlight: colour, hover: colour, inherit: false, opacity: faded ? .08 : .92 };
  };
  // A cable's name steps back with its line.
  const edgeFont = (faded) => ({ color: faded ? 'transparent' : theme.ink, strokeColor: faded ? 'transparent' : theme.bg });
  const edgeItems = () => {
    const pairs = new Map();
    const key = (e) => [String(e.from), String(e.to)].sort().join(' ');
    for (const e of data.edges) pairs.set(key(e), (pairs.get(key(e)) ?? 0) + 1);
    const seen = new Map();
    return data.edges.map((e) => {
      const k = key(e), of = pairs.get(k), i = seen.get(k) ?? 0;
      seen.set(k, i + 1);
      let smooth = e.smooth ? { enabled: true, type: 'continuous', roundness: .35 } : false;
      if (of > 1 && e.from !== e.to) {
        const bend = (i - (of - 1) / 2) * Math.min(.3, .9 / of), flip = String(e.from) < String(e.to) ? 1 : -1;
        smooth = Math.abs(bend) < .01 ? false : { enabled: true, type: bend * flip > 0 ? 'curvedCW' : 'curvedCCW', roundness: Math.abs(bend) };
      }
      const item = { id: e.id, from: e.from, to: e.to, smooth, color: edgeLook(e), width: e.width ?? 2.2, title: tip(e.title?.kind ?? '', e.title ? `${e.title.a[0]} – ${e.title.b[0]}` : '') };
      if (e.dashes) item.dashes = e.dashes === true ? [9, 6] : e.dashes;
      if (e.label) item.label = e.label;
      return item;
    });
  };

  // ---- hover, search: what is in focus stays, the rest steps back ----
  const setFocus = (set) => {
    const before = focus;
    focus = set;
    if (!network || (!before && !set)) return;
    edges.update(data.edges.map((e) => {
      const faded = !!set && !(set.has(e.from) && set.has(e.to));
      return { id: e.id, color: edgeLook(e, faded), font: edgeFont(faded) };
    }));
    network.redraw();
  };
  const around = (id) => new Set([id, ...(near.get(id) ?? [])]);

  // ---- groups: rectangles around the devices of one site, location, rack or virtual chassis ----
  const GROUPS = [['group_sites', 'site', 'Site', 'coral', 84], ['group_locations', 'location', 'Location', 'violet', 77], ['group_racks', 'rack', 'Rack', 'sky', 70], ['group_virtualchassis', 'virtual_chassis', 'Virtual Chassis', 'amber', 63]];
  let rectangles = [];
  const drawGroups = (ctx) => {
    rectangles = [];
    for (const [option, field, , hue, pad] of GROUPS) {
      if (data.options[option] !== 'on') continue;
      const boxes = new Map();
      for (const n of data.nodes) {
        const id = n[`${field}_id`];
        if (id == null) continue;
        const p = network.getPosition(n.id), low = p.y + (n.label_num_lines ?? 1) * 16;
        const b = boxes.get(id);
        if (!b) boxes.set(id, { name: n[field], ids: [n.id], x1: p.x, x2: p.x, y1: p.y, y2: low });
        else b.ids.push(n.id), b.x1 = Math.min(b.x1, p.x), b.x2 = Math.max(b.x2, p.x), b.y1 = Math.min(b.y1, p.y), b.y2 = Math.max(b.y2, low);
      }
      for (const b of boxes.values()) {
        const r = { x1: b.x1 - pad, y1: b.y1 - pad, x2: b.x2 + pad, y2: b.y2 + pad, ids: b.ids };
        rectangles.push(r);
        ctx.save();
        ctx.beginPath(), ctx.roundRect(r.x1, r.y1, r.x2 - r.x1, r.y2 - r.y1, 22);
        ctx.fillStyle = theme[hue], ctx.globalAlpha = .06, ctx.fill();
        ctx.strokeStyle = theme[hue], ctx.globalAlpha = .65, ctx.lineWidth = 2, ctx.stroke();
        const size = Math.min(30, Math.max(13, 9 / network.getScale()));
        ctx.globalAlpha = 1, ctx.fillStyle = theme[hue], ctx.font = `600 ${size}px ${FONT}`;
        // Each level writes its name in another corner, so nested rectangles do not write over each other.
        const at = { group_sites: ['left', r.x1 + 16, r.y1 - 7], group_locations: ['left', r.x1 + 16, r.y1 + 22], group_racks: ['right', r.x2 - 16, r.y1 + 22], group_virtualchassis: ['right', r.x2 - 14, r.y2 - 12] }[option];
        ctx.textAlign = at[0], ctx.fillText(short(String(b.name ?? '')), at[1], at[2]);
        ctx.restore();
      }
    }
  };

  const drawGrid = (ctx, grid) => {
    const from = network.DOMtoCanvas({ x: 0, y: 0 }), to = network.DOMtoCanvas({ x: box.clientWidth, y: box.clientHeight });
    if ((to.x - from.x) / grid > 300) return;  // zoomed far out the grid would be a grey wash
    ctx.save();
    ctx.strokeStyle = theme.line, ctx.lineWidth = 1 / network.getScale(), ctx.beginPath();
    for (let x = Math.ceil(from.x / grid) * grid; x < to.x; x += grid) ctx.moveTo(x, from.y), ctx.lineTo(x, to.y);
    for (let y = Math.ceil(from.y / grid) * grid; y < to.y; y += grid) ctx.moveTo(from.x, y), ctx.lineTo(to.x, y);
    ctx.stroke(), ctx.restore();
  };

  // Names of ports at the ends of the lines.
  const drawEnds = (ctx) => {
    if (!exporting && network.getScale() < .65) return;
    ctx.save();
    ctx.font = `500 10.5px ${FONT}`, ctx.textAlign = 'center', ctx.textBaseline = 'middle';
    for (const e of data.edges) {
      if (!e.drawTerminationLabel || (focus && !(focus.has(e.from) && focus.has(e.to)))) continue;
      const line = network.body.edges[e.id];
      if (!line?.edgeType) continue;
      for (const [text, t] of [[e.cable_a_name, .24], [e.cable_b_name, .76]]) {
        const p = line.edgeType.getPoint(t), w = ctx.measureText(short(text)).width + 10;
        ctx.beginPath(), ctx.roundRect(p.x - w / 2, p.y - 8, w, 16, 5);
        ctx.fillStyle = theme.card, ctx.fill(), ctx.lineWidth = 1, ctx.strokeStyle = edgeColour(e), ctx.stroke();
        ctx.fillStyle = theme.ink, ctx.fillText(short(text), p.x, p.y + .5);
      }
    }
    ctx.restore();
  };

  // ---- where nodes start: stored places stay; grouped maps are packed box in box, others start near their neighbours ----
  const ordered = (list) => {  // breadth first, so that neighbours are next to each other
    const left = new Map(list.map((n) => [n.id, n])), out = [];
    const most = [...list].sort((a, b) => (near.get(b.id)?.size ?? 0) - (near.get(a.id)?.size ?? 0));
    for (const start of most) {
      if (!left.has(start.id)) continue;
      const queue = [start.id];
      left.delete(start.id), out.push(start);
      for (let i = 0; i < queue.length; i++) {
        for (const next of near.get(queue[i]) ?? []) {
          const n = left.get(next);
          if (n) left.delete(next), out.push(n), queue.push(next);
        }
      }
    }
    return out;
  };
  const pack = (list, levels) => {
    if (!levels.length) {
      const columns = Math.ceil(Math.sqrt(list.length * 1.6)), at = new Map();
      ordered(list).forEach((n, i) => at.set(n.id, { x: (i % columns) * 140, y: Math.floor(i / columns) * 130 }));
      return { at, w: (Math.min(columns, list.length) - 1) * 140, h: (Math.ceil(list.length / columns) - 1) * 130 };
    }
    const [[, field, , , pad], ...rest] = levels;
    const parts = new Map();
    for (const n of list) {
      const id = n[`${field}_id`] ?? 0;
      if (!parts.has(id)) parts.set(id, []);
      parts.get(id).push(n);
    }
    const blocks = [...parts.values()].map((p) => pack(p, rest)).sort((a, b) => b.h - a.h || b.w - a.w);
    const gapX = 2 * pad + 30, gapY = 2 * pad + 70;
    const area = blocks.reduce((sum, b) => sum + (b.w + gapX) * (b.h + gapY), 0);
    const wide = Math.max(Math.sqrt(area * 1.7), ...blocks.map((b) => b.w));
    const at = new Map();
    let x = 0, y = 0, high = 0, w = 0;
    for (const b of blocks) {
      if (x > 0 && x + b.w > wide) x = 0, y += high + gapY, high = 0;
      for (const [id, p] of b.at) at.set(id, { x: p.x + x, y: p.y + y });
      w = Math.max(w, x + b.w), high = Math.max(high, b.h), x += b.w + gapX;
    }
    return { at, w, h: y + high };
  };
  const place = () => {
    const levels = GROUPS.filter(([option]) => data.options[option] === 'on');
    const free = data.nodes.filter((n) => n.physics !== false);
    if (levels.length) {
      const { at, w, h } = pack(free, levels);
      const fixed = data.nodes.filter((n) => n.physics === false);
      const below = fixed.length ? Math.max(...fixed.map((n) => n.y)) + 260 : -h / 2;
      return { at: new Map([...at].map(([id, p]) => [id, { x: p.x - w / 2, y: p.y + below }])), moving: false };
    }
    const at = new Map();
    ordered(free).forEach((n, i) => {  // a sunflower spiral, neighbours side by side
      const r = 62 * Math.sqrt(i + .5), a = i * 2.39996;
      at.set(n.id, { x: r * Math.cos(a), y: r * Math.sin(a) });
    });
    return { at, moving: free.length > 0 };
  };

  // ---- the view ----
  // whole: for a picture of the map, where nothing floats on it.
  const view = (whole) => {
    const all = Object.values(network.getPositions());
    const xs = all.map((p) => p.x), ys = all.map((p) => p.y);
    const grouped = GROUPS.some(([o]) => data.options[o] === 'on') ? 90 : 0;
    const x1 = Math.min(...xs) - 80 - grouped, x2 = Math.max(...xs) + 80 + grouped, y1 = Math.min(...ys) - 40 - grouped, y2 = Math.max(...ys) + 70 + grouped;
    const side = !whole && root.classList.contains('open') && box.clientWidth > 720 ? panel.offsetWidth + 12 : 0, top = whole ? 0 : box.clientWidth > 720 ? 56 : 108;
    const scale = Math.min(1.35, (box.clientWidth - side - 24) / (x2 - x1), (box.clientHeight - top - 12) / (y2 - y1));
    return { position: { x: (x1 + x2) / 2, y: (y1 + y2) / 2 }, scale: Math.max(scale, .03), offset: { x: -side / 2, y: top / 2 } };
  };
  const fit = (animate) => network.moveTo({ ...view(), animation: animate && !calm.matches ? { duration: 350, easingFunction: 'easeInOutQuad' } : false });

  const showCard = (item) => {
    card.replaceChildren();
    if (!item) return void (card.hidden = true);
    const close = el('button', '×', { type: 'button', class: 'tv-close', 'aria-label': 'Close' });
    close.addEventListener('click', () => { card.hidden = true; network.unselectAll(); setFocus(null); box.focus(); });
    const head = el('h2'), dot = el('i'), list = el('dl');
    const rows = item.rows, colour = item.colour;
    dot.style.setProperty('--c', colour);
    head.append(dot, el('span', item.head));
    for (const [label, value] of rows) {
      const row = el('div');
      row.append(el('dt', label), el('dd', value));
      list.append(row);
    }
    card.append(close, head, list);
    if (item.href) card.append(el('a', 'Open', { class: 'button', href: item.href }));
    card.hidden = false;
  };
  const nodeCard = (n) => ({ head: n.name ?? n.label ?? '', colour: nodeColour(n), rows: n.title ?? [], href: n.href });
  const edgeCard = (e) => {
    const t = e.title ?? {}, rows = [];
    if (t.a) rows.push(['A', `${t.a[0]} ${t.a[1] ? `[${t.a[1]}]` : ''}`], ['B', `${t.b[0]} ${t.b[1] ? `[${t.b[1]}]` : ''}`]);
    if (t.provider) rows.unshift(['Provider', t.provider]);
    if (t.label) rows.push(['Label', t.label]);
    return { head: t.kind ?? 'Connection', colour: edgeColour(e), rows, href: e.href };
  };

  // ---- moving and saving ----
  const snap = (v, grid) => Math.round(v / grid) * grid;
  const save = async (ids) => {
    const at = network.getPositions(ids);
    // Why a position was not saved, in the server's words; the node stays where it was put, in this view.
    const answers = await Promise.all(ids.map((id) => fetch(`${root.dataset.api}save-coords/save_coords/`, {
      method: 'PATCH', headers: { 'X-CSRFToken': csrf(), 'Content-Type': 'application/json', Accept: 'application/json' },
      body: JSON.stringify({ node_id: String(id), x: Math.round(at[id].x), y: Math.round(at[id].y), group: data.group }),
    }).then(async (r) => (r.ok ? null : (await r.json().catch(() => ({}))).status ?? `error ${r.status}`), () => 'no answer')));
    const failed = answers.filter((why) => why);
    if (failed.length) toast(`Not saved: ${failed[0]}`);
  };

  // ---- build ----
  const progress = (share) => {
    const bar = $('tv-progress');
    bar.hidden = share >= 1, bar.firstElementChild.style.width = `${Math.round(share * 100)}%`;
  };
  const message = (text, more) => {
    state.hidden = false;
    state.replaceChildren(el('p', text));
    if (more) state.append(el('p', more));
  };

  const draw = () => {
    readTheme();
    if (!data.nodes.length) {
      message(data.empty === 'no_devices' ? 'No device matches.' : 'Nothing to draw.', data.empty === 'no_devices' ? 'Change the filters.' : 'Try “Unconnected” or “Cables”.');
      return;
    }
    state.hidden = true;
    if (data.note && !sessionStorage.getItem('tv-note')) sessionStorage.setItem('tv-note', '1'), toast(data.note);
    for (const n of data.nodes) byId.set(n.id, n), near.set(n.id, new Set());
    for (const e of data.edges) {
      if (e.from === e.to) continue;
      near.get(e.from)?.add(e.to), near.get(e.to)?.add(e.from);
    }
    const { at, moving } = place(), grid = data.options.grid_size ?? 0;
    nodes = new vis.DataSet(data.nodes.map((n) => {
      const start = at.get(n.id);
      return { ...nodeItem(n), x: start?.x ?? n.x, y: start?.y ?? n.y, physics: moving && n.physics !== false };
    }));
    edges = new vis.DataSet(edgeItems());
    const many = data.nodes.length;
    network = new vis.Network(box, { nodes, edges }, {
      layout: { improvedLayout: false, randomSeed: 7 },
      interaction: { hover: true, hoverConnectedEdges: false, selectConnectedEdges: false, multiselect: true, tooltipDelay: 350, keyboard: { enabled: true, bindToWindow: false }, hideEdgesOnDrag: many > 300, hideEdgesOnZoom: many > 800 },
      nodes: { chosen: false },
      edges: { hoverWidth: 1, selectionWidth: 1.5, font: { color: theme.ink, strokeColor: theme.bg, strokeWidth: 4, size: 11, face: FONT } },
      physics: {
        enabled: moving, solver: 'forceAtlas2Based', maxVelocity: 40, minVelocity: 1,
        forceAtlas2Based: { gravitationalConstant: -95, centralGravity: .014, springLength: 120, springConstant: .06, damping: .65, avoidOverlap: .85 },
        stabilization: { enabled: true, iterations: calm.matches ? 600 : many > 250 ? 150 : 140, updateInterval: 20, fit: false },
      },
    });

    root.network = network;  // for tests and for the browser's console
    let running = moving, limit;
    const rest = () => {
      if (!running) return;
      running = false;
      clearTimeout(limit);
      network.setOptions({ physics: { enabled: false } });
      progress(1), fit(true);
      root.dataset.ready = '';
    };
    network.on('stabilizationProgress', (p) => progress(p.iterations / p.total * .9));
    network.once('stabilizationIterationsDone', () => {
      fit(false);
      if (calm.matches) return setTimeout(rest, 0);
      limit = setTimeout(rest, 3000);  // the map comes to rest, so that a page in the background costs nothing
    });
    network.once('stabilized', rest);
    network.on('beforeDrawing', (ctx) => { if (grid > 0) drawGrid(ctx, grid); drawGroups(ctx); });
    network.on('afterDrawing', drawEnds);
    if (!moving) requestAnimationFrame(() => { fit(false); root.dataset.ready = ''; });
    else fit(false);

    network.on('hoverNode', (p) => { if (!matches) setFocus(around(p.node)); });
    network.on('blurNode', () => { if (!matches) setFocus(network.getSelectedNodes().length === 1 ? around(network.getSelectedNodes()[0]) : null); });
    network.on('click', (p) => {
      if (p.nodes.length === 1 && p.nodes[0] != null && network.getNodeAt(p.pointer.DOM) != null) {
        setFocus(around(p.nodes[0])), showCard(nodeCard(byId.get(p.nodes[0])));
        return;
      }
      const edge = network.getEdgeAt(p.pointer.DOM);
      if (edge != null) return showCard(edgeCard(data.edges.find((e) => e.id === edge)));
      showCard(null), setFocus(matches);
      // A click on the line of a group's rectangle selects its devices, to move them together.
      const { x, y } = p.pointer.canvas, off = 8 / Math.min(1, network.getScale());
      const hit = rectangles.filter((r) => x > r.x1 - off && x < r.x2 + off && y > r.y1 - off && y < r.y2 + off && (x < r.x1 + off || x > r.x2 - off || y < r.y1 + off || y > r.y2 - off)).pop();
      if (hit) network.selectNodes(hit.ids, false);
    });
    network.on('doubleClick', (p) => {
      const id = network.getNodeAt(p.pointer.DOM), edge = network.getEdgeAt(p.pointer.DOM);
      const href = id != null ? byId.get(id).href : edge != null ? data.edges.find((e) => e.id === edge)?.href : null;
      if (href) window.open(href, '_blank', 'noopener');
    });
    network.on('dragStart', (p) => { if (p.nodes.length) rest(); });
    network.on('dragEnd', (p) => {
      if (!p.nodes.length) return;
      if (grid > 0) {
        const moved = network.getPositions(p.nodes);
        for (const id of p.nodes) network.moveNode(id, snap(moved[id].x, grid), snap(moved[id].y, grid));
      }
      if (data.save) save(p.nodes);
    });

    const count = `${data.nodes.length} · ${data.edges.length}`;
    $('tv-count').textContent = count;
    $('tv-count').title = `${data.nodes.length} nodes, ${data.edges.length} connections`;
    $('tv-png').disabled = $('tv-xml').disabled = false;

    // full screen has another size: everything is shown again
    // The new size may be there before or after the event, so it looks a little later.
    document.addEventListener('fullscreenchange', () => setTimeout(() => fit(false), 250));

    // search on the map
    const find = $('tv-search');
    let turn = 0;
    const text = (n) => [n.name, n.label, ...(n.title ?? []).map((f) => f[1])].join('\n').toLowerCase();
    find.addEventListener('input', () => {
      const q = find.value.trim().toLowerCase();
      matches = q ? new Set(data.nodes.filter((n) => text(n).includes(q)).map((n) => n.id)) : null;
      turn = 0;
      $('tv-count').textContent = matches ? `${matches.size} found` : count;
      setFocus(matches);
    });
    find.addEventListener('keydown', (e) => {
      if (e.key === 'Escape') find.value = '', find.dispatchEvent(new Event('input')), showCard(null), network.unselectAll();
      if (e.key !== 'Enter' || !matches?.size) return;
      e.preventDefault();
      const id = [...matches][turn++ % matches.size];
      network.selectNodes([id], false), showCard(nodeCard(byId.get(id)));
      network.focus(id, { scale: 1.1, animation: calm.matches ? false : { duration: 350, easingFunction: 'easeInOutQuad' } });
    });
    box.addEventListener('keydown', (e) => { if (e.key === 'Escape') showCard(null), network.unselectAll(), setFocus(matches); });

    // light or dark may change while the page is open
    const repaint = () => {
      readTheme(), tinted.clear();
      edges.update(data.edges.map((e) => ({ id: e.id, color: edgeLook(e, !!focus && !(focus.has(e.from) && focus.has(e.to))), font: edgeFont(!!focus && !(focus.has(e.from) && focus.has(e.to))) })));
      network.redraw();
    };
    new MutationObserver(repaint).observe(document.documentElement, { attributes: true, attributeFilter: ['data-theme'] });
    matchMedia('(prefers-color-scheme: dark)').addEventListener('change', repaint);
  };

  $('tv-fit').addEventListener('click', () => network && fit(true));

  // ---- downloads ----
  const download = (href, name) => {
    const a = el('a', null, { href, download: name });
    document.body.append(a), a.click(), a.remove();
  };
  $('tv-png').addEventListener('click', () => {
    const back = { position: network.getViewPosition(), scale: network.getScale() };
    const shown = focus;
    setFocus(null);
    exporting = true;
    network.moveTo(view(true));
    network.once('afterDrawing', () => setTimeout(() => {
      const map = box.querySelector('canvas'), out = document.createElement('canvas');
      out.width = map.width, out.height = map.height;
      const g = out.getContext('2d');
      g.fillStyle = theme.bg, g.fillRect(0, 0, out.width, out.height);
      g.drawImage(map, 0, 0);
      download(out.toDataURL('image/png'), 'topology.png');
      exporting = false;
      setFocus(shown);
      network.moveTo(back);
    }, 0));
    network.redraw();
  });
  $('tv-xml').addEventListener('click', async () => {
    try {
      const r = await fetch(`${root.dataset.api}xml-export/${location.search}`);
      if (!r.ok) throw new Error(r.status);
      const url = URL.createObjectURL(new Blob([await r.text()], { type: 'application/xml' }));
      download(url, 'topology.xml');
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    } catch (e) {
      toast(`Export failed: ${e.message}`);
    }
  });

  state.hidden = false;
  fetch(root.dataset.src + location.search, { headers: { Accept: 'application/json' } })
    .then(async (r) => {
      const answer = await r.json().catch(() => ({}));
      if (!r.ok) throw new Error(answer.detail ?? answer.status ?? `${r.status}`);
      return answer;
    })
    .then((answer) => {
      data = answer;
      data.options ??= {};
      data.nodes = Array.isArray(data.nodes) ? data.nodes : [];
      data.edges = Array.isArray(data.edges) ? data.edges : [];
      draw();
    })
    .catch((e) => message('The map could not be drawn.', e.message));
})();
