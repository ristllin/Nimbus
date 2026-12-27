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
    if (tag === 'BUTTON' || tag === 'SUMMARY' || tag === 'SELECT' || tag === 'INPUT' || tag === 'TEXTAREA' || (link && !inSentence) || (typeof e.onclick === 'function' && !e.disabled) || /^(button|option)$/.test(e.getAttribute('role') || '')) {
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
// One line per finding, the same finding once.
export const lines = (view, rows) => [...new Set(rows.map(({ kind, what, text, ...m }) => `${view}: ${kind}: ${what} "${text}" ${JSON.stringify(m)}`))];
