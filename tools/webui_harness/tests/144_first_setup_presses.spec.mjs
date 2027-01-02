// Lane E2-FIX651: the first setup's buttons pressed early, twice, or while something is still checked. Nothing stored is
// erased, nothing typed is lost, nothing is sent twice.
import { test, expect } from './_test.mjs';
import { seedToken } from './_helpers.mjs';
import { STATE, ORCH } from '../fixtures.mjs';

const KEY = (c) => 'cumulo_' + 'sk_' + c.repeat(40), TOKEN = (c) => '123456789:' + c.repeat(35);
const READING = 'Reading the current instructions…';

// A device in its first setup. read: what a GET of /api/orch gets once the step is on the screen ('ok', 'held', 'busy',
// 'gone'); hold: no save is answered before go(); answer: 'ok', 'refused' (with error) or 'none'; checking: a key's verdict
// has not come yet.
async function device(page, step, box, over = {}) {
  const d = { read: 'ok', hold: false, answer: 'ok', checking: false, verify: 1, why: '', directive: 'Answer in French.', error: 'The device does not know this timezone.', sent: [], waiting: [], ...over };
  d.go = () => { d.hold = false; if (d.read === 'held') d.read = 'ok'; d.waiting.splice(0).forEach((f) => f()); };
  const held = () => new Promise((f) => d.waiting.push(f));
  await seedToken(page);
  await page.route('**/api/state', (r) => r.fulfill({ json: { ...STATE, needsOnboarding: true, provVerified: step !== 'provider' || !!d.provVerified, sta: true, staIp: '192.0.2.10', scrModel: 'eink' } }));
  await page.route('**/api/verify', (r) => r.fulfill({ json: { ok: true } }));
  const answer = async (r) => {
    if (r.request().method() !== 'GET') {
      d.sent.push(Object.fromEntries(new URLSearchParams(r.request().postData() || '')));
      if (d.hold) await held();
      if (d.answer === 'none') return r.abort();
      return d.answer === 'ok' ? r.fulfill({ json: { ok: true } }) : r.fulfill({ status: 400, json: { error: d.error } });
    }
    if (await page.locator(box).count()) {
      if (d.read === 'held') await held();
      if (d.read === 'gone') return r.abort();
      if (d.read === 'busy') return r.fulfill({ status: 503, headers: { 'Retry-After': '2' }, json: { error: 'busy' } });
    }
    const vts = d.checking ? 0 : 7;
    return r.fulfill({ json: { ...ORCH, directive: d.directive, directiveDefault: 'Be brief.', directiveMax: 1500, verifyPending: d.checking, tgVerify: d.verify, tgVts: vts, tgBot: 'nimbus_bot', tgVfyReason: d.why,
      providers: { ...ORCH.providers, ...Object.fromEntries(['cumulo', 'mistral', 'zai'].map((p) => [p, { hasKey: true, verify: d.verify, vts, vfyReason: d.why }])) } } });
  };
  for (const u of ['**/api/config', '**/api/orch', '**/savewifi']) await page.route(u, answer);
  await page.goto('/?onboard=' + step);
  await expect(page.locator(box)).toBeVisible();
  return d;
}
const next = (page) => page.locator('#onbNext').click();
const bottom = (page) => page.locator('#onbMsg');
const early = (page, button) => page.locator(button).click({ force: true });   // force: a finger does not wait for the button

// ---- The directive before the device has told its text (an early Save sent an empty text and erased the stored one)
const dir = (page) => page.locator('#onb_dir'), line = (page) => page.locator('#onb_dirmsg');
// The list of providers is behind "Use my own keys"; Cumulo is the first button.
async function pick(page, v) {
  const own = v !== 'cumulo', list = page.locator('#onb_prov');
  if (!own) return page.locator('#onb_how button', { hasText: 'Use Cumulo' }).click();
  if (!(await list.isVisible())) await page.locator('#onb_how button', { hasText: 'Use my own keys' }).click();
  await list.selectOption(v);
}

test('directive: Save before the device has told its text sends nothing, and the step says what it waits for', async ({ page }) => {
  const d = await device(page, 'directive', '#onb_dir', { read: 'held' });
  await early(page, '#onb_dirsave');
  await page.waitForTimeout(300);
  expect(d.sent, 'the stored directive is not replaced by an empty text').toEqual([]);
  await expect(line(page)).toHaveText(READING);
  await expect(page.locator('#onb_dirsave')).toBeDisabled();
  await expect(page.locator('#onb_dirreset')).toBeDisabled();
  d.go();
  await expect(dir(page)).toHaveValue('Answer in French.');
  await expect(line(page)).toHaveText('');
  await expect(page.locator('#onb_dirsave')).toBeEnabled();
  await page.locator('#onb_dirreset').click();
  await expect(dir(page)).toHaveValue('Be brief.');
  await page.locator('#onb_dirsave').click();
  await expect(line(page)).toHaveText('Saved ✓');
  expect(d.sent).toEqual([{ sysPrompt: 'Be brief.' }]);
});
test('directive: "Revert to default" before the device has told its text leaves the words in the box', async ({ page }) => {
  const d = await device(page, 'directive', '#onb_dir', { read: 'held' });
  await dir(page).fill('Answer in German.');
  await early(page, '#onb_dirreset');
  await expect(dir(page)).toHaveValue('Answer in German.');
  await expect(line(page)).toHaveText(READING);
  d.go();
  await expect(page.locator('#onb_dirreset')).toBeEnabled();
  await expect(dir(page), 'typed before the answer').toHaveValue('Answer in German.');
});
test('directive: Next with words typed before the device has told its text waits, does not say "Saving", and then saves them once', async ({ page }) => {
  const d = await device(page, 'directive', '#onb_dir', { read: 'held' });
  await dir(page).fill('Answer in German.');
  await next(page);
  await page.waitForTimeout(300);
  expect(d.sent).toEqual([]);
  await expect(bottom(page)).toHaveText(READING + ' Tap Next again in a moment, or Skip.');
  d.go();
  await expect(bottom(page), 'read by now').toHaveText('');
  await next(page);
  await expect(line(page)).toHaveText('Saved ✓');
  await next(page);
  await expect(dir(page)).toBeHidden();
  expect(d.sent).toEqual([{ sysPrompt: 'Answer in German.' }]);
});
test('directive: with nothing typed Next goes on while the device has not answered', async ({ page }) => {
  const d = await device(page, 'directive', '#onb_dir', { read: 'held' });
  await next(page);
  await expect(dir(page)).toBeHidden();
  d.go();
  await page.waitForTimeout(300);     // _test.mjs: the late answer makes no mistake in the page's script
  expect(d.sent).toEqual([]);
});
for (const [left, name] of [['', 'an empty box'], [' \n', 'a box with a space in it']]) {
  test(`directive: a letter typed and deleted before the device has told its text leaves ${name}: the text is shown, and Save erases nothing`, async ({ page }) => {
    const d = await device(page, 'directive', '#onb_dir', { read: 'held' });
    await dir(page).fill('A');
    await dir(page).fill(left);
    d.go();
    await expect(page.locator('#onb_dirsave')).toBeEnabled();
    await page.locator('#onb_dirsave').click();
    await expect.poll(() => d.sent.length).toBe(1);
    expect(d.sent, 'the stored directive is not erased').toEqual([{ sysPrompt: 'Answer in French.' }]);
    await expect(dir(page)).toHaveValue('Answer in French.');
    await next(page);
    await expect(dir(page), 'nothing the person typed is unsaved').toBeHidden();
    expect(d.sent.length).toBe(1);
  });
}
test('directive: a box the person empties after the device has told its text is saved empty: the default again', async ({ page }) => {
  const d = await device(page, 'directive', '#onb_dir');
  await expect(dir(page)).toHaveValue('Answer in French.');
  await dir(page).fill('');
  await page.locator('#onb_dirsave').click();
  await expect(line(page)).toHaveText('Saved ✓');
  expect(d.sent).toEqual([{ sysPrompt: '' }]);
});
test('directive: the answer to a step that was left takes nothing from the one after it', async ({ page }) => {
  const d = await device(page, 'directive', '#onb_dir', { read: 'held' });
  await dir(page).fill('A'); await dir(page).fill('');
  await next(page);
  await page.locator('#onb_name').fill('Kitchen');
  d.go();
  await page.waitForTimeout(300);
  await next(page);
  await expect.poll(() => d.sent).toEqual([{ devName: 'Kitchen' }]);
});
for (const [read, name] of [['busy', 'is busy'], ['gone', 'gives no answer']]) {
  test(`directive: the device ${name}: the step says so, Save waits, and the text is read again`, async ({ page }) => {
    const d = await device(page, 'directive', '#onb_dir', { read });
    await page.waitForTimeout(300);
    await early(page, '#onb_dirsave');
    await page.waitForTimeout(300);
    expect(d.sent).toEqual([]);
    await expect(line(page)).toHaveText("Couldn't read the current instructions. Trying again…");
    d.read = 'ok';
    await expect(dir(page)).toHaveValue('Answer in French.', { timeout: 9000 });
    await expect(line(page)).toHaveText('');
    await expect(page.locator('#onb_dirsave')).toBeEnabled();
  });
}

// ---- A second key or token typed while the first one is checked (the good verdict emptied the box)
const BOX = { provider: ['#onb_key', '#onb_provsave', '#onb_provmsg', KEY], telegram: ['#onb_tg', '#onb_tgsave', '#onb_tgmsg', TOKEN] };
for (const [step, [box, save, own, words]] of Object.entries(BOX)) {
  test(`${step}: a second one typed while the first is checked stays when that check succeeds, and Next saves it`, async ({ page }) => {
    const d = await device(page, step, box, { checking: true });
    await page.locator(box).fill(words('a'));
    await page.locator(save).click();
    await expect.poll(() => d.sent.length).toBe(1);
    await page.locator(box).fill(words('b'));
    d.checking = false;
    await expect(page.locator(own)).toContainText('Verified ✓', { timeout: 9000 });
    await expect(page.locator(box), 'not saved yet').toHaveValue(words('b'));
    await expect(bottom(page)).toHaveText('');
    await next(page);
    await expect.poll(() => d.sent.flatMap((x) => Object.values(x))).toEqual([words('a'), words('b')]);
    await expect(page.locator(box), 'the one that was checked is emptied').toHaveValue('', { timeout: 9000 });
    await next(page);
    await expect(page.locator(box)).toBeHidden();
    expect(d.sent.length, 'each saved once').toBe(2);
  });
}
test('provider: a second key typed while a check that was put off is awaited stays when the first one is verified', async ({ page }) => {
  const d = await device(page, 'provider', '#onb_key', { verify: -1, why: 'low-memory' });
  await page.locator('#onb_key').fill(KEY('a'));
  await page.locator('#onb_provsave').click();
  await expect(page.locator('#onb_provmsg')).toContainText('the check of your access key waits');
  await page.locator('#onb_key').fill(KEY('b'));
  Object.assign(d, { verify: 1, why: '' });
  await expect(page.locator('#onb_provmsg')).toHaveText('Verified ✓', { timeout: 9000 });
  await expect(page.locator('#onb_key')).toHaveValue(KEY('b'));
});
test('provider: a key typed while the stored one is checked stays when that check succeeds', async ({ page }) => {
  const d = await device(page, 'provider', '#onb_key', { checking: true });
  await page.locator('#onb_provsave').click();
  await expect(page.locator('#onb_provmsg')).toHaveText('Verifying…');
  await page.locator('#onb_key').fill(KEY('b'));
  d.checking = false;
  await expect(page.locator('#onb_provmsg')).toHaveText('Verified ✓', { timeout: 9000 });
  await expect(page.locator('#onb_key')).toHaveValue(KEY('b'));
  expect(d.sent).toEqual([]);
});

test('provider: a rejected key goes to another provider the person chooses, by Next', async ({ page }) => {
  const d = await device(page, 'provider', '#onb_key', { verify: 0 }), key = 'x'.repeat(32);
  await pick(page, 'zai');
  await page.locator('#onb_key').fill(key);
  await page.locator('#onb_provsave').click();
  await expect(page.locator('#onb_provmsg')).toContainText('rejected', { timeout: 9000 });
  await pick(page, 'mistral');
  await next(page);
  await expect.poll(() => d.sent).toEqual([{ zaiKey: key }, { mistKey: key }]);
  await expect(page.locator('#onb_key'), 'the step stays until the check is over').toBeVisible();
});
test('provider: the same with a provider verified before: Next does not leave the step and lose the key', async ({ page }) => {
  const d = await device(page, 'provider', '#onb_key', { verify: 0, provVerified: true }), key = 'x'.repeat(32);
  await expect(page.locator('#onb_provmsg')).toContainText('A provider is already verified.');
  await pick(page, 'zai');
  await page.locator('#onb_key').fill(key);
  await page.locator('#onb_provsave').click();
  await expect(page.locator('#onb_provmsg')).toContainText('rejected', { timeout: 9000 });
  await pick(page, 'mistral');
  await next(page);
  await expect.poll(() => d.sent).toEqual([{ zaiKey: key }, { mistKey: key }]);
  await expect(page.locator('#onb_key')).toBeVisible();
});

// Chosen before the verdict is there: the verdict on the first provider says nothing about the second (round 4)
for (const [when, over, tap] of [['saved', { hold: true }, false], ['saved', { hold: true }, true], ['checked', { checking: true }, false], ['checked', { checking: true }, true]]) for (const provVerified of [false, true]) {
  test(`provider: another one chosen while the key is ${when} for the first${tap ? ', and Next tapped then' : ''}${provVerified ? ', with a provider verified before' : ''}: once that one rejects it, Next sends the key there`, async ({ page }) => {
    const d = await device(page, 'provider', '#onb_key', { verify: 0, provVerified, ...over }), key = 'x'.repeat(32);
    await pick(page, 'zai');
    await page.locator('#onb_key').fill(key);
    await page.locator('#onb_provsave').click();
    await expect.poll(() => d.sent.length).toBe(1);
    await pick(page, 'mistral');
    if (tap) { await next(page); await expect(bottom(page)).toHaveText('The last save is still running. Tap Next again when it is done.'); }
    d.go(); d.checking = false;
    await expect(page.locator('#onb_provmsg')).toContainText('Z.ai rejected this key', { timeout: 9000 });
    await expect(bottom(page)).toHaveText('');
    await next(page);
    await expect.poll(() => d.sent).toEqual([{ zaiKey: key }, { mistKey: key }]);
    await expect(page.locator('#onb_key'), 'the step stays until the check is over').toBeVisible();
  });
}
test('provider: another one chosen while the first check runs, and the first again: Next does not send the rejected key twice', async ({ page }) => {
  const d = await device(page, 'provider', '#onb_key', { verify: 0, checking: true }), key = 'x'.repeat(32);
  await pick(page, 'zai');
  await page.locator('#onb_key').fill(key);
  await page.locator('#onb_provsave').click();
  await expect.poll(() => d.sent.length).toBe(1);
  await pick(page, 'mistral');
  await pick(page, 'zai');
  d.checking = false;
  await expect(page.locator('#onb_provmsg')).toContainText('Z.ai rejected this key', { timeout: 9000 });
  await next(page);
  await expect(bottom(page)).toHaveText('Add and verify a provider key to continue.');
  expect(d.sent).toEqual([{ zaiKey: key }]);
});

// ---- Back during a key's save, and "Use this timezone" pressed twice or followed by Next
test('provider: Back while a key is saved does not stop the page, and the key counts once it is verified', async ({ page }) => {
  const d = await device(page, 'provider', '#onb_key', { hold: true });
  await page.locator('#onb_key').fill(KEY('a'));
  await page.locator('#onb_provsave').click();
  await expect.poll(() => d.sent.length).toBe(1);
  await page.locator('#onbBack').click();
  await expect(page.locator('#onb_key')).toBeHidden();
  const read = page.waitForResponse((r) => r.url().endsWith('/api/orch') && r.request().method() === 'GET');
  d.go(); await read;
  await page.waitForTimeout(800);     // _test.mjs: no mistake in the page's script
  await next(page);
  await expect(page.locator('#onb_key')).toBeVisible();
  await next(page);
  await expect(page.locator('#onb_key'), 'verified while another step was on the screen').toBeHidden();
  expect(d.sent.length).toBe(1);
});
for (const answer of ['ok', 'refused']) {
  test(`timezone: "Use this timezone" is sent once however often it is tapped, and Next waits for its answer (${answer})`, async ({ page }) => {
    const d = await device(page, 'timezone', '#onb_tzother', { hold: true, answer });
    await page.locator('#onb_tzuse').click();
    await expect.poll(() => d.sent.length).toBe(1);
    await early(page, '#onb_tzuse');
    await next(page);
    await page.waitForTimeout(300);
    expect(d.sent.length, 'one save is on its way, not more').toBe(1);
    await expect(page.locator('#onb_tzuse'), 'the step stays until the answer').toBeVisible();
    await expect(bottom(page)).toHaveText('The last save is still running. Tap Next again when it is done, or Skip.');
    d.go();
    await expect(page.locator('#onb_tzmsg')).toHaveText(answer === 'ok' ? /^Saved/ : 'The device does not know this timezone.', { timeout: 15000 });   // up to 10 s: it reads the device's clock
    await expect(bottom(page)).toHaveText('');
    await expect(page.locator('#onb_tzuse')).toBeEnabled();
    await next(page);
    await expect(page.locator('#onb_tzuse')).toBeHidden();
    expect(d.sent.length).toBe(1);
  });
}

// ---- Voice: a choice and no box. And every step left while its save runs: the page's script goes on, a refusal is told
for (const answer of ['ok', 'refused']) {
  test(`voice: Next while the choice is saved waits for its answer (${answer}), and the step says it`, async ({ page }) => {
    const d = await device(page, 'voice', '#onb_voicesave', { hold: true, answer, error: 'This provider has no voice.' });
    await page.locator('#onb_voicesave').click();
    await expect.poll(() => d.sent.length).toBe(1);
    await early(page, '#onb_voicesave');
    await next(page);
    await page.waitForTimeout(300);
    await expect(page.locator('#onb_voicesave'), 'the step stays until the answer').toBeVisible();
    await expect(bottom(page)).toHaveText('The last save is still running. Tap Next again when it is done, or Skip.');
    d.go();
    await expect(page.locator('#onb_voicemsg')).toHaveText(answer === 'ok' ? 'Saved ✓' : 'This provider has no voice.');
    await expect(bottom(page)).toHaveText('');
    await next(page);
    await expect(page.locator('#onb_voicesave')).toBeHidden();
    expect(d.sent, 'sent once').toEqual([{ sttProv: 'mistral', ttsProv: 'mistral' }]);
  });
}
const LEAVE = {     // what is typed and pressed, and what a refusal is called on the step after
  wifi: ['#onb_wifisave', 'Wi-Fi', (p) => p.locator('#onb_ssid').fill('Home Example')],
  display: ['#onb_flip', 'Display'],
  provider: ['#onb_provsave', 'Provider key', (p) => p.locator('#onb_key').fill(KEY('a'))],
  timezone: ['#onb_tzuse', 'Timezone'],
  telegram: ['#onb_tgsave', 'Telegram', (p) => p.locator('#onb_tg').fill(TOKEN('a'))],
  voice: ['#onb_voicesave', 'Voice'],
  directive: ['#onb_dirsave', 'Standing instructions', (p) => expect(dir(p)).toHaveValue('Answer in French.')],
  name: ['#onb_namesave', 'Device name', (p) => p.locator('#onb_name').fill('Kitchen')],
};
const sent = (d) => d.sent.filter((x) => !('scrModel' in x)).length;         // the display step stores the touch screen by itself
for (const [step, [button, called, first]] of Object.entries(LEAVE)) for (const by of ['Back', 'Skip']) for (const answer of ['ok', 'refused', 'none']) {
  if (by === 'Skip' && /wifi|provider/.test(step)) continue;       // no Skip there
  test(`${step}: ${by} while it is saved (${answer === 'none' ? 'no answer' : answer}): no mistake in the page's script, and a refusal is not lost`, async ({ page }) => {
    const d = await device(page, step, button, { hold: true, answer, error: 'Not possible now.' });
    if (first) await first(page);
    await page.locator(button).click();
    await expect.poll(() => sent(d)).toBe(1);
    await page.locator('#onb' + by).click();
    await expect(page.locator(button)).toBeHidden();
    d.go();
    await page.waitForTimeout(step === 'wifi' && answer === 'ok' ? 3200 : 700);       // _test.mjs: no mistake; a join is read every 2.5 s
    await expect(bottom(page)).toHaveText(answer === 'ok' ? '' : answer === 'none' ? new RegExp('^' + called + ': .*try again') : called + ': Not possible now.');
    expect(sent(d), 'sent once').toBe(1);
    await next(page);
  });
}

// ---- A refusal told on the step after it stands there until that step is left. Nothing the page does by itself takes it
// away: not what the step reads, not the end of the step's own save, not the step drawn again (round 4)
const REFUSED = 'Not possible now.';
async function left(page, step, by, over = {}) {      // step's save is on its way, and another step is on the screen
  const [button, called, first] = LEAVE[step], d = await device(page, step, button, { hold: true, answer: 'refused', error: REFUSED, ...over });
  if (first) await first(page);
  await page.locator(button).click();
  await expect.poll(() => sent(d)).toBe(1);
  const text = new Promise((f) => { d.tell = f; });   // the directive is read after this: its answer waits for tell()
  if (over.reads) await page.route('**/api/orch', async (r) => { if (r.request().method() === 'GET') await text; await r.fallback(); });
  await page.locator('#onb' + by).click();
  await expect(page.locator(button)).toBeHidden();
  d.refusal = called + ': ' + REFUSED;
  d.refuse = async () => { d.waiting.shift()(); await expect(bottom(page)).toHaveText(d.refusal); };
  return d;
}
for (const [step, by, over] of [['voice', 'Skip'], ['name', 'Back'], ['telegram', 'Skip', { verify: 0 }]]) {     // verify 0: no provider does voice
  test(`directive: a refusal told there (${step}, ${by}) still stands once the device has told its text, and goes with the step`, async ({ page }) => {
    const d = await left(page, step, by, { reads: true, ...over });
    await expect(line(page)).toHaveText(READING);
    await d.refuse();
    d.tell();
    await expect(dir(page)).toHaveValue('Answer in French.');
    await expect(line(page)).toHaveText('');
    await expect(bottom(page)).toHaveText(d.refusal);
    await next(page);
    await expect(dir(page)).toBeHidden();
    await expect(bottom(page), 'it belongs to the step it was told on').toHaveText('');
  });
}
test('directive: after such a refusal the answer to Next is still said, and goes once the device has told its text', async ({ page }) => {
  const d = await left(page, 'voice', 'Skip', { reads: true });
  await d.refuse();
  await dir(page).fill('Answer in German.');
  await next(page);
  await expect(bottom(page)).toHaveText(READING + ' Tap Next again in a moment, or Skip.');
  d.tell();
  await expect(page.locator('#onb_dirsave')).toBeEnabled();
  await expect(bottom(page)).toHaveText('');
});
for (const [step, by, box, words, save, own, good] of [
  ['directive', 'Skip', '#onb_name', 'Kitchen', '#onb_namesave', '#onb_namemsg', 'Saved ✓ (applies after restart)'],
  ['timezone', 'Back', '#onb_key', KEY('a'), '#onb_provsave', '#onb_provmsg', 'Verified ✓']]) {
  test(`${step}: ${by} while it is saved: its refusal still stands when a save on the next step ends well`, async ({ page }) => {
    const d = await left(page, step, by);
    await page.locator(box).fill(words);
    await page.locator(save).click();
    await expect.poll(() => sent(d)).toBe(2);
    await d.refuse();
    d.answer = 'ok'; d.go();
    await expect(page.locator(own)).toHaveText(good, { timeout: 9000 });
    await expect(bottom(page)).toHaveText(d.refusal);
  });
}
test('timezone: its refusal, told on the mode step, still stands when a mode is chosen there', async ({ page }) => {
  const d = await left(page, 'timezone', 'Skip');
  await d.refuse();
  await page.locator('.onbmb[data-m="1"]').click();
  await expect(page.locator('.onbmb[data-m="1"]')).toHaveClass(/\bon\b/);
  await expect(bottom(page)).toHaveText(d.refusal);
});
