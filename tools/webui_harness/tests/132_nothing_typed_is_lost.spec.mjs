// Lane E2-PAGE2: what a person typed or pressed is not lost, and the page says what became of it. 133_refused presses
// every button against a refusal; this file holds what no single press shows: a button that saves something else, a step
// that goes on without what was typed, a change that waits, a message whose photos are still on their way.
import { test, expect } from './_test.mjs';
import { seedToken, openApp, confirmModal, appsOpen } from './_helpers.mjs';
import { STATE } from '../fixtures.mjs';
import { useState, show, STATES } from './_states.mjs';

test.beforeEach(({ page }) => appsOpen(page));

const BUSY = { status: 503, headers: { 'Retry-After': '1' }, json: { error: 'busy', message: 'Device is busy. Try again.' } };
const HBUSY = { status: 503, json: { error: 'instance busy - try again' } };
const form = (r) => { const q = r.request(), t = q.postData() || ''; return /form-data/.test(q.headers()['content-type'] || '')
  ? Object.fromEntries([...t.matchAll(/name="([^"]+)"\r\n\r\n([\s\S]*?)\r\n--/g)].map((m) => [m[1], m[2]])) : Object.fromEntries(new URLSearchParams(t)); };
const isGet = (r) => r.request().method() === 'GET';
const setup = (page) => page.route('**/api/state', (r) => r.fulfill({ json: { ...STATE, needsOnboarding: true, provVerified: true, sta: true } }));
const near = async (page, a, b) => { const x = await page.locator(a).boundingBox(), y = await page.locator(b).boundingBox(); return Math.abs(y.y - (x.y + x.height)); };

test.beforeEach(async ({ page }) => { await page.addInitScript(() => { try { localStorage.clear(); } catch (e) { /* a frame without storage */ } }); });
async function open(page, state, view) {
  await seedToken(page); await useState(page, state);
  return async () => { await openApp(page); if (view) await show(page, view); };
}

// ---- N3: Save Changes under Models
test('Save Changes saves the key that was typed, one provider after the other, and says so', async ({ page }) => {
  const sent = [], pending = { n: 0 };
  const go = await open(page, 'nokey', 'assistant-llm');
  await page.route('**/api/orch', (r) => { if (isGet(r)) return r.fallback(); sent.push(form(r)); return r.fulfill({ json: { ok: true } }); });
  await page.route('**/api/verify', (r) => { const p = form(r).provider; expect(pending.n, 'one check at a time').toBe(0); pending.n = 1; setTimeout(() => { pending.n = 0; }, 300); sent.push({ verify: p }); return r.fulfill({ json: { ok: true } }); });
  await go();
  await page.locator('#key_openai').fill('sk-proj-' + 'a'.repeat(40));
  await page.locator('#orchsave').click();
  await expect(page.locator('#orchmsg')).toHaveText('Saving the OpenAI key. The result shows beside it.');
  await expect.poll(() => sent.some((s) => (s.oaiKey || '').startsWith('sk-proj-'))).toBe(true);
  expect(sent.some((s) => 'custBase' in s), 'nothing else was changed, so nothing else is sent').toBe(false);
});
test('Save Changes is not on a Virtual Nimbus, where it saves nothing that shows', async ({ page }) => {
  await (await open(page, 'hosted', 'assistant-llm'))();
  await expect(page.locator('#orchsave')).toBeHidden();
});

// ---- N+1: first setup
for (const [step, box, words, what] of [
  ['timezone', '#onb_tzother', 'CET-1CEST,M3.5.0,M10.5.0/3', 'devTz'],
  ['telegram', '#onb_tg', '123456789:AAHexampleexampleexampleexample', 'tgToken'],
  ['directive', '#onb_dir', 'Answer in German.', 'sysPrompt'],
  ['name', '#onb_name', 'Kitchen', 'devName']]) {
  test(`first setup, ${step}: Next takes along what was typed`, async ({ page }) => {
    const sent = []; let answer; const read = new Promise((f) => { answer = f; });   // the answer takes the line away
    await seedToken(page); await setup(page);
    for (const u of ['**/api/config', '**/api/orch', '**/api/verify']) await page.route(u, async (r) => { if (isGet(r)) return r.fallback(); sent.push(form(r)); await read; return r.fulfill({ json: { ok: true } }); });
    await page.goto('/?onboard=' + step);
    const b = page.locator(box);
    await b.fill(words);
    await page.locator('#onbNext').click();
    await expect(b).toBeVisible();   // it stays here until the answer has come
    await expect(page.locator('#onbMsg')).toHaveText('Saving what you typed. Tap Next again when it is saved, or Skip.');
    await expect.poll(() => sent.map((s) => s[what]).filter(Boolean)).toEqual([words]);
    answer();
    if (step === 'telegram') return;   // its check takes until the device has asked Telegram
    await page.waitForTimeout(300);
    await page.locator('#onbNext').click();
    await expect(b).toBeHidden();
    expect(sent.filter((s) => s[what]).length, 'saved once').toBe(1);
  });
}
test('first setup: a refused timezone stays, and Next does not run past it', async ({ page }) => {
  await seedToken(page); await setup(page);
  await page.route('**/api/config', (r) => isGet(r) ? r.fallback() : r.fulfill({ status: 400, json: { error: 'That timezone rule is not one the device can read.' } }));
  await page.goto('/?onboard=timezone');
  await page.locator('#onb_tzother').fill('EST');
  for (let i = 0; i < 2; i++) { await page.locator('#onbNext').click(); await expect(page.locator('#onb_tzother')).toHaveValue('EST'); }
  await expect(page.locator('#onbBody')).toContainText('not one the device can read');
});

// ---- A3, A4 with A+3: routines
const L = STATES.own.api['/api/loops'];
test('a routine: "Created" once it is in the list, and only then the form is empty', async ({ page }) => {
  let list = L, waits = false;
  const go = await open(page, 'own', 'assistant-routines');
  await page.route('**/api/loops', (r) => { if (isGet(r)) return r.fulfill({ json: list, headers: waits ? { 'X-Nimbus-Queued': '1' } : {} }); waits = true; return r.fulfill({ json: { ok: true } }); });
  await go();
  await page.locator('#lpName').fill('Water the plants'); await page.locator('#lpPrompt').fill('Remind me to water the plants.');
  await page.locator('#lpCreate').click();
  await expect(page.locator('#lpMsg')).toHaveText('Applies when the current answer is done.');
  await expect(page.locator('#lpPrompt')).toHaveValue('Remind me to water the plants.');
  await expect(page.locator('#lpCreate')).toBeDisabled();   // a second one would make it twice
  list = [...L, { ...L[0], id: 'lp09', name: 'Water the plants', prompt: 'Remind me to water the plants.' }]; waits = false;
  await expect(page.locator('#lpMsg')).toHaveText('Created', { timeout: 9000 });
  await expect(page.locator('#lpPrompt')).toHaveValue('');
  await expect(page.locator('#lpCreate')).toBeEnabled();
});
test('a routine the device took and did not make: said, and the words stay', async ({ page }) => {
  const go = await open(page, 'own', 'assistant-routines');
  await page.route('**/api/loops', (r) => isGet(r) ? r.fulfill({ json: L }) : r.fulfill({ json: { ok: true } }));
  await go();
  await page.locator('#lpName').fill('Plants'); await page.locator('#lpPrompt').fill('Remind me to water the plants.');
  await page.locator('#lpCreate').click();
  await expect(page.locator('#lpMsg')).toHaveText('The routine was not created. Look at the list above, then try again.');
  await expect(page.locator('#lpPrompt')).toHaveValue('Remind me to water the plants.');
});
test('a weekly routine with no day is not sent', async ({ page }) => {
  const sent = [];
  const go = await open(page, 'own', 'assistant-routines');
  await page.route('**/api/loops', (r) => { if (isGet(r)) return r.fallback(); sent.push(1); return r.fulfill({ json: { ok: true } }); });
  await go();
  await page.locator('#lpName').fill('Review'); await page.locator('#lpPrompt').fill('Review the week.');
  await page.locator('#lpKind').selectOption({ label: await page.locator('#lpKind option', { hasText: /week/i }).first().innerText() });
  for (const c of await page.locator('.lpday').all()) await c.uncheck();
  await page.locator('#lpCreate').click();
  await expect(page.locator('#lpMsg')).toHaveText('Pick at least one day.');
  expect(sent).toEqual([]);
});
for (const [state, answer, text] of [['own', BUSY, 'Try again shortly - device busy'], ['hosted', HBUSY, 'The assistant is busy answering. Try again in a moment.']]) {
  test(`${state}: Pause on a busy ${state === 'own' ? 'device' : 'instance'} says so above the list and in a toast`, async ({ page }) => {
    const go = await open(page, state, 'assistant-routines');
    await page.route('**/api/loops', (r) => isGet(r) ? r.fulfill({ json: L }) : r.fulfill(answer));
    await go();
    await page.locator('#loopList button[data-act=pause]').first().click();
    await expect(page.locator('#loopMsg')).toHaveText(text);
    await expect(page.locator('#toast')).toHaveText(text);
    expect(await near(page, '#loopMsg', '#loopList')).toBeLessThan(24);
    await expect(page.locator('#loopList button[data-act=pause]').first()).toBeEnabled();
  });
}
test('Pause while the assistant answers: the row says that it waits, until it is done', async ({ page }) => {
  let list = L, waits = false;
  const go = await open(page, 'own', 'assistant-routines');
  await page.route('**/api/loops', (r) => { if (isGet(r)) return r.fulfill({ json: list, headers: waits ? { 'X-Nimbus-Queued': '1' } : {} }); waits = true; return r.fulfill({ json: { ok: true } }); });
  await go();
  await page.locator('#loopList button[data-act=pause]').first().click();
  await expect(page.locator('#loopList tr').first().locator('button')).toHaveText(['Waiting']);
  await expect(page.locator('#loopMsg')).toHaveText('Applies when the current answer is done.');
  list = [{ ...L[0], enabled: false, why: 'Paused by you' }, ...L.slice(1)]; waits = false;
  await expect(page.locator('#loopList tr').first().locator('button').first()).toHaveText('Resume', { timeout: 9000 });
  await expect(page.locator('#loopMsg')).toHaveText('');
});

// ---- A2, A+4
test('Safety: "Revoked" only when it is revoked, and the list is read again after every answer', async ({ page }) => {
  let status = 503, reads = 0;
  const go = await open(page, 'own', 'assistant-safety');
  await page.route('**/api/safety', (r) => { reads++; return r.fallback(); });
  await page.route('**/api/safety/allow/revoke', (r) => r.fulfill({ status, json: { ok: status === 200 } }));
  await go();
  const b = page.getByRole('button', { name: 'Revoke' }).first();
  for (const [s, t] of [[503, "Couldn't revoke. Try again."], [404, 'That item was already handled. The list is now up to date.'], [200, 'Revoked']]) {
    status = s; const n = reads; await b.click();
    const ask = page.locator('#modalOv.show #modalOk'); if (await ask.isVisible().catch(() => false)) await ask.click();
    await expect(page.locator('#toast')).toHaveText(t);
    await expect.poll(() => reads).toBeGreaterThan(n);
  }
});
test('a bot token has a Save of its own beside it', async ({ page }) => {
  const sent = [];
  const go = await open(page, 'nokey', 'assistant-connectors');
  await page.route('**/api/orch', (r) => { if (isGet(r)) return r.fallback(); sent.push(form(r)); return r.fulfill(sent.length === 1 ? BUSY : { json: { ok: true } }); });
  await go();
  await page.evaluate(() => { document.getElementById('tgToken').closest('details').open = true; });
  await page.locator('#tgTokSave').click();
  await expect(page.locator('#toast')).toHaveText('Enter a token first.');
  const tok = '123456789:AAHexampleexampleexampleexample';
  await page.locator('#tgToken').fill(tok);
  await page.locator('#tgTokSave').click();
  await expect.poll(() => sent.length).toBe(1);
  await expect(page.locator('#tgToken')).toHaveValue(tok);   // busy: still there
  await page.locator('#tgTokSave').click();
  await expect(page.locator('#tgToken')).toHaveValue('');
  expect(sent).toEqual([{ tgToken: tok }, { tgToken: tok }]);
});

// ---- A9: a choice that was refused shows what is in use
test('the main provider and the voice show what is in use after a refusal', async ({ page }) => {
  const go = await open(page, 'own', 'assistant-llm');
  await page.route('**/api/orch', (r) => isGet(r) ? r.fallback() : r.fulfill(BUSY));
  const v = (name, gender, emotion) => ({ value: `${name}_${emotion}`, label: `${name} ${emotion}`, name, gender, lang: 'UK', emotion });
  await page.route('**/api/voices**', (r) => r.fulfill({ json: [v('gb_jane', 'female', 'neutral'), v('gb_jane', 'female', 'happy'), v('gb_ann', 'female', 'neutral'), v('gb_oliver', 'male', 'neutral')] }));
  await go();
  await page.evaluate(() => document.querySelectorAll('details').forEach((d) => { d.open = true; }));
  await page.locator('#orchHost').selectOption('mistral');
  await expect(page.locator('#orchHost')).toHaveValue('anthropic');
  await show(page, 'assistant-tools');
  const lists = () => page.evaluate(() => ['ttsVoice', 'vGender', 'vPersona', 'vEmotion'].map((i) => document.getElementById(i).value).join('|'));
  await expect.poll(lists).toMatch(/\w/);
  const was = await lists();
  let n = 0;
  for (const id of ['vPersona', 'vEmotion', 'vGender', 'ttsVoice']) {
    const changed = await page.evaluate((i) => { const e = document.getElementById(i), o = [...e.options].find((x) => !x.selected); document.getElementById('toast').textContent = '';
      if (o) { o.selected = true; e.dispatchEvent(new Event('change', { bubbles: true })); } return !!o; }, id);
    if (!changed) continue;
    n++;
    await expect(page.locator('#toast')).toHaveText('Try again shortly - device busy');
    await expect.poll(lists, id).toBe(was);
  }
  expect(n).toBe(3);
});

// ---- A11: a list that could not be read says that it is read again
test('standing rules and connectors that could not be read come back by themselves', async ({ page }) => {
  let broken = true;
  const go = await open(page, 'own', 'assistant-connectors');
  await page.route('**/api/connectors', (r) => isGet(r) && broken ? r.fulfill({ status: 500, body: 'x' }) : r.fallback());
  await go();
  await expect(page.locator('#conncards')).toHaveText("Couldn't load connected apps. Trying again.");
  broken = false;
  await expect(page.locator('#conncards [id^=cc_]').first()).toBeAttached({ timeout: 12000 });
  broken = true;
  await page.route('**/api/prefs', (r) => isGet(r) && broken ? r.abort() : r.fallback());
  await show(page, 'memory');
  await page.evaluate(() => { document.getElementById('prefslist').closest('details').open = true; loadPrefs(); });
  await expect(page.locator('#prefslist')).toHaveText("Couldn't load standing rules. Trying again.");
  broken = false;
  await expect(page.locator('#prefslist')).not.toContainText("Couldn't", { timeout: 12000 });
  await expect(page.locator('#prefslist')).toContainText(STATES.own.api['/api/prefs'].items[0].text);
});

// ---- A+2: the device goes away
for (const [state, who] of [['own', 'the device'], ['hosted', 'this Virtual Nimbus']]) {
  test(`${state}: no answer for a while: one line on every screen says so, until the next answer`, async ({ page }) => {
    let gone = false;
    const go = await open(page, state);
    await page.route('**/api/state', (r) => gone ? r.abort() : r.fallback());
    await page.clock.install({ time: new Date('2026-12-28T14:02:00') });
    await go();
    await page.clock.runFor(4000);
    await expect(page.locator('#away')).toBeHidden();
    gone = true;
    await page.clock.runFor(9000);
    await expect(page.locator('#away')).toBeHidden();   // a short gap is nothing to say
    for (let i = 0; i < 6; i++) { await page.clock.runFor(5000); await page.waitForTimeout(50); }
    await expect(page.locator('#away')).toHaveText(`No answer from ${who}. What you see is from 14:02. Trying again.`);
    const a = await page.locator('#away').boundingBox(), h = await page.locator('#pane-dash').boundingBox();
    expect(h.y, 'it covers nothing').toBeGreaterThanOrEqual(a.y + a.height - 1);
    gone = false;
    for (let i = 0; i < 4; i++) { await page.clock.runFor(4000); await page.waitForTimeout(50); }
    await expect(page.locator('#away')).toBeHidden();
  });
}

// ---- A10: a message that did not go
// The conversation keeps what was answered, as a device does: the page reads it again 0.9 s after every answer, and 0.9 s
// after one that got lost. Without its rows the reply stood there for about 0.35 s only, between two looks of expect.
const chat = async (page, state, answer) => {
  const posts = [], names = [], said = [], old = STATES[state].api['/api/mem/episodic'];
  const row = (id, role, text, tags) => ({ id, session: 'web', channel: 'web', kind: 'message', role, text, tags });
  const go = await open(page, state, 'chat');
  await page.route('**/api/files/upload**', (r) => { const n = new URL(r.request().url()).searchParams.get('name'); names.push(n); return r.fulfill({ json: { ok: true, name: n } }); });
  await page.route('**/api/mem/episodic**', (r) => r.fulfill({ json: { ...old, messages: [...said, ...old.messages] } }));
  await page.route('**/api/chat**', (r) => { if (isGet(r)) { const t = new URL(r.request().url()).searchParams.get('turn');
    if (t) said.unshift(row(t + 'a', 'assistant', 'Reply ' + t, 'turn:' + t), row(t, 'user', posts[t.slice(1) - 1].text, ''));
    return r.fulfill({ json: t ? { reply: 'Reply ' + t, done: true } : { busy: 0, async: 0 } }); }
    posts.push(form(r)); const a = answer(posts.length); return a === null ? r.abort() : r.fulfill(a || { json: { pending: true, turn: 'w' + posts.length } }); });
  await go();
  return { posts, names };
};
const send = async (page, t) => { await page.locator('#chatInput').fill(t); await page.locator('#chatSend').click(); };
for (const [state, busy] of [['own', BUSY], ['hosted', HBUSY]]) for (const [name, answer] of [['busy', busy], ['no connection', null]]) {
  test(`${state}, ${name}: the words are back in the box, and "Send again" sends them once`, async ({ page }) => {
    const { posts } = await chat(page, state, (n) => n === 1 ? answer : undefined);
    await send(page, 'Is the parcel here?');
    await expect(page.locator('#chatInput')).toHaveValue('Is the parcel here?');
    const again = page.locator('#chatLog').getByRole('button', { name: 'Send again' });
    await expect(again).toBeVisible();
    await show(page, 'home'); await show(page, 'chat');          // the conversation is read again meanwhile
    await expect(again).toBeVisible();
    await again.click();
    await expect(page.locator('#chatLog')).toContainText('Reply w2');
    await expect(page.locator('#chatInput')).toHaveValue('');
    await expect(again).toHaveCount(0);
    expect(posts.map((p) => p.text)).toEqual(['Is the parcel here?', 'Is the parcel here?']);
  });
}
// A lost answer (no status at all, or a 502 or 504 on the way): the message may have arrived, so what it brought stays its
// own (REV-650, gap-1). A refused one did not arrive: what it brought goes with the next message.
for (const [state, name, answer, own] of [['own', 'no connection', null, true], ['hosted', '504', { status: 504, body: '' }, true], ['own', 'refused', BUSY, false], ['hosted', 'refused', HBUSY, false]]) {
  for (const [then, text, takes] of [
    ['a different question', 'And what is the weather tomorrow?', !own],
    ['Send with the same words', 'What is on this photo?', true],
    ['Send with more words around them', 'What is on this photo? In one line, please.', true],
    ['Send again', null, true]]) {
    test(`${state}, ${name}, then ${then}: the photo ${takes ? 'goes along' : 'stays with its own message'}`, async ({ page }) => {
      const { posts } = await chat(page, state, (n) => n === 1 ? answer : undefined);
      const log = page.locator('#chatLog');
      await page.locator('#chatFile').setInputFiles({ name: 'plate.png', mimeType: 'image/png', buffer: Buffer.from('89504e470d0a1a0a', 'hex') });
      await expect(log).toContainText('Attached plate.png');
      await send(page, 'What is on this photo?');
      await expect(page.locator('#chatInput')).toHaveValue('What is on this photo?');
      const again = log.getByRole('button', { name: 'Send again' });
      if (text === null) await again.click(); else await send(page, text);
      await expect(log).toContainText('Reply w2');
      expect(posts[0].att).toMatch(/^chat\/att-/);
      expect(posts[1].text).toBe(text || 'What is on this photo?');
      expect(posts[1].att).toBe(takes ? posts[0].att : undefined);
      if (takes) { if (text !== 'And what is the weather tomorrow?') await expect(again).toHaveCount(0); expect(posts.length).toBe(2); return; }
      await again.click();                                       // and it can still be sent, with its photo
      await expect.poll(() => posts[2]).toEqual(posts[0]);
    });
  }
}
test('a photo sent without words whose answer was lost does not go along with the next question', async ({ page }) => {
  const { posts } = await chat(page, 'own', (n) => n === 1 ? null : undefined);
  const log = page.locator('#chatLog');
  await page.locator('#chatFile').setInputFiles({ name: 'plate.png', mimeType: 'image/png', buffer: Buffer.from('89504e470d0a1a0a', 'hex') });
  await expect(log).toContainText('Attached plate.png');
  await page.locator('#chatSend').click();
  const again = log.getByRole('button', { name: 'Send again' });
  await expect(again).toBeVisible();
  await send(page, 'And what is the weather tomorrow?');
  await expect(log).toContainText('Reply w2');
  expect(posts[1].att).toBe(undefined);
  await again.click();
  await expect.poll(() => posts[2]).toEqual(posts[0]);
});
test('a message that did not go keeps its photo, and leaves new words in the box alone', async ({ page }) => {
  let hold; const wait = new Promise((r) => { hold = r; });
  const posts = [];
  const go = await open(page, 'own', 'chat');
  await page.route('**/api/files/upload**', (r) => r.fulfill({ json: { ok: true, name: new URL(r.request().url()).searchParams.get('name') } }));
  await page.route('**/api/chat**', async (r) => { if (isGet(r)) return r.fulfill({ json: { reply: 'Seen.', done: true } });
    posts.push(form(r)); if (posts.length === 1) { await wait; return r.abort(); } return r.fulfill({ json: { pending: true, turn: 'w2' } }); });
  await go();
  await page.locator('#chatFile').setInputFiles({ name: 'a.csv', mimeType: 'text/csv', buffer: Buffer.from('x') });
  await expect(page.locator('#chatLog')).toContainText('Attached a.csv');
  await send(page, 'What is in it?');
  await page.locator('#chatInput').fill('And tomorrow?');
  hold();
  await expect(page.locator('#chatLog').getByRole('button', { name: 'Send again' })).toBeVisible();
  await expect(page.locator('#chatInput')).toHaveValue('And tomorrow?');
  await page.locator('#chatLog').getByRole('button', { name: 'Send again' }).click();
  await expect.poll(() => posts.length).toBe(2);
  expect(posts[1]).toEqual(posts[0]);
  await expect(page.locator('#chatInput')).toHaveValue('And tomorrow?');
});
test('sent again from the box: the words stand once in the conversation', async ({ page }) => {
  const { posts } = await chat(page, 'own', (n) => n === 1 ? BUSY : undefined);
  await send(page, 'Is the parcel here?');
  await expect(page.locator('#chatInput')).toHaveValue('Is the parcel here?');
  await page.locator('#chatSend').click();
  await expect(page.locator('#chatLog')).toContainText('Reply w2');
  await expect(page.locator('#chatLog').getByText('Is the parcel here?', { exact: true })).toHaveCount(1);
  expect(posts.length).toBe(2);
});
test('a message that waits and could not be kept says so until its reply comes', async ({ page }) => {
  let ready = false; const NOTE = 'This message waits, and it could not be saved. If the device restarts now, send it again.';
  const go = await open(page, 'hosted', 'chat');
  await page.route('**/api/chat**', (r) => isGet(r) ? r.fulfill({ json: ready ? { reply: 'Here.', done: true } : { pending: true, busy: 1, async: 0 } }) : r.fulfill({ json: { pending: true, turn: 'w1', note: NOTE } }));
  await go();
  await send(page, 'hello');
  await expect(page.locator('#chatLog')).toContainText(NOTE);
  ready = true;
  await expect(page.locator('#chatLog')).toContainText('Here.');
  await expect(page.locator('#chatLog')).not.toContainText(NOTE);
});

// ---- Ruling 707: files still on their way
const csv = (n) => ({ name: n, mimeType: 'text/csv', buffer: Buffer.from('x') });
const photo = (n) => ({ name: n, mimeType: 'image/png', buffer: Buffer.from('89504e470d0a1a0a', 'hex') });
for (const state of ['own', 'hosted']) {
  test(`${state}: Send while photos are on their way waits for them, then sends by itself`, async ({ page }) => {
    const posts = [], gate = [];
    const go = await open(page, state, 'chat');
    await page.route('**/api/files/upload**', async (r) => { await new Promise((ok) => gate.push(ok)); return r.fulfill({ json: { ok: true, name: new URL(r.request().url()).searchParams.get('name') } }); });
    await page.route('**/api/chat**', (r) => { if (isGet(r)) return r.fulfill({ json: { reply: 'Two plates.', done: true } }); posts.push(form(r)); return r.fulfill({ json: { pending: true, turn: 'w1' } }); });
    await go();
    await page.locator('#chatFile').setInputFiles([photo('one.png'), photo('two.png')]);
    await expect.poll(() => gate.length).toBe(1);
    await send(page, 'What is on these plates?');
    await expect(page.locator('#chatMsg')).toHaveText('Your photos are still uploading. Your message goes when they are done.');
    await expect(page.locator('#chatInput')).toHaveValue('What is on these plates?');
    gate[0](); await expect.poll(() => gate.length).toBe(2);
    expect(posts).toEqual([]);
    gate[1]();
    await expect.poll(() => posts.length).toBe(1);
    expect(posts[0].text).toBe('What is on these plates?');
    expect(posts[0].att.split('\n').length).toBe(2);
    await expect(page.locator('#chatInput')).toHaveValue('');
  });
  test(`${state}: a photo that failed is named, and the message does not go without it`, async ({ page }) => {
    const posts = []; let n = 0;
    const go = await open(page, state, 'chat');
    await page.route('**/api/files/upload**', async (r) => { await new Promise((ok) => setTimeout(ok, 400)); return ++n === 1 ? r.fulfill({ status: 400, json: { error: 'file too large' } }) : r.fulfill({ json: { ok: true, name: 'b.csv' } }); });
    await page.route('**/api/chat**', (r) => { if (isGet(r)) return r.fulfill({ json: { reply: 'ok', done: true } }); posts.push(form(r)); return r.fulfill({ json: { pending: true, turn: 'w1' } }); });
    await go();
    await page.locator('#chatFile').setInputFiles([csv('a.csv'), csv('b.csv')]);
    await send(page, 'Compare them');
    await expect(page.locator('#chatMsg')).toHaveText('Your message was not sent: a.csv could not be attached. Press Send to send it without.');
    await expect(page.locator('#chatUpMsg')).toHaveText(/Couldn't attach a\.csv: file too large\./);   // b.csv came after it and did not write over it
    await expect(page.locator('#chatInput')).toHaveValue('Compare them');
    expect(posts).toEqual([]);
    await page.locator('#chatSend').click();
    await expect.poll(() => posts.map((p) => p.att)).toEqual(['chat/b.csv']);
  });
}
test('words changed while the files were on their way are not sent by themselves', async ({ page }) => {
  let go2; const gate = new Promise((ok) => { go2 = ok; }), posts = [];
  const go = await open(page, 'own', 'chat');
  await page.route('**/api/files/upload**', async (r) => { await gate; return r.fulfill({ json: { ok: true, name: 'a.csv' } }); });
  await page.route('**/api/chat', (r) => { posts.push(1); return r.fulfill({ json: { pending: true, turn: 'w1' } }); });
  await go();
  await page.locator('#chatFile').setInputFiles([csv('a.csv')]);
  await send(page, 'Compare');
  await page.locator('#chatInput').fill('Compare them with last y');
  go2();
  await expect(page.locator('#chatMsg')).toHaveText('Everything is attached. Press Send when your message is ready.');
  expect(posts).toEqual([]);
});
test('own: a busy device is asked again for the same file, and the line says so', async ({ page }) => {
  let n = 0; const times = [];
  const go = await open(page, 'own', 'chat');
  await page.route('**/api/files/upload**', (r) => { times.push(Date.now()); return ++n < 3 ? r.fulfill(BUSY) : r.fulfill({ json: { ok: true, name: 'a.csv' } }); });
  await go();
  await page.locator('#chatFile').setInputFiles(csv('a.csv'));
  await expect(page.locator('#chatUpMsg')).toHaveText('The device is busy. a.csv is sent again in a moment.');
  await expect(page.locator('#chatLog')).toContainText('Attached a.csv', { timeout: 9000 });
  expect(n).toBe(3);
  expect(times[1] - times[0]).toBeGreaterThan(900);
});
test('own: busy four times: it gives up in the page\'s words, never "busy" alone', async ({ page }) => {
  let n = 0;
  const go = await open(page, 'own', 'chat');
  await page.route('**/api/files/upload**', (r) => { n++; return r.fulfill(BUSY); });
  await go();
  await page.locator('#chatFile').setInputFiles(csv('a.csv'));
  await expect(page.locator('#chatUpMsg')).toHaveText(/^Couldn't attach a\.csv: .*busy.*[Tt]ry again/, { timeout: 15000 });
  expect(n).toBe(4);
});

// A Virtual Nimbus takes no file while it answers (REV-650, person-8): the page asks its state until the answer is done
// and sends the file then, once, not over and over.
const answering = async (page, view, taken) => {
  const now = { answering: true, uploads: 0, posts: [] };
  const go = await open(page, 'hosted', view);
  await page.route('**/api/state', async (r) => r.fulfill({ json: { ...STATES.hosted.api['/api/state'], turnInFlight: now.answering } }));
  await page.route('**/api/files/upload**', (r) => { now.uploads++; return taken(now) ? r.fulfill({ json: { ok: true, name: 'a.csv' } }) : r.fulfill(HBUSY); });
  await page.route('**/api/chat**', (r) => { if (isGet(r)) return r.fulfill({ json: { reply: 'It is 12.', done: true, busy: 0, async: 0 } }); now.posts.push(form(r)); return r.fulfill({ json: { pending: true, turn: 'w1' } }); });
  await go();
  return now;
};
const WAITS = 'The assistant is still answering. a.csv goes up when it is done.';
test('hosted: a file attached during an answer goes up when the answer is done, and the held message after it', async ({ page }) => {
  const now = await answering(page, 'chat', (s) => !s.answering);
  expect(await page.evaluate(() => [uploadFile.ask, uploadFile.wait])).toEqual([3000, 120000]);
  await page.locator('#chatFile').setInputFiles(csv('a.csv'));
  await expect(page.locator('#chatUpMsg')).toHaveText(WAITS);
  await send(page, 'Add it up');
  await page.waitForTimeout(8000);                    // longer than the 6 s after which it was given up
  await expect(page.locator('#chatUpMsg')).toHaveText(WAITS);
  expect(now.uploads, 'the file is not sent again meanwhile').toBe(1);
  expect(now.posts).toEqual([]);
  now.answering = false;
  await expect.poll(() => now.posts, { timeout: 8000 }).toEqual([{ text: 'Add it up', att: 'chat/a.csv' }]);
  await expect(page.locator('#chatUpMsg')).toHaveText('Attached a.csv.');
  expect(now.uploads).toBe(2);
});
test('hosted: refused once more after the answer: it waits on, and goes up', async ({ page }) => {
  const now = await answering(page, 'chat', (s) => s.uploads === 4);
  await page.evaluate(() => { uploadFile.ask = 300; });
  now.answering = false;
  await page.locator('#chatFile').setInputFiles(csv('a.csv'));
  await expect(page.locator('#chatUpMsg')).toHaveText(WAITS);
  await expect(page.locator('#chatUpMsg')).toHaveText('Attached a.csv.', { timeout: 9000 });
  expect(now.uploads).toBe(4);
});
for (const [place, view, word] of [['Chat', 'chat', 'Attach'], ['Files', 'memory', 'Upload']]) {
  test(`hosted, ${place}: an answer that takes longer than two minutes: the line says what to do`, async ({ page }) => {
    const now = await answering(page, view, () => false);
    await page.evaluate(() => { uploadFile.ask = 300; uploadFile.wait = 1500; });
    await page.locator(place === 'Chat' ? '#chatFile' : '#upFile').setInputFiles(csv('a.csv'));
    if (place === 'Files') await page.locator('#upBtn').click();
    const line = page.locator(place === 'Chat' ? '#chatUpMsg' : '#upMsg');
    await expect(line).toHaveText(WAITS);
    await expect(line).toHaveText(`The assistant is still answering. ${word} a.csv again when it is done.`, { timeout: 9000 });
    expect(now.uploads).toBe(1);
  });
}
test('hosted: refused for two minutes although nothing is being answered: the server\'s own words', async ({ page }) => {
  const now = await answering(page, 'chat', () => false);
  now.answering = false;
  await page.evaluate(() => { uploadFile.ask = 300; uploadFile.wait = 1500; });
  await page.locator('#chatFile').setInputFiles(csv('a.csv'));
  await expect(page.locator('#chatUpMsg')).toHaveText("Couldn't attach a.csv: instance busy - try again.", { timeout: 9000 });
});
test('ten photos of one message fit into what one message can carry', async ({ page }) => {
  const sizes = [];
  const go = await open(page, 'own', 'chat');
  await page.route('**/api/files/upload**', (r) => { sizes.push((r.request().postDataBuffer() || '').length); return r.fulfill({ json: { ok: true, name: new URL(r.request().url()).searchParams.get('name') } }); });
  await go();
  await page.evaluate(async () => {   // ten pictures a phone could have taken: noise, so that they stay large
    const d = new DataTransfer();
    for (let i = 0; i < 10; i++) {
      const c = document.createElement('canvas'); c.width = 1400; c.height = 1050; const x = c.getContext('2d'), im = x.createImageData(1400, 1050);
      for (let k = 0; k < im.data.length; k++) im.data[k] = k % 4 === 3 ? 255 : (k * 2654435761 + i * 97) >>> (k % 13) & 255;
      x.putImageData(im, 0, 0);
      d.items.add(new File([await new Promise((ok) => c.toBlob(ok, 'image/jpeg', 0.9))], `p${i}.jpg`, { type: 'image/jpeg' }));
    }
    const f = document.getElementById('chatFile'); f.files = d.files; f.dispatchEvent(new Event('change', { bubbles: true }));
  });
  await expect.poll(() => sizes.length, { timeout: 60000 }).toBe(10);
  expect(Math.max(...sizes), 'each').toBeLessThanOrEqual(201 * 1024);
  expect(sizes.reduce((a, b) => a + b, 0), 'together').toBeLessThanOrEqual(2010 * 1024);
});
test('Telegram: a person who could not be added is still in the boxes', async ({ page }) => {
  let ok = false;
  const go = await open(page, 'own', 'assistant-connectors');
  await page.route('**/api/telegram/add', (r) => ok ? r.fulfill({ json: { ok: true } }) : r.fulfill(BUSY));
  await go();
  await page.evaluate(() => { document.getElementById('tgAddId').closest('details').open = true; });
  await page.locator('#tgAddId').fill('4242'); await page.locator('#tgAddName').fill('Kim');
  await page.locator('#tgAddBtn').click();
  await expect(page.locator('#toast')).toHaveText('Try again shortly - device busy');
  await expect(page.locator('#tgAddId')).toHaveValue('4242'); await expect(page.locator('#tgAddName')).toHaveValue('Kim');
  ok = true; await page.locator('#tgAddBtn').click();
  await expect(page.locator('#tgAddId')).toHaveValue('');
});

test('a refusal that brings a sentence shows it, whatever its number', async ({ page }) => {
  await seedToken(page); await useState(page, 'own');
  await page.route('**/api/connectors/share', (r) => r.fulfill({ status: 409, json: { error: 'no_key', message: 'Add your Mistral key first.' } }));
  await openApp(page); await show(page, 'assistant-connectors');
  const was = await page.locator('#connShareBox').isChecked();
  await page.locator('#connShareBox').click();
  await expect(page.locator('#toast')).toHaveText('Add your Mistral key first.');
  await expect(page.locator('#connShareBox')).toBeChecked({ checked: was });
});

// A lost answer is not a refusal: the message may be there, and sent again it is answered and paid for twice. Which of
// the two it was is told by the status alone, also when the body of the answer is a sentence.
const LOST = "No answer came, so your message may have arrived. Look at the chat before you send it again.";
for (const [what, answer, text] of [
  ['no connection', null, LOST + ' (ref W08)'],
  ['502 from the way there', { status: 502, contentType: 'text/html', body: '<h1>Bad gateway</h1>' }, LOST + ' (ref W08-502)'],
  ['504 with a sentence', { status: 504, json: { error: 'upstream timed out' } }, LOST + ' (ref W08-504)'],
  ['an answer that breaks off', { status: 200, contentType: 'application/json', body: '{"pend' }, LOST + ' (ref W08)'],
  ['busy', HBUSY, 'instance busy - try again'],
  ['a code and a sentence', { status: 403, json: { error: 'paused', message: 'Your plan is paused. Renew it under Billing.' } }, 'Your plan is paused. Renew it under Billing.'],
  ['a refusal without a word', { status: 500, body: '' }, "Couldn't send your message. Check your connection and try again. (ref W02-500)"],
]) test(`hosted, ${what}: the bubble says what is known about the message`, async ({ page }) => {
  let read = 0;
  page.on('request', (r) => { if (r.url().includes('/api/mem/episodic')) read++; });
  await chat(page, 'hosted', () => answer);
  await expect.poll(() => read).toBeGreaterThan(0); const before = read;
  await send(page, 'Is the parcel here?');
  await expect(page.locator('#chatLog')).toContainText(text);
  if (text.startsWith(LOST)) await expect.poll(() => read).toBeGreaterThan(before);   // the chat to look at is read again
  else await expect(page.locator('#chatLog')).not.toContainText('may have arrived');
  await expect(page.locator('#chatLog')).toContainText(text);
  await expect(page.locator('#chatInput')).toHaveValue(what === 'an answer that breaks off' ? '' : 'Is the parcel here?');
});

test('an upload that goes on does not pull the page back under the finger', async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 });
  await page.addInitScript(() => { const X = window.XMLHttpRequest; window.XMLHttpRequest = function () { const x = new X(); x.send = () => { window.__up = x; }; return x; }; });
  await (await open(page, 'hosted', 'memory'))();
  await page.locator('#upFile').setInputFiles({ name: 'a.csv', mimeType: 'text/csv', buffer: Buffer.from('x') });
  await page.locator('#upBtn').evaluate((b) => window.scrollBy(0, b.getBoundingClientRect().bottom - (innerHeight - 100)));
  await page.locator('#upBtn').evaluate((b) => b.click());
  const step = (n) => page.evaluate((n) => { window.__up.upload.onprogress({ lengthComputable: true, loaded: n, total: 100 }); return window.scrollY; }, n);
  await expect.poll(() => page.evaluate(() => !!window.__up)).toBe(true);
  await step(10);
  await expect(page.locator('#upMsg')).toContainText('10%');
  const at = await page.evaluate(() => { const m = document.getElementById('upMsg'); window.scrollBy(0, m.getBoundingClientRect().bottom - (innerHeight - 20)); return [scrollY, innerHeight - m.getBoundingClientRect().bottom]; });
  expect(at[1]).toBeLessThan(90); expect(at[1]).toBeGreaterThan(0);   // the line stands behind the bar now, where the finger put it
  for (const n of [20, 30, 40]) expect(await step(n)).toBe(at[0]);
  await expect(page.locator('#upMsg')).toContainText('40%');
});

// What an attachment is refused with: from beside the instance a sentence as the error, from the service a code and a
// message. After a 503 the file goes up when no answer is running; the others are said once.
for (const [what, status, json, words] of [
  ['413, a sentence', 413, { error: 'The file is larger than 2 MB.' }, 'The file is larger than 2 MB.'],
  ['413, a code and a message', 413, { error: 'too_large', message: 'The file is larger than 2 MB.' }, 'The file is larger than 2 MB.'],
  ['400, a sentence', 400, { error: 'The upload arrived broken. Send the file again.' }, 'The upload arrived broken. Send the file again.'],
  ['408, a code and a message', 408, { error: 'upload_timeout', message: 'The upload took too long. Send the file again.' }, 'The upload took too long. Send the file again.'],
  ['503, a sentence', 503, { error: 'Two large files are already on their way.' }, null],
  ['503, a code and a message', 503, { error: 'busy', message: 'Two large files are already on their way.' }, null],
]) test(`hosted: an attachment refused with ${what}`, async ({ page }) => {
  const go = await open(page, 'hosted', 'chat'); let n = 0;
  await page.route('**/api/files/upload**', (r) => ++n === 1 ? r.fulfill({ status, json, headers: status === 503 ? { 'Retry-After': '1' } : {} }) : r.fulfill({ json: { ok: true, name: 'a.csv' } }));
  await go();
  await page.locator('#chatFile').setInputFiles({ name: 'a.csv', mimeType: 'text/csv', buffer: Buffer.from('x') });
  if (words) { await expect(page.locator('#chatUpMsg')).toHaveText(`Couldn't attach a.csv: ${words}`); expect(n).toBe(1); return; }
  await expect(page.locator('#chatUpMsg')).toHaveText(WAITS);
  await expect(page.locator('#chatLog')).toContainText('Attached a.csv', { timeout: 9000 });
  expect(n).toBe(2);
});
