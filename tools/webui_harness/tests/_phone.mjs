// Lane E2-PAGE1: the probe of the phone spec (121_phone.spec.mjs) and of its contact sheet.
// What a person on a phone cannot read or hit, on the screen as it is now: [{kind, what, text, ...}].
// Runs in the page. A word is a run of letters and digits; one that would not fit on a line of its own
// (over 240 px) may break, a line may end after a hyphen, a slash or a dot.
export function probe() {
  const out = [], cv = document.createElement('canvas').getContext('2d');
  const name = (e) => { let s = e.tagName.toLowerCase(); if (e.id) return s + '#' + e.id;
    const c = typeof e.className === 'string' ? e.className.trim().split(/\s+/).filter(Boolean) : [];
    if (c.length) s += '.' + c.join('.');
    const p = e.closest('[id]'); return p ? '#' + p.id + ' ' + s : s; };
  const add = (kind, e, text, more) => out.push({ kind, what: name(e), text: String(text || '').trim().slice(0, 70), ...more });
  const seen = (e) => { const r = e.getBoundingClientRect(), c = getComputedStyle(e);
    return r.width > 1 && r.height > 1 && r.right > 0 && c.visibility !== 'hidden' && c.display !== 'none' && (!e.checkVisibility || e.checkVisibility()); };
  const over = document.querySelector('#searchOverlay,#modalOv.show,#authgate') || ((o) => (o && o.style.display !== 'none' ? o : null))(document.querySelector('#onbov'));
  const all = [...(over || document.body).querySelectorAll('*')].filter((e) => !/^(SCRIPT|STYLE|OPTION|OPTGROUP|DATALIST)$/i.test(e.tagName) && !e.closest('svg') && seen(e));
  for (const e of all) {
    const c = getComputedStyle(e), r = e.getBoundingClientRect(), fs = parseFloat(c.fontSize), tag = e.tagName;
    const texts = [...e.childNodes].filter((n) => n.nodeType === 3 && n.nodeValue.trim());
    const own = texts.map((n) => n.nodeValue.trim()).join(' ');
    const box = tag === 'INPUT' && /^(checkbox|radio)$/.test(e.type);
    if (own && fs < 12) add('text under 12 px', e, own, { px: fs });
    if (/^(INPUT|SELECT|TEXTAREA)$/.test(tag) && !box && !/^(range|file)$/.test(e.type)) {
      if (fs < 16) add('field under 16 px', e, e.placeholder || e.id, { px: fs });
      cv.font = `${c.fontWeight} ${c.fontSize} ${c.fontFamily}`;
      const room = e.clientWidth - parseFloat(c.paddingLeft) - parseFloat(c.paddingRight);
      if (tag === 'SELECT') [...e.options].forEach((o) => { const t = o.selected ? o.text : o.dataset.s || o.text, w = cv.measureText(t).width;   // as it shows once chosen; the arrow: 24 px, Safari's is the widest
        if (w <= room - 24) return;
        const under = e.nextElementSibling, own = under && under.classList.contains('mnote') && (o.dataset.full || '').includes(t);
        if (!own || (o.selected && !under.innerText.includes(t))) add('select text cut', e, t, { need: Math.round(w), room: Math.round(room - 24) }); });
      else if (tag === 'INPUT' && e.placeholder) { const w = cv.measureText(e.placeholder).width;
        if (w > room + 0.5) add('placeholder cut', e, e.placeholder, { need: Math.round(w), room: Math.round(room) }); }
    }
    // a control: its own box, the label around a checkbox, the halo of a round ? button
    const link = tag === 'A' && e.hasAttribute('href'), said = link && e.parentElement ? [...e.parentElement.childNodes].filter((n) => n.nodeType === 3).map((n) => n.nodeValue).join('') : '';
    const inSentence = link && c.display === 'inline' && (said.match(/\p{L}/gu) || []).length >= 10;
    if (tag === 'BUTTON' || tag === 'SUMMARY' || tag === 'SELECT' || tag === 'INPUT' || tag === 'TEXTAREA' || (link && !inSentence) || (typeof e.onclick === 'function' && !e.disabled && !inSentence) || /^(button|option)$/.test(e.getAttribute('role') || '')) {
      let w = r.width, h = r.height;
      const lab = box && e.closest('label'); if (lab) { const l = lab.getBoundingClientRect(); w = l.width; h = l.height; }
      const halo = getComputedStyle(e, '::after'); if (halo.content !== 'none' && halo.position === 'absolute') { w -= parseFloat(halo.left) + parseFloat(halo.right) || 0; h -= parseFloat(halo.top) + parseFloat(halo.bottom) || 0; }
      if (Math.round(h) < 44 || Math.round(w) < 44) add('touch target under 44 px', e, own || e.getAttribute('aria-label') || e.placeholder || e.textContent, { w: Math.round(w), h: Math.round(h) });
    }
    if ((texts.length || box || tag === 'BUTTON') && r.right > innerWidth + 1) add('past the right edge', e, own, { right: Math.round(r.right) });
    for (const n of texts) {
      const rg = document.createRange(); rg.selectNodeContents(n);
      const right = Math.max(...[...rg.getClientRects()].map((q) => q.right));
      for (let a = e; a && a !== document.body; a = a.parentElement) {
        const o = getComputedStyle(a).overflowX; if (o === 'visible') continue;
        if (right > a.getBoundingClientRect().right + 1) { add('text cut', e, own); break; } }
      for (const m of n.nodeValue.matchAll(/[\p{L}\p{N}]{2,}/gu)) {
        rg.setStart(n, m.index); rg.setEnd(n, m.index + m[0].length);
        if (/:\/\/\S*$/.test(n.nodeValue.slice(0, m.index))) continue;   // a web address breaks where it must
        const lines = [...rg.getClientRects()]; if (new Set(lines.map((q) => Math.round(q.top))).size < 2) continue;
        if (lines.reduce((a, q) => a + q.width, 0) <= 240) add('word broken', e, m[0], { in: own.slice(0, 40) });
      }
    }
  }
  (window.__drawn || []).forEach(([k, t, px]) => { if (!k.isConnected || !seen(k)) return; const at = px * k.clientWidth / k.width;
    if (at < 11.9 && !out.some((o) => o.kind === 'text under 12 px' && o.what === name(k))) add('text under 12 px', k, t, { px: +at.toFixed(1) }); });
  if (document.documentElement.scrollWidth > innerWidth + 1) add('page scrolls sideways', document.documentElement, '', { need: document.documentElement.scrollWidth });
  const bar = document.querySelector('.side'); if (bar && !over && bar.scrollWidth > bar.clientWidth + 1) add('page scrolls sideways', bar, 'tab bar', { need: bar.scrollWidth });
  return out;
}
// What the eye needs, on a phone and on a desktop screen (128_looks.spec.mjs): text of 4.5 to 1 or more against its
// ground, 8 px between a button and what stands above or beside it, a button that destroys not in the main color.
export function look() {
  const out = [], loud = getComputedStyle(document.documentElement).getPropertyValue('--teal').trim();
  const name = (e) => { const p = e.closest('[id]'); return (p ? '#' + p.id + ' ' : '') + e.tagName.toLowerCase() + (typeof e.className === 'string' && e.className ? '.' + e.className.trim().split(/\s+/).join('.') : ''); };
  const add = (kind, e, text, more) => out.push({ kind, what: name(e), text: String(text).trim().slice(0, 40), ...more });
  const seen = (e) => { const r = e.getBoundingClientRect(), c = getComputedStyle(e); return r.width > 1 && r.height > 1 && c.visibility !== 'hidden' && c.display !== 'none' && (!e.checkVisibility || e.checkVisibility()); };
  const rgb = (s) => { if (s[0] === '#') return [1, 3, 5].map((i) => parseInt(s.slice(i, i + 2), 16)).concat(1); const m = s.match(/[\d.]+/g).map(Number); return [m[0], m[1], m[2], m[3] === undefined ? 1 : m[3]]; };
  const mix = (a, b) => [0, 1, 2].map((i) => a[i] * a[3] + b[i] * (1 - a[3])).concat(1);
  const ground = (e) => { const st = []; for (let a = e; a; a = a.parentElement) { const c = rgb(getComputedStyle(a).backgroundColor); if (c[3]) st.push(c); if (c[3] === 1) break; } return st.reverse().reduce((g, c) => mix(c, g), [20, 21, 24, 1]); };
  const lum = (c) => { const [r, g, b] = c.slice(0, 3).map((v) => { v /= 255; return v <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4; }); return 0.2126 * r + 0.7152 * g + 0.0722 * b; };
  const ratio = (c, g) => { const a = lum(mix(c, g)), b = lum(g); return (Math.max(a, b) + 0.05) / (Math.min(a, b) + 0.05); };
  const boxes = [];
  for (const e of document.querySelectorAll('.pane *')) {
    if (!seen(e) || e.closest('[aria-hidden=true],option')) continue;
    const own = [...e.childNodes].filter((n) => n.nodeType === 3 && n.nodeValue.trim()).map((n) => n.nodeValue.trim()).join(' ');
    const ctl = /^(BUTTON|INPUT|SELECT|TEXTAREA)$/.test(e.tagName), g = ground(e);
    if (!e.disabled && (own || e.placeholder)) {
      let op = 1; for (let x = e; x; x = x.parentElement) op *= +getComputedStyle(x).opacity;
      const c = rgb(getComputedStyle(e, own ? null : '::placeholder').color), k = ratio([c[0], c[1], c[2], c[3] * op], g);
      if (k < 4.5) add('contrast under 4.5', e, own || e.placeholder, { ratio: +k.toFixed(2) });
    }
    if (e.tagName === 'BUTTON' && !e.disabled && /^(Delete|Deny|Forget|Erase|Remove|Clear|Revoke|Discard|Reset|x$)/.test(e.textContent.trim()) && String(g) === String(rgb(loud))) add('destroys in the main color', e, e.textContent);
    if (ctl && !/^(checkbox|radio)$/.test(e.type) && !e.classList.contains('qh')) boxes.push([e, e.getBoundingClientRect(), true]);
    else if (own && !e.closest('button,select,label,summary')) { const r = document.createRange(); r.selectNodeContents(e); boxes.push([e, r.getBoundingClientRect(), false]); }
  }
  for (const [e, r] of boxes) if (e.tagName === 'BUTTON' && !e.closest('.subtabs,.modeswitch')) for (const [o, q, control] of boxes) {
    if (o === e || e.contains(o) || o.contains(e) || o.closest('#chatLog') !== e.closest('#chatLog')) continue;
    const dx = Math.max(q.left - r.right, r.left - q.right), dy = Math.max(q.top - r.bottom, r.top - q.bottom), next = (o.textContent || o.id).trim().slice(0, 40);
    if (dx < 0 && dy >= -4 && dy < 7.5 && q.top < r.top) add('under 8 px to what is above', e, e.textContent, { above: next, px: +dy.toFixed(1) });
    if (control && dy < 0 && dx >= -4 && dx < 7.5 && q.left < r.left) add('under 8 px to what is beside', e, e.textContent, { beside: next, px: +dx.toFixed(1) });
  }
  return out;
}
// One line per finding, the same finding once.
export const lines = (view, rows) => [...new Set(rows.map(({ kind, what, text, ...m }) => `${view}: ${kind}: ${what} "${text}" ${JSON.stringify(m)}`))];
