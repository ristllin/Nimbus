// Lane E2-PAGE1: press every control of a screen, one by one, and say what each one did. For 123_controls_act.spec.mjs.

// What a person would type before pressing the button beside it; anything else gets a plain word.
const TYPED = { devTz: 'CET-1CEST,M3.5.0,M10.5.0/3', tchCal: '300,3700,250,3650', connBlob: '[]', tavKey: 'tvly-example', tgToken: '123456789:AAHexampleexampleexampleexample',
  key_cumulo: 'cumulo_sk_example', wkQuietEnd: '09:30' };
// What has to be there before a control can act: a skill in the editor, a file in the picker, words in the box.
const READY = {
  '#skSave': (p) => p.locator('#skList').getByText('household-energy-notes').click(),
  '#skDel': (p) => p.locator('#skList').getByText('household-energy-notes').click(),
  '#upBtn': (p) => p.locator('#upFile').setInputFiles({ name: 'notes.txt', mimeType: 'text/plain', buffer: Buffer.from('hello') }),
  '#chatSend': (p) => p.locator('#chatInput').fill('hello'),
};

// Every control on the screen now, by a name that survives a redraw: its id, or its words and place in the nearest
// element with an id. Tabs and folds are navigation, a disabled control is not one, an address leaves the page.
export const list = (page) => page.evaluate(() => {
  const seen = {}, out = [];
  window.__ctl = {};
  const over = document.querySelector('#searchOverlay');
  for (const e of (over || document.body).querySelectorAll('*')) {
    if (!e.matches('button,select,input,a[href^="#"],[role=button]') && typeof e.onclick !== 'function') continue;
    if (e.closest('.tab,.subtabs,#modalOv') || e.disabled || !e.checkVisibility() || e.getBoundingClientRect().width < 1) continue;
    const kind = e.tagName === 'INPUT' ? e.type : e.tagName === 'SELECT' ? 'select' : 'button';
    if (/^(text|password|number|url|search|file|date|time)$/.test(kind) && !e.onchange) continue;
    if ((kind === 'radio' && e.checked) || (kind === 'select' && e.options.length < 2)) continue;   // nothing else to choose
    if (e.matches('.on,[aria-pressed=true]') || (e.closest('.side') && !document.querySelector('#pane-dash').checkVisibility())) continue;   // chosen already; the side bar is pressed on Home
    const near = e.closest('[id]'), words = (e.tagName === 'SELECT' || e.tagName === 'INPUT' ? '' : e.textContent.trim()) || e.getAttribute('aria-label') || e.name || kind;
    let key = e.id ? '#' + e.id : `${near ? '#' + near.id + ' ' : ''}[${words}]`;
    if (e.type === 'radio') key = `[${e.name}=${e.value}]`;
    seen[key] = (seen[key] || 0) + 1; if (seen[key] > 1) key += '/' + seen[key];
    window.__ctl[key] = e;
    out.push({ key, kind, save: typeof _saveOf === 'function' ? _saveOf(e) || '' : '' });
  }
  return out;
});

const fill = (page) => page.evaluate((typed) => {
  document.querySelectorAll('input:not([type=checkbox]):not([type=radio]):not([type=range]):not([type=file]),textarea').forEach((e) => {
    if (e.value || !e.checkVisibility() || /^(chatInput|skMd)$/.test(e.id) || e.closest('#modalOv,#searchOverlay')) return;
    (window.__typed = window.__typed || new Set()).add(e); e.value = typed[e.id] || (e.type === 'number' ? e.min || '7' : e.type === 'url' ? 'https://example.test/' : 'example');
    e.dispatchEvent(new Event('input', { bubbles: true }));
  });
}, TYPED);

// Presses the control named `key` and returns { writes, reads, dialog, changed }: the requests it caused (method and
// path), whether it asked first (then its OK is pressed too), whether anything on the screen changed.
// `writes`: a request is expected, so a slow machine gets a second to send it. `ready` runs once the fields hold their
// words, just before the press; `told` is what a dialog said after a request was sent.
export async function press(page, key, sent, writes = false, ready = async () => {}) {
  await fill(page);
  await page.evaluate(() => { window.__opened = 0; window.open = () => { window.__opened++; return null; }; });
  const look = () => page.evaluate(() => document.body.innerHTML + [...document.querySelectorAll('input,select,textarea')].map((e) => e.value + e.checked).join('|') + scrollY + (document.activeElement || {}).id);
  if (READY[key]) { await READY[key](page); await page.waitForTimeout(400); await list(page); }
  let picker = 0;
  page.once('filechooser', () => { picker++; });
  await ready();
  const before = await look(), from = sent.length;
  // Found and pressed in one go: an answer of the device can draw a control anew at any moment, and a box that is no
  // longer on the screen sends nothing when it is clicked (E2-FIX651: that was spec 123's one red).
  const act = () => page.evaluate((k) => {
    const e = window.__ctl[k];
    if (!e || !e.isConnected) return false;
    if (e.tagName === 'SELECT') { const o = [...e.options].find((x) => !x.selected && !x.disabled); if (o) { o.selected = true; e.dispatchEvent(new Event('input', { bubbles: true })); e.dispatchEvent(new Event('change', { bubbles: true })); } }
    else if (e.type === 'range' || /^(text|number|password|url|time)$/.test(e.type)) { if (e.type !== 'time') e.value = +e.value === +e.max ? e.min : e.max || '3'; e.dispatchEvent(new Event('input', { bubbles: true })); e.dispatchEvent(new Event('change', { bubbles: true })); }
    else e.click();
    return true;
  }, key);
  for (let i = 0; !(await act()); i++) { if (i > 4) throw new Error(`${key} is not on the screen`); await list(page); }   // drawn again since it was listed
  await page.waitForTimeout(100);
  let dialog = 0; const told = [];
  while (dialog < 4 && await page.locator('#modalOv.show').isVisible()) {
    dialog++;
    if (sent.slice(from).some((r) => !r.startsWith('GET'))) told.push(await page.locator('#modalBody').innerText());
    const input = page.locator('#modalInput');
    if (await input.isVisible()) await input.fill((await page.locator('#modalBody').innerText()).match(/Type ([A-Z ]+) to/)?.[1] || 'example');
    const pick = page.locator('#modalBody .mpick:enabled').first();      // a question with a few answers: the first one that is not so already
    await (await pick.isVisible() ? pick : page.locator('#modalOk')).click({ timeout: 2000 }).catch(() => {});
    await page.waitForTimeout(120);
  }
  for (let i = 0; writes && i < 20 && !sent.slice(from).some((r) => !r.startsWith('GET')); i++) await page.waitForTimeout(50);
  if (writes) await page.waitForTimeout(100);   // a second one would follow at once
  const mine = sent.slice(from), changed = (await look()) !== before || (await page.evaluate(() => window.__opened)) > 0 || picker > 0;
  return { writes: mine.filter((r) => !r.startsWith('GET')), reads: mine.filter((r) => r.startsWith('GET')).length, dialog, changed, told };
}

// Records every request of the page and answers each write with a plain yes, so that nothing outside the page changes.
export async function record(page, answers = {}) {
  const sent = [];
  await page.route('**/api/**', (r) => {
    const q = r.request(), path = new URL(q.url()).pathname;
    sent.push(`${q.method()} ${path}`);
    return q.method() === 'GET' ? r.fallback() : r.fulfill({ json: answers[path] || { ok: true } });
  });
  return sent;
}
