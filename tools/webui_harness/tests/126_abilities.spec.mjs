// Lane E2-PAGE1: Abilities. What the assistant can do, who does it, what it costs and what is missing, on
// one page, from GET /api/abilities. The answers here are the device's own (abilities.json, written by
// test/test_ability_page), in every state of a device and of a Virtual Nimbus.
import { test, expect } from './_test.mjs';
import { seedToken, openApp, goPage } from './_helpers.mjs';
import { ABILITIES } from '../fixtures.mjs';
import { STATES, useState, show, withKeys } from './_states.mjs';

const NAME = { cumulo: 'Cumulo Nimbus', openai: 'OpenAI', anthropic: 'Anthropic', mistral: 'Mistral', zai: 'Z.ai', tavily: 'Tavily' };
const TITLE = { search: 'Web search', image: 'Pictures', voice_in: 'Voice notes and hold to talk', voice_out: 'Spoken replies', photos: 'Photos you send', memory: 'Memory' };
// A Virtual Nimbus has one card more, after the pictures: code runs, with a Cumulo key only.
const HOSTED_TITLE = { search: TITLE.search, image: TITLE.image, code: 'Code in a sandbox', ...TITLE };
test.afterEach(async ({ page }) => { await page.unrouteAll({ behavior: 'ignoreErrors' }); });

// The page over a state of the device: `answer` is what /api/abilities says (a function is asked each time).
async function open(page, state, answer, where = 'assistant-tools') {
  const seen = { asked: 0, posts: [] };
  await useState(page, state);
  await page.route('**/api/abilities', (r) => {
    seen.asked++;
    const a = typeof answer === 'function' ? answer() : answer;
    return a ? r.fulfill({ json: a }) : r.fulfill({ status: 404, body: 'Not found' });
  });
  await page.route('**/api/orch', (r) => {
    if (r.request().method() !== 'POST') return r.fallback();
    seen.posts.push(Object.fromEntries(new URLSearchParams(r.request().postData())));
    return r.fulfill({ json: { ok: true } });
  });
  await seedToken(page);
  await openApp(page);
  if (where) await show(page, where);
  return seen;
}
const card = (page, id) => page.locator(`[data-ab=${id}]`);

for (const [name, state] of [['own', 'own'], ['hosted', 'hosted']]) test(`${name}: who looks at photos, also when the main service cannot: said whole, at every width`, async ({ page }) => {
  await open(page, state, ABILITIES[name]);
  const hint = card(page, 'photos').locator('.hint').first();
  for (const width of [320, 390, 1280]) {
    await page.setViewportSize({ width, height: 800 });
    await expect(hint).toHaveText("Who looks at them: your main AI service. If its model can't see pictures, another service with a key describes them (Cumulo, OpenAI, Anthropic or Mistral).");
    expect(await hint.evaluate((e) => { const r = document.createRange(); r.selectNodeContents(e); const t = r.getBoundingClientRect(), b = e.getBoundingClientRect(), c = e.closest('.sec').getBoundingClientRect();
      return e.scrollWidth <= e.clientWidth && e.scrollHeight <= e.clientHeight + 1 && t.right <= b.right + 0.5 && t.bottom <= b.bottom + 1 && b.right <= c.right && c.right <= innerWidth; }), `${width}`).toBe(true);
  }
});

test('Abilities is the first sub-tab, opens with Assistant, and is asked for then and only then', async ({ page }) => {
  const seen = await open(page, 'own', ABILITIES.own, '');
  await page.waitForTimeout(4000);
  expect(seen.asked, 'at page start').toBe(0);
  await goPage(page, 'assistant');
  await expect(page.locator('.subtab').first()).toHaveText('Abilities');
  await expect(page.locator('.subtab').first()).toHaveClass(/\bon\b/);
  await expect(card(page, 'search')).toBeVisible();
  await expect(page.locator('#searchBy')).toBeEnabled();
  await page.waitForTimeout(6000);            // the page's timers ask for other things, never for this
  expect(seen.asked, 'while it stays open').toBe(1);
  await page.locator('.subtab[data-sp=llm]').click();
  await page.locator('.subtab[data-sp=tools]').click();
  await expect.poll(() => seen.asked).toBe(2);
});

for (const [name, answer] of Object.entries(ABILITIES)) {
  const hosted = name.startsWith('hosted'), state = STATES[name] ? name : name === 'hosted_nokey' ? { ...withKeys(name, []), hosted: true } : hosted ? 'hosted' : { included: 'cumulo', new: 'cumulo', pictures_off: 'cumulo', anthropic: 'off',
    mistral: withKeys('mistral', ['mistral']), chosen: withKeys('chosen', ['cumulo', 'openai']) }[name];
  test(`${name}: every card says what the device says`, async ({ page }) => {
    await open(page, state, answer);
    const order = await page.locator('#subpane-tools [data-ab]:visible').evaluateAll((e) => e.map((c) => c.dataset.ab));
    expect(order).toEqual(Object.keys(hosted ? HOSTED_TITLE : TITLE));
    for (const a of answer.abilities) {
      const c = card(page, a.id), title = hosted ? HOSTED_TITLE[a.id].replace(' and hold to talk', '') : TITLE[a.id];
      await expect(c.locator('h2')).toContainText(title);
      if (hosted) await expect(c).not.toContainText(/hold to talk|speaks aloud/);
      if (a.onField) await expect(c.locator(`#${a.onField}`)).toBeChecked({ checked: a.on });
      else await expect(c.locator('input[type=checkbox]')).toHaveCount(0);
      if (a.byField) {
        const by = c.locator(`#${a.byField}`), auto = a.byField.endsWith('By'), kept = a.choices.some((o) => o.id === a.by && o.ok);
        const options = await by.locator('option').evaluateAll((e) => e.map((o) => [o.value, o.textContent, o.disabled]));
        const want = a.choices.map((o) => [o.id, NAME[o.id] + (o.ok ? '' : ' - needs a key'), !o.ok]);
        if (auto) want.unshift(['auto', 'Automatic' + (!kept && a.now ? ` (now: ${NAME[a.now]})` : ''), false]);
        expect(options.map(([v, t, d]) => [v, t.replace(' - not available', ' - needs a key'), d]), a.id).toEqual(want);
        await expect(by).toHaveValue(kept ? a.by : auto ? 'auto' : a.now || a.by);      // chosen without its key: who does it now
        if (a.price) await expect(c.locator('[data-ab-price]')).toHaveText(a.price);
        else await expect(c.locator('[data-ab-price]')).toBeHidden();
      } else await expect(c.locator('select')).toHaveCount(0);
      const line = c.locator('.abst');
      if (a.why) await expect(line).toHaveText(a.why);   // the service's own sentence
      else if (a.state === 'no_key') await expect(line).toHaveText(a.id === 'voice_out' ? 'Nothing can speak right now. Replies come as text.' : 'Nothing can do this yet. Add a Cumulo key or an OpenAI key under AI.');
      else if (a.state === 'paused') await expect(line).toHaveText('Paused: the monthly limit is reached. Change it under Spending.');
      else if (a.state === 'not_told') await expect(line).toHaveText('Your assistant tells you the price first, then starts to use it.');
      else if (a.state === 'off' && a.id === 'search') await expect(line).toHaveText('Sub-agents can still search the web.');
      else if (!a.byField && a.now) await expect(line).toHaveText(`Now: ${NAME[a.now]}.`);
      else await expect(line).toBeHidden();
    }
  });
}

test('prices in credits: one line says what a credit is', async ({ page }) => {
  await open(page, 'cumulo', ABILITIES.cumulo);
  await expect(page.locator('#abCredit')).toHaveText('Cumulo counts in credits: 1 credit is 0.01 USD.');
  await expect(page.locator('#abCredit')).toBeVisible();
});

test('a key that does not pay names no price anywhere', async ({ page }) => {
  await open(page, 'cumulo', ABILITIES.included);
  for (const id of ['search', 'image', 'voice_in', 'voice_out']) await expect(card(page, id).locator('[data-ab-price]')).toHaveText('Included with your Cumulo key');
  await expect(page.locator('#abCredit')).toBeHidden();   // what one credit is, only beside a price in credits
  await expect(page.locator('#subpane-tools [data-ab]', { hasText: /credit/ })).toHaveCount(0);
});

test('a paused service says why, in the words the page has for it', async ({ page }) => {
  const own = STATES.own.api['/api/orch'], ceiling = { ...own.usage.ceiling, providers: [{ p: 'openai', capCents: 1000, spentCents: 1002, frozen: true }] };
  await useState(page, 'own');
  await page.route('**/api/abilities', (r) => r.fulfill({ json: ABILITIES.paused }));
  await page.route('**/api/orch', (r) => r.fulfill({ json: { ...own, usage: { ...own.usage, ceiling }, providers: { ...own.providers, anthropic: { ...own.providers.anthropic, verify: 0 } } } }));
  await seedToken(page);
  await openApp(page);
  await show(page, 'assistant-tools');
  await expect(card(page, 'search').locator('.abst')).toHaveText(/^Paused: Anthropic rejected this key\. /);
  await expect(card(page, 'image').locator('.abst')).toHaveText('Paused: OpenAI is at the limit you set. Change it under Spending.');
  await expect(card(page, 'voice_in').locator('.abst')).toHaveText("Paused: Mistral can't do this right now.");
});

test('a change sends its own field alone, once, and shows what the device then says', async ({ page }) => {
  let now = structuredClone(ABILITIES.cumulo);
  const of = (id) => now.abilities.find((a) => a.id === id);
  const seen = await open(page, 'cumulo', () => now);
  const change = async (press, body, next) => {
    const asked = seen.asked; next();
    await press();
    await expect.poll(() => seen.posts.splice(0)).toEqual([body]);
    await expect.poll(() => seen.asked).toBe(asked + 1);
  };
  await change(() => page.locator('#searchOn').click(), { searchOn: '0' }, () => Object.assign(of('search'), { on: false, now: '', state: 'off' }));
  await expect(page.locator('#searchBy option').first()).toHaveText('Automatic');
  await change(() => page.locator('#searchBy').selectOption('cumulo'), { searchBy: 'cumulo' }, () => Object.assign(of('search'), { by: 'cumulo' }));
  await expect(page.locator('#searchBy')).toHaveValue('cumulo');
  await change(() => page.locator('#imageOn').click(), { imageOn: '0' }, () => Object.assign(of('image'), { on: false, now: '', state: 'off' }));
  await change(() => page.locator('#voiceInOn').click(), { voiceInOn: '0' }, () => Object.assign(of('voice_in'), { on: false, now: '', state: 'off' }));
  await change(() => page.locator('#ttsOn').click(), { ttsOn: '0' }, () => Object.assign(of('voice_out'), { on: false, now: '', state: 'off' }));
  await page.locator('.subtab[data-sp=connectors]').click();
  await expect(page.locator('#tgReady')).toContainText('Voice notes are off. Turn them on under Abilities.');
});

test('a choice without a key cannot be picked, and a refused one goes back with the reason', async ({ page }) => {
  await open(page, 'own', ABILITIES.anthropic);
  await expect(page.locator('#searchBy option[value=openai]')).toBeDisabled();
  await expect(page.locator('#imageBy option:enabled')).toHaveText(['Automatic']);
  const words = "There's no Cumulo Nimbus key yet. Add one under AI.";
  await page.route('**/api/orch', (r) => (r.request().method() === 'POST' ? r.fulfill({ status: 400, json: { ok: false, error: words } }) : r.fallback()));
  await page.locator('#searchOn').click();
  await expect(page.locator('#toast')).toHaveText(words);
  await expect(page.locator('#searchOn')).toBeChecked();
});

test('voice and the Tavily key live here, not under AI and Connectors', async ({ page }) => {
  const seen = await open(page, 'own', ABILITIES.own, '');
  await goPage(page, 'assistant');
  await expect(page.locator('#searchBy')).toBeEnabled();
  await expect(page.locator('#tavKey')).toBeHidden();              // behind its line
  await page.locator('#tavMore summary').click();
  await page.locator('#tavKey').fill('tvly-example');
  await page.locator('#tavMore button', { hasText: 'Save' }).click();
  await expect.poll(() => seen.posts.splice(0)).toEqual([{ tavKey: 'tvly-example' }]);
  await card(page, 'voice_out').locator('.abmore summary').click();
  await expect(page.locator('#vGender')).toBeVisible();
  await page.locator('#ttsProv').selectOption('openai');
  await expect.poll(() => seen.posts.splice(0)).toEqual([{ ttsProv: 'openai', ttsVoice: '' }]);   // a voice belongs to its service
  await page.locator('#sttProv').selectOption('openai');
  await expect.poll(() => seen.posts.splice(0)).toEqual([{ sttProv: 'openai' }]);
  await page.locator('.subtab[data-sp=llm]').click();
  await expect(page.locator('#subpane-llm summary', { hasText: 'Voice' })).toHaveCount(0);
  await page.locator('.subtab[data-sp=connectors]').click();
  await expect(page.locator('#subpane-connectors #ttsOn')).toHaveCount(0);
  await expect(page.locator('#subpane-connectors')).not.toContainText('Voice replies');
});

test('without an answer (an earlier version) the page has what it had: Tavily key, voice, tool use', async ({ page }) => {
  const seen = await open(page, 'own', null);
  await expect(page.locator('#tavKey')).toBeVisible();
  await expect(page.locator('#sttProv')).toHaveValue('mistral');
  await expect(page.locator('#ttsProv')).toHaveValue('mistral');
  await expect(page.locator('#ttsOn')).toBeChecked();
  for (const id of ['image', 'photos', 'memory']) await expect(card(page, id)).toBeHidden();
  for (const id of ['searchOn', 'searchBy', 'voiceInOn']) await expect(page.locator('#' + id)).toBeHidden();
  await page.locator('#sttProv').selectOption('openai');
  await expect.poll(() => seen.posts).toEqual([{ sttProv: 'openai' }]);
});

test('a Virtual Nimbus: voice shows with an answer, and does not without one', async ({ page }) => {
  await open(page, 'hosted', ABILITIES.hosted);
  await expect(card(page, 'voice_in')).toBeVisible();
  await page.locator('.subtab[data-sp=connectors]').click();
  await expect(page.locator('#tgReady')).toContainText('Reads text, photos and voice notes');
  await page.route('**/api/abilities', (r) => r.fulfill({ status: 404, body: 'Not found' }));
  await page.locator('.subtab[data-sp=tools]').click();
  await expect(card(page, 'voice_in')).toBeHidden();
  await expect(card(page, 'voice_out')).toBeHidden();
  await expect(card(page, 'search')).toBeVisible();
  await page.locator('.subtab[data-sp=connectors]').click();
  await expect(page.locator('#tgReady')).toContainText('Reads text and photos');
});

test('no answer at all: it says so, and a busy device is asked again', async ({ page }) => {
  await useState(page, 'own');
  let n = 0;
  await page.route('**/api/abilities', (r) => (++n === 1 ? r.fulfill({ status: 500, body: '' }) : r.fulfill({ json: ABILITIES.own })));
  await seedToken(page);
  await openApp(page);
  await goPage(page, 'assistant');
  await expect(page.locator('#abmsg')).toHaveText("Couldn't load what the assistant can do. Trying again.");
  await page.locator('.subtab[data-sp=llm]').click();
  await page.locator('.subtab[data-sp=tools]').click();
  await expect(page.locator('#abmsg')).toBeHidden();
  await expect(card(page, 'image').locator('[data-ab-price]')).toBeVisible();
});

test('nothing on the page still says Tools for this place, and search finds what moved', async ({ page }) => {
  await open(page, 'own', ABILITIES.own);
  const words = await page.evaluate(async () => (await (await fetch('/app.js')).text()) + document.documentElement.innerHTML);
  expect(words).not.toMatch(/Assistant (>|→|&gt;) Tools/);
  for (const q of ['tavily', 'dictation', 'voice', 'pictures', 'web search', 'tools']) {
    expect(await page.evaluate((x) => searchIndexStatic(x).map((h) => h.label), q), q).toContain('Abilities');
  }
});

// A picture made in the web chat of a Virtual Nimbus: on the reply, and again after a reload.
const PNG = Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==', 'base64');
test('a picture in the chat is drawn from its file, with the token in the header, for the five picture types alone', async ({ page }) => {
  const asked = [], row = (id, file, text) => ({ id, session: 'web', channel: 'web', kind: 'message', role: 'assistant', text, tags: '', file });
  await useState(page, 'hosted');
  await page.route('**/api/mem/episodic?*', (r) => r.fulfill({ json: { total: 6, indexComplete: true, olderExists: false, messages: [
    row('m6', 'images/garden.jpg', 'Here it is.'), row('m5', 'images/a b.webp', ''), row('m4', 'images/evil.svg', 'four'),
    row('m3', 'notes/x.png', 'three'), row('m2', 'images/../x.png', 'two'), row('m1', 'images/gone.png', 'one')] } }));
  await page.route('**/api/files/dl?*', (r) => {
    const u = new URL(r.request().url());
    asked.push([u.searchParams.get('project'), u.searchParams.get('name'), u.searchParams.has('t'), !!r.request().headers()['x-nimbus-token']]);
    return u.searchParams.get('name') === 'gone.png' ? r.fulfill({ status: 404, body: '' }) : r.fulfill({ contentType: 'image/png', body: PNG });
  });
  await seedToken(page);
  await openApp(page);
  await show(page, 'chat');
  await page.locator('#chatLog').evaluate((l) => { l.scrollTop = 0; });   // the oldest one is asked for once it is in view
  await expect(page.locator('#chatLog img.cpic')).toHaveCount(2);
  for (const i of [0, 1]) await expect.poll(() => page.locator('#chatLog img.cpic').nth(i).evaluate((e) => e.src.startsWith('blob:') && e.naturalWidth)).toBe(1);
  await expect(page.locator('#chatLog')).toContainText("Couldn't load the picture. It is under Library > Files if it is still there.");
  expect(asked.map((a) => a.join()).sort()).toEqual(['images,a b.webp,false,true', 'images,garden.jpg,false,true', 'images,gone.png,false,true']);
  const before = asked.length;
  await page.evaluate(() => loadChatHistory());               // a redraw does not fetch them again
  await page.waitForTimeout(1500);
  expect(asked.slice(before).filter((a) => a[1] !== 'gone.png')).toEqual([]);
});
test('a reply that is a picture alone shows at once', async ({ page }) => {
  await useState(page, 'hosted');
  await page.route('**/api/files/dl?*', (r) => r.fulfill({ contentType: 'image/png', body: PNG }));
  await page.route('**/api/chat*', (r) => {
    if (r.request().method() === 'POST') return r.fulfill({ json: { ok: true, turn: 7 } });
    return r.fulfill({ json: r.request().url().includes('turn=7') ? { reply: '', file: 'images/new.png', done: true } : { async: 0 } });
  });
  await seedToken(page);
  await openApp(page);
  await show(page, 'chat');
  await page.locator('#chatInput').fill('Draw a cloud');
  await page.locator('#chatSend').click();
  await expect(page.locator('#chatLog img.cpic[data-name="new.png"]')).toBeVisible();
});

// Cumulo's list may leave an ability out for a key (E2-ABL1, state "not_offered"), and a later version may know a state
// this page does not: a card is never without a word.
test('an ability Cumulo does not offer for this key says so and names what would do it', async ({ page }) => {
  await useState(page, 'cumulo');
  const all = structuredClone(ABILITIES.cumulo), of = (id) => all.abilities.find((a) => a.id === id);
  const none = (id, state) => Object.assign(of(id), { state, now: '', price: '' }, of(id).choices ? { choices: of(id).choices.map((c) => ({ ...c, ok: false })) } : {});
  for (const id of ['search', 'image', 'voice_in', 'voice_out', 'photos']) none(id, 'not_offered');
  none('memory', 'a state of a later version');
  await page.route('**/api/abilities', (r) => r.fulfill({ json: all }));
  await seedToken(page);
  await openApp(page);
  await show(page, 'assistant-tools', false);
  for (const id of ['search', 'image', 'voice_in', 'voice_out']) await expect(card(page, id).locator('.abst')).toHaveText('Cumulo doesn\'t offer this for your key yet. An OpenAI key under AI can do it.');
  await expect(card(page, 'photos').locator('.abst')).toHaveText('Cumulo doesn\'t offer this for your key yet.');
  await expect(card(page, 'memory').locator('.abst')).toHaveText('Can\'t do this right now.');
  await expect(page.locator('#searchBy option[value=cumulo]')).toHaveText('Cumulo Nimbus - not available');
  await card(page, 'search').locator('.abst a').click();
  await expect(page.locator('#subpane-llm')).toBeVisible();
});

test('Web search off: the line says what it does not stop', async ({ page }) => {
  await useState(page, 'off');
  const off = structuredClone(ABILITIES.own); Object.assign(off.abilities.find((a) => a.id === 'search'), { on: false, state: 'off', now: '' });
  let is = off;
  await page.route('**/api/abilities', (r) => r.fulfill({ json: is }));
  await seedToken(page);
  await openApp(page);
  await show(page, 'assistant-tools', false);
  await expect(card(page, 'search').locator('.abst')).toHaveText('Sub-agents can still search the web.');
  await expect(card(page, 'image').locator('.abst')).toBeHidden();
  is = ABILITIES.own;
  await page.evaluate(() => loadAbilities(true));
  await expect(card(page, 'search').locator('.abst')).toBeHidden();
});

test('an answer that comes late undoes nothing: not a Save elsewhere, not a switch pressed meanwhile', async ({ page }) => {
  const held = [];
  let hold = true, noOrch = false, on = true;
  await useState(page, 'own');
  await page.route('**/api/abilities', (r) => {
    const a = structuredClone(ABILITIES.own); a.abilities.find((x) => x.id === 'image').on = on;
    return hold ? held.push(() => r.fulfill({ json: a })) : r.fulfill({ json: a });
  });
  await page.route('**/api/orch', (r) => {
    if (r.request().method() === 'POST') { if (/imageOn=0/.test(r.request().postData())) on = false; return r.fulfill({ json: { ok: true } }); }
    return noOrch ? r.fulfill({ status: 503, body: '' }) : r.fallback();      // no new answer: the page has its last one alone
  });
  await seedToken(page);
  await openApp(page);
  await goPage(page, 'assistant');
  await expect.poll(() => held.length).toBe(1);
  await page.locator('.subtab[data-sp=safety]').click();
  const box = page.locator('#modInbound'), was = await box.isChecked();
  noOrch = true;
  await box.click();
  await page.locator('#modSave').click();
  await expect(page.locator('#modmsg')).toHaveText('Saved.');
  held.shift()();                                          // it left before the Save: the page asks again
  await expect.poll(() => held.length).toBe(1);
  held.shift()();
  await expect(page.locator('#searchBy')).toHaveJSProperty('disabled', false);
  await expect(box).toBeChecked({ checked: !was });
  await page.locator('.subtab[data-sp=tools]').click();      // a read leaves with the picture switch still on
  await expect.poll(() => held.length).toBe(1);
  await page.locator('#imageOn').click();
  await expect.poll(() => on).toBe(false);
  held.shift()();
  await page.waitForTimeout(300);
  await expect(page.locator('#imageOn')).not.toBeChecked();
  hold = false;
  held.splice(0).forEach((f) => f());
  await page.waitForTimeout(500);
  await expect(page.locator('#imageOn')).not.toBeChecked();
});
