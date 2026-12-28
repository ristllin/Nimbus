// Lane E2-WIZ650: the first setup's Next presses a step's own Save when something is typed there (E2-PAGE2). Here, for
// every step with a box to type in, what the page sends and says when that save worked, was refused, is still running or
// got no answer: nothing is sent twice, nothing typed is lost, and "Saving" stands there only while something is saved.
// Below: words that were not true for the board, the card or the person they are shown to.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { STATE, ORCH } from '../fixtures.mjs';
import { useState, show, STATES } from './_states.mjs';

const SAVING = 'Saving what you typed. Tap Next again when it is saved', RUNS = 'The last save is still running. Tap Next again when it is done';
const REFUSED = 'Use letters, digits, spaces, - or _ (up to 24).', FULL = "Couldn't save: device storage is full.";
const KEY = 'cumulo_' + 'sk_' + 'a'.repeat(40), TOKEN = '123456789:' + 'AAHexample'.repeat(4);
// box and save: what a person types into and presses; own: the step's line; to: where it is sent; skip: has a Skip.
const STEPS = {
  wifi: { box: '#onb_pass', save: '#onb_wifisave', own: '#onb_wifimsg', to: '/savewifi', words: 'correct horse battery', done: /Connected: / },
  provider: { box: '#onb_key', save: '#onb_provsave', own: '#onb_provmsg', to: '/api/orch', words: KEY, done: /Verified/ },
  timezone: { box: '#onb_tzother', save: '#onb_tzsave', own: '#onb_tzmsg', to: '/api/config', words: 'CET-1CEST,M3.5.0,M10.5.0/3', done: /^Saved/, skip: 1 },
  telegram: { box: '#onb_tg', save: '#onb_tgsave', own: '#onb_tgmsg', to: '/api/orch', words: TOKEN, done: /Verified/, skip: 1 },
  directive: { box: '#onb_dir', save: '#onb_dirsave', own: '#onb_dirmsg', to: '/api/orch', words: 'Answer in German.', done: /^Saved/, skip: 1 },
  name: { box: '#onb_name', save: '#onb_namesave', own: '#onb_namemsg', to: '/api/config', words: 'Kitchen', done: /^Saved/, skip: 1 },
};
const EACH = Object.entries(STEPS);

// A device in its first setup. Its answers are read at each request, so that a test can change them on the way.
// answer: what a save gets ('ok', 'refused', 'none'); hold: no save is answered before go(). verify and why: the verdict
// on a key; checking: there is none yet, and with 'ended' the check is over without one.
async function device(page, step, over = {}) {
  const s = STEPS[step], d = { answer: 'ok', hold: false, sent: [], handoffs: 0, verify: 1, why: '', checking: false, joins: true, reads: true, waiting: [],
    state: { ...STATE, needsOnboarding: true, provVerified: step !== 'provider', sta: step !== 'wifi', scrModel: 'eink', hasRing: true, ...over } };
  d.go = () => { d.hold = false; d.waiting.splice(0).forEach((f) => f()); };
  await page.addInitScript(() => { try { localStorage.clear(); } catch (e) { /* a frame without storage */ } });
  await seedToken(page);
  await page.route('**/api/state', (r) => (d.reads ? r.fulfill({ json: d.state }) : r.abort()));
  await page.route('**/api/verify', (r) => r.fulfill({ json: { ok: true } }));
  await page.route('**/api/wifi/handoff', (r) => { d.handoffs++; return d.handoffHeld ? undefined : r.fulfill({ json: { ok: true, dropInMs: 4000 } }); });
  await page.route('http://192.0.2.10/**', (r) => r.abort());
  const save = async (r) => {
    const vts = d.checking ? 0 : 7;
    if (r.request().method() === 'GET') return !d.reads ? r.abort() : r.fulfill({ json: { ...ORCH, verifyPending: d.checking === true, directive: '', directiveDefault: 'Be brief.', directiveMax: 60,
      tgVerify: d.verify, tgVts: vts, tgBot: 'nimbus_bot', tgVfyReason: d.why, providers: { ...ORCH.providers, cumulo: { hasKey: true, verify: d.verify, vts, vfyReason: d.why } } } });
    d.sent.push(Object.fromEntries(new URLSearchParams(r.request().postData() || '')));
    if (d.hold) await new Promise((f) => d.waiting.push(f));
    if (d.answer === 'none') return r.abort();
    if (d.answer === 'refused') return r.fulfill(step === 'wifi' ? { status: 507, json: { error: 'storage_full', message: FULL } } : { status: 400, json: { error: REFUSED } });
    if (step === 'wifi' && d.joins) Object.assign(d.state, { sta: true, staIp: over.staIp || '192.0.2.10' });
    return r.fulfill({ json: { ok: true } });
  };
  for (const u of ['**/savewifi', '**/api/config', '**/api/orch']) await page.route(u, save);
  await page.goto('/?onboard=' + step);
  await expect(page.locator(s.box)).toBeVisible();
  if (step === 'directive') await expect(page.locator(s.box)).toHaveValue('Be brief.');
  if (step === 'wifi') await page.locator('#onb_ssid').fill('Home Example');
  return d;
}
const next = (page) => page.locator('#onbNext').click();
const bottom = (page) => page.locator('#onbMsg');

for (const [step, s] of EACH) {
  test(`first setup, ${step}: a save that worked is not sent again by Next, which goes on`, async ({ page }) => {
    const d = await device(page, step);
    await page.locator(s.box).fill(s.words);
    await page.locator(s.save).click();
    await expect(page.locator(s.own)).toHaveText(s.done);
    await next(page);
    await page.waitForTimeout(300);
    expect(d.sent.length, 'saved once').toBe(1);
    await expect(page.locator(s.box)).toBeHidden();
  });
  test(`first setup, ${step}: Next saves what was typed, and the next tap goes on`, async ({ page }) => {
    const d = await device(page, step);
    d.hold = true;                    // until the line has been read: the answer takes it away
    await page.locator(s.box).fill(s.words);
    await next(page);
    await expect(bottom(page)).toHaveText(SAVING + (s.skip ? ', or Skip.' : '.'));
    await expect.poll(() => d.sent.length).toBe(1);
    d.go();
    await expect(page.locator(s.own)).toHaveText(s.done);
    await expect(bottom(page), 'nothing is being saved any more').toHaveText('');
    await expect(page.locator(s.box)).toBeVisible();
    await next(page);
    await expect(page.locator(s.box)).toBeHidden();
    expect(d.sent.length, 'saved once').toBe(1);
  });
  for (const [answer, name] of [['refused', 'was refused'], ['none', 'got no answer']]) {
    test(`first setup, ${step}: a save that ${name} is not called "Saving", and the words stay`, async ({ page }) => {
      const d = await device(page, step);
      d.answer = answer;
      await page.locator(s.box).fill(s.words);
      await next(page);
      await expect.poll(() => d.sent.length).toBe(1);
      await expect(page.locator(s.own)).toHaveText(answer === 'none' ? /\S/ : step === 'wifi' ? FULL : REFUSED);
      await expect(page.locator(s.own)).not.toHaveText(/Saving/);
      await expect(bottom(page)).not.toContainText('Saving');
      await expect(page.locator(s.box)).toHaveValue(s.words);
      if (!s.skip) return;            // no Skip there: the next tap goes on, or says what is missing
      await next(page);
      await expect.poll(() => d.sent.length, 'tried again').toBe(2);
      await expect(page.locator(s.box)).toHaveValue(s.words);
      await expect(bottom(page)).not.toContainText('Saving');
    });
  }
  test(`first setup, ${step}: while a save runs Next waits for it and sends nothing more`, async ({ page }) => {
    const d = await device(page, step);
    d.hold = true;
    await page.locator(s.box).fill(s.words);
    await next(page);
    await expect.poll(() => d.sent.length).toBe(1);
    await expect(bottom(page)).toHaveText(SAVING + (s.skip ? ', or Skip.' : '.'));
    await next(page); await next(page);
    await page.waitForTimeout(200);
    await expect(page.locator(s.box)).toHaveValue(s.words);
    expect(d.sent.length, 'one save is on its way, not more').toBe(1);
    d.go();
    await expect(page.locator(s.own)).toHaveText(s.done);
    await expect(bottom(page), 'neither "Saving" nor what was missing before it was saved').toHaveText('');
    await next(page);
    await expect(page.locator(s.box)).toBeHidden();
    expect(d.sent.length, 'saved once').toBe(1);
  });
}

for (const [step, words, says] of [
  ['provider', TOKEN, 'That is a Telegram bot token.'], ['timezone', 'Mars/Olympus', 'Mars/Olympus is a zone name'],
  ['telegram', KEY, 'That is a Cumulo Nimbus key.'], ['directive', 'Be brief. '.repeat(9), 'Too long'], ['wifi', 'correct horse battery', 'Enter a network name.']]) {
  test(`first setup, ${step}: what the page itself does not take is not called "Saving"`, async ({ page }) => {
    const d = await device(page, step);
    if (step === 'wifi') await page.locator('#onb_ssid').fill('');
    await page.locator(STEPS[step].box).fill(words);
    await next(page);
    await expect(page.locator(STEPS[step].own)).toContainText(says);
    await expect(bottom(page)).not.toContainText('Saving');
    expect(d.sent.length).toBe(0);
  });
}
for (const step of ['provider', 'telegram']) test(`first setup, ${step}: a key that its provider rejects is not called "Saving"`, async ({ page }) => {
  const d = await device(page, step); d.verify = 0;
  await page.locator(STEPS[step].box).fill(STEPS[step].words);
  await next(page);
  await expect(page.locator(STEPS[step].own)).toContainText('rejected this');
  await expect(bottom(page)).not.toContainText('Saving');
});
// The token is stored before it is checked: whatever becomes of the check, Next does not store and check it once more.
for (const [name, how, says] of [['cannot reach Telegram', { why: 'connectfail' }, "Couldn't reach Telegram."], ['finds the device busy', { why: 'tlsbusy' }, 'The device was busy.'],
  ['gets an unexpected answer', { why: 'http_500' }, 'gave an unexpected answer'], ['is put off', { why: 'low-memory' }, 'the check of your access key waits'],
  ['is refused by Telegram', { verify: 0 }, 'Telegram rejected this token'], ['still runs after a minute', { checking: true }, 'The check is still running.'],
  ['ends without a verdict', { checking: 'ended' }, 'The check did not finish.'], ['loses the device', { reads: false }, 'Lost contact with the device.']]) {
  test(`first setup, telegram: the token is saved and its check ${name}: the next tap goes on`, async ({ page }) => {
    await page.clock.install();
    const d = Object.assign(await device(page, 'telegram'), { checking: true });
    const stored = page.waitForResponse((r) => r.url().endsWith('/api/orch') && r.request().method() === 'POST');
    await page.locator('#onb_tg').fill(TOKEN);
    await next(page); await stored;
    await next(page);
    await expect(page.locator('#onb_tgmsg')).toHaveText(/verifying/);
    await expect(bottom(page), 'it waits for the check').toHaveText(RUNS + ', or Skip.');
    Object.assign(d, { checking: false, verify: -1 }, how);
    for (let i = 0; i < 70 && !(await page.locator('#onb_tgmsg').innerText()).includes(says); i++) { await page.clock.runFor(2000); await page.waitForTimeout(20); }
    await expect(page.locator('#onb_tgmsg')).toContainText(says);
    await expect(bottom(page)).toHaveText('');
    await expect(page.locator('#onb_tg')).toHaveValue(TOKEN);
    await next(page);
    await expect(page.locator('#onb_tg')).toBeHidden();
    expect(d.sent.length, 'saved once').toBe(1);
  });
}
test('first setup, provider: a check that was put off and lands later takes "Add and verify a provider key" away', async ({ page }) => {
  const d = Object.assign(await device(page, 'provider'), { verify: -1, why: 'low-memory' });
  await page.locator('#onb_key').fill(KEY);
  await next(page);
  await expect(page.locator('#onb_provmsg')).toContainText('the check of your access key waits');
  await expect(bottom(page)).toHaveText('');
  await next(page);
  await expect(bottom(page)).toHaveText('Add and verify a provider key to continue.');
  Object.assign(d, { verify: 1, why: '' });
  await expect(page.locator('#onb_provmsg')).toHaveText('Verified ✓', { timeout: 9000 });
  await expect(bottom(page)).toHaveText('');
  await next(page);
  await expect(page.locator('#onb_key')).toBeHidden();
  expect(d.sent.length, 'saved once').toBe(1);
});
for (const when of ['after the save', 'while it is saved']) test(`first setup, directive: "Revert to default" ${when}: nothing says "Saving" when nothing is saved`, async ({ page }) => {
  const d = await device(page, 'directive');
  d.hold = when !== 'after the save';
  await page.locator('#onb_dir').fill('Answer in German.');
  await next(page);
  await expect.poll(() => d.sent.length).toBe(1);
  if (!d.hold) await expect(page.locator('#onb_dirmsg')).toHaveText('Saved ✓');
  await page.locator('#onb_dirreset').click();
  await expect(page.locator('#onb_dirmsg')).toContainText('Reverted to default');
  if (d.hold) { d.go(); await expect(page.locator('#onb_dirsave')).toBeEnabled(); }
  await expect(bottom(page)).toHaveText('');
  await expect(page.locator('#onb_dir')).toHaveValue('Be brief.');
  await next(page);
  await expect(page.locator('#onb_dir')).toBeHidden();
  expect(d.sent.length).toBe(1);
});
for (const [name, how, says] of [['the network does not take it', { joins: false }, 'Not connected after 30 s'], ['the device is gone', { joins: false, reads: false }, 'Device unreachable']]) {
  test(`first setup, wifi: ${name}: the last line does not say "Saving"`, async ({ page }) => {
    await page.clock.install();
    const d = Object.assign(await device(page, 'wifi'), how);
    await page.locator('#onb_pass').fill('wrong password');
    await next(page);
    await expect(page.locator('#onb_wifimsg')).toContainText('Joining');
    await expect(bottom(page)).toHaveText(SAVING + '.');
    for (let i = 0; i < 14; i++) { await page.clock.runFor(2500); await page.waitForTimeout(30); }
    await expect(page.locator('#onb_wifimsg')).toContainText(says);
    await expect(bottom(page)).not.toContainText('Saving');
    expect(d.sent.length).toBe(1);
  });
}
for (const step of ['wifi', 'timezone', 'directive', 'name']) test(`first setup, ${step}: words changed while the save runs are saved by Next too`, async ({ page }) => {
  const s = STEPS[step], d = await device(page, step), other = step === 'timezone' ? 'EST5EDT,M3.2.0,M11.1.0' : 'Something else';
  d.hold = true;
  await page.locator(s.box).fill(s.words);
  await page.locator(s.save).click();
  await expect.poll(() => d.sent.length).toBe(1);
  await page.locator(s.box).fill(other);
  d.go();
  await expect(page.locator(s.own)).toHaveText(s.done);
  await next(page);
  await expect.poll(() => d.sent.length).toBe(2);
  expect(Object.values(d.sent[1])).toContain(other);
});
// The same with a Next that comes too early, on every step: it sends nothing and promises nothing, and the tap after the
// first save is over saves the second words (E2-FIX651: the steps with no Skip forgot them and went on).
const SECOND = { wifi: 'another password', provider: 'cumulo_' + 'sk_' + 'b'.repeat(40), timezone: 'EST5EDT,M3.2.0,M11.1.0', telegram: '123456789:' + 'BBHexample'.repeat(4), directive: 'Answer in French.', name: 'Office' };
for (const [step, s] of EACH) for (const by of ['its own button', 'Next']) {
  test(`first setup, ${step}: a second text typed while the first, sent by ${by}, is saved: an early Next waits, and the one after it saves the second`, async ({ page }) => {
    const d = await device(page, step), saves = () => d.sent.map((x) => Object.values(x).at(-1));
    d.hold = true;
    await page.locator(s.box).fill(s.words);
    await page.locator(by === 'Next' ? '#onbNext' : s.save).click();
    await expect.poll(() => d.sent.length).toBe(1);
    await page.locator(s.box).fill(SECOND[step]);
    await next(page);
    await expect.soft(bottom(page), 'the second is not being saved').toHaveText(RUNS + (s.skip ? ', or Skip.' : '.'));
    d.go();
    await expect(page.locator(s.own)).toHaveText(s.done);
    await expect(bottom(page)).toHaveText('');
    expect(saves()).toEqual([s.words]);
    await next(page);
    await expect.poll(saves).toEqual([s.words, SECOND[step]]);
    await expect(page.locator(s.save)).toBeEnabled({ timeout: 9000 });
    await next(page);
    await expect(page.locator(s.box)).toBeHidden();
    expect(d.sent.length, 'each saved once').toBe(2);
  });
}
for (const early of [false, true]) test(`first setup, provider: a key the provider rejected is not sent again by Next${early ? ', also after an early Next' : ''}`, async ({ page }) => {
  const d = Object.assign(await device(page, 'provider'), { verify: 0, checking: true });
  await page.locator('#onb_key').fill(KEY);
  await page.locator('#onb_provsave').click();
  await expect(page.locator('#onb_provmsg')).toHaveText('Verifying…');
  if (early) await next(page);
  d.checking = false;
  await expect(page.locator('#onb_provmsg')).toContainText('rejected', { timeout: 9000 });
  await next(page);
  await expect(bottom(page)).toHaveText('Add and verify a provider key to continue.');
  await expect(page.locator('#onb_key')).toHaveValue(KEY);
  expect(d.sent.length, 'saved once').toBe(1);
});
for (const when of ['after the join', 'while it joins']) test(`first setup, wifi: another network with the same password, named ${when}, is not passed over by Next`, async ({ page }) => {
  const d = await device(page, 'wifi');
  await page.locator('#onb_pass').fill('correct horse battery');
  await page.locator('#onb_wifisave').click();
  if (when === 'while it joins') await page.locator('#onb_ssid').fill('Home Example Upstairs');
  await expect(page.locator('#onb_wifimsg')).toContainText('Connected: ');
  if (when === 'after the join') await page.locator('#onb_ssid').fill('Home Example Upstairs');
  await next(page);
  await expect.poll(() => d.sent.map((x) => x.ssid)).toEqual(['Home Example', 'Home Example Upstairs']);
});
test('first setup, wifi: a network picked from the list after a join is not passed over by Next', async ({ page }) => {
  const d = await device(page, 'wifi');
  await page.route('**/scan', (r) => r.fulfill({ json: { scanning: false, networks: [{ ssid: 'Home Example Upstairs', rssi: -50, enc: true }] } }));
  await page.locator('#onb_pass').fill('correct horse battery');
  await page.locator('#onb_wifisave').click();
  await expect(page.locator('#onb_wifimsg')).toContainText('Connected: ');
  await page.locator('#onb_scan').click();
  await page.locator('#onb_nets .net').click();
  await next(page);
  await expect.poll(() => d.sent.map((x) => x.ssid)).toEqual(['Home Example', 'Home Example Upstairs']);
});
// The last line offers Skip while a save runs: its answer comes when another step is on the screen.
for (const [step, then] of [['timezone', ''], ['telegram', 'directive'], ['directive', 'name'], ['name', '']]) {
  test(`first setup, ${step}: Skip while the save runs: the late answer takes nothing from the step after it`, async ({ page }) => {
    const d = await device(page, step), s = STEPS[step];
    d.hold = true;
    await page.locator(s.box).fill(s.words);
    await next(page);
    await expect.poll(() => d.sent.length).toBe(1);
    await page.locator('#onbSkip').click();
    await expect(page.locator(s.box)).toBeHidden();
    if (step === 'telegram') await page.locator('#onbSkip').click();   // the voice step has nothing to type in
    if (then) { await expect(page.locator(STEPS[then].box)).toBeVisible(); if (then === 'directive') await expect(page.locator('#onb_dir')).toHaveValue('Be brief.'); await page.locator(STEPS[then].box).fill('Mine'); }
    const answered = page.waitForResponse((r) => r.url().endsWith(s.to) && r.request().method() === 'POST');
    d.go(); await answered;
    await page.waitForTimeout(step === 'telegram' ? 1200 : 300);
    if (!then) return;                // _test.mjs: no mistake in the page's script
    await next(page);
    await expect.poll(() => d.sent.length, 'what was typed on the next step is saved').toBe(2);
    await expect(page.locator(STEPS[then].box)).toHaveValue('Mine');
  });
}

for (const [verdict, verify] of [['good', 1], ['bad', 0]]) for (const saved of [false, true]) {
  test(`first setup, telegram: a ${verdict} verdict after Skip leaves the next step alone, whose save ${saved ? 'has worked' : 'still runs'}`, async ({ page }) => {
    const d = Object.assign(await device(page, 'telegram'), { verify, checking: true });
    await page.locator('#onb_tg').fill(TOKEN);
    await next(page);
    await expect.poll(() => d.sent.length).toBe(1);
    await page.locator('#onbSkip').click();
    await page.locator('#onbSkip').click();                  // the voice step has nothing to type in
    await expect(page.locator('#onb_dir')).toHaveValue('Be brief.');
    await page.locator('#onb_dir').fill('Mine');
    d.hold = !saved;
    await next(page);
    await expect.poll(() => d.sent.length).toBe(2);
    if (saved) await expect(page.locator('#onb_dirmsg')).toHaveText('Saved ✓');
    d.checking = false;
    for (let i = 0; i < 2; i++) { await page.waitForResponse((r) => r.url().endsWith('/api/orch') && r.request().method() === 'GET'); await page.waitForTimeout(200); }
    await expect(bottom(page)).toHaveText(saved ? '' : SAVING + ', or Skip.');
    if (!saved) { d.go(); await expect(page.locator('#onb_dirmsg')).toHaveText('Saved ✓'); await expect(bottom(page)).toHaveText(''); }
    await next(page);
    await expect(page.locator('#onb_dir')).toBeHidden();
    expect(d.sent.length, 'each saved once').toBe(2);
  });
}

// ---- A board with a touch screen leaves its setup network once it is on the home Wi-Fi
const SWITCHING = 'Switching Wi-Fi - keep this page open until it continues.';
for (const held of [false, true]) for (const by of ['Connect', 'Next']) {
  test(`first setup, touch screen, joined by ${by}${held ? ', the hand-over not answered yet' : ''}: Next says to keep the page open`, async ({ page }) => {
    const d = await device(page, 'wifi', { scrModel: 'tft' });
    d.handoffHeld = held;
    await page.locator('#onb_pass').fill('correct horse battery');
    await page.locator(by === 'Next' ? '#onbNext' : '#onb_wifisave').click();
    await expect(page.locator('#onb_handoff')).toBeVisible();
    await expect.poll(() => d.handoffs).toBe(1);
    await expect(bottom(page)).not.toContainText('Tap Next again');
    for (let i = 0; i < 2; i++) { await next(page); await expect(bottom(page)).toHaveText(SWITCHING); }
    await expect(page.locator('#onb_handoff')).toBeVisible();
    expect(d.sent.length, 'joined once').toBe(1);
    expect(d.handoffs).toBe(1);
  });
}
for (const by of ['Connect', 'Next']) test(`first setup, touch screen, page already on the home Wi-Fi: Connect works again after a join by ${by}, and Next goes on`, async ({ page, baseURL }) => {
  const d = await device(page, 'wifi', { scrModel: 'tft', staIp: new URL(baseURL).hostname });
  await page.locator('#onb_pass').fill('correct horse battery');
  await page.locator(by === 'Next' ? '#onbNext' : '#onb_wifisave').click();
  await expect(page.locator('#onb_wifimsg')).toContainText('Connected: ');
  await expect(bottom(page)).toHaveText('');
  await expect(page.locator('#onb_wifisave')).toBeEnabled();
  await next(page);
  await expect(page.locator('#onb_pass')).toBeHidden();
  expect([d.sent.length, d.handoffs]).toEqual([1, 0]);
});

// ---- Words
for (const [board, hasRing] of [['with a light ring', true], ['without one', false]]) {
  test(`mode step on a board ${board}: the LED ring is named only where there is one`, async ({ page }) => {
    await device(page, 'name', { scrModel: 'tft', hasRing });
    await page.goto('/?onboard=mode');
    await expect(page.locator('#onbTitle')).toHaveText('Choose a mode');
    const says = expect(page.locator('#onbBody'));
    await (hasRing ? says : says.not).toContainText('LED ring');
    await says.toContainText('status light for AI coding sessions');
  });
}
test('the hand-over box speaks to a phone too, and names no part', async ({ page }) => {
  await device(page, 'wifi', { scrModel: 'tft' });
  await page.locator('#onb_pass').fill('correct horse battery');
  await page.locator('#onb_wifisave').click();
  const box = page.locator('#onb_handoff');
  await expect(box).toContainText('This phone or computer should rejoin Home Example');
  await expect(box).toContainText('keep this page open');
  await expect(box).not.toContainText(/TFT|Your computer/);
});
async function open(page, state, view) { await seedToken(page); await useState(page, state); await openApp(page); await show(page, view); }
test("the connector cards: GitHub's address is the example on GitHub's card alone", async ({ page }) => {
  await open(page, 'own', 'assistant-connectors');
  const cards = await page.evaluate(() => [['github', 'GitHub'], ['notion', 'Notion']].map(([id, name]) => { const e = document.createElement('div');
    e.innerHTML = connCard({ id, name, providers: 'openai', kind: 'mcp', cid: '', cred: 'Token', desc: '', docs: '' }, null, { openai: true }, ''); return [...e.querySelectorAll('input')].map((i) => i.placeholder).join('|') + '|' + e.textContent; }));
  expect(cards[0]).toContain('https://api.githubcopilot.com/mcp/');
  expect(cards[1]).not.toMatch(/github/i);
  expect(cards[1]).toMatch(/MCP server URL|Server address/);
});
test('Software update says "Prices" once', async ({ page }) => {
  await seedToken(page); await useState(page, 'own');
  await page.route('**/api/state', (r) => r.fulfill({ json: { ...STATES.own.api['/api/state'], prices: 'Prices: built-in table of 2026-12-22, updated 2027-01-15 from the price file.' } }));
  await openApp(page); await show(page, 'device');
  await expect(page.locator('#fwPricesRow')).toBeVisible();
  expect((await page.locator('#fwPricesRow').innerText()).replace(/\s+/g, ' ')).toBe('Prices built-in table of 2026-12-22, updated 2027-01-15 from the price file.');
});
for (const width of [900, 1100, 1280]) test(`Memory at ${width} px: the example in the project field can be read whole`, async ({ page }) => {
  await page.setViewportSize({ width, height: 800 });
  await open(page, 'own', 'memory');
  const over = await page.locator('#upProj').evaluate((e) => { const c = document.createElement('canvas').getContext('2d'), s = getComputedStyle(e); c.font = `${s.fontWeight} ${s.fontSize} ${s.fontFamily}`;
    return Math.round(c.measureText(e.placeholder).width - (e.clientWidth - parseFloat(s.paddingLeft) - parseFloat(s.paddingRight))); });
  expect(over).toBeLessThanOrEqual(0);
});
for (const from of ['#mode', '#modehdr button']) test(`${from}: the question before the Notifier says what goes off and the way back`, async ({ page }) => {
  const words = [];
  await open(page, 'own', 'device');
  for (const mode of [0, 1]) {
    // The question itself: the buttons of both places ask it through switchMode (123_controls_act presses them).
    if (mode === 0 && from === '#mode') await page.locator('#mode').selectOption('0');
    else if (mode === 0) await page.evaluate(() => document.querySelector('#modehdr button[data-m="0"]').click());
    else await page.evaluate(() => { switchMode(1); });
    await expect(page.locator('#modalOv.show')).toBeVisible();
    words.push((await page.locator('#modalOv .modal').innerText()).replace(/\s+/g, ' '));
    await page.locator('#modalCancel').click();
  }
  expect(words[0]).toContain("The device restarts as a Bluetooth status light. Wi-Fi and this web page turn off. To come back to Orchestrator, use Settings > Mode on the device's screen.");
  expect(words[1]).toContain('Switch to Orchestrator? The device restarts to change modes. This takes a few seconds.');
});
