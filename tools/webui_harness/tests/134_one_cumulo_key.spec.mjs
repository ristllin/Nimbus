// Lane E2-PAGE2: with one Cumulo key and no other the page promises only what that key does. The check of 28 Dec 2026
// found a moderation it cannot run (every message of an approved guest was refused), sub-agents that "can still search",
// a voice step that was never shown, and the advice to add a Cumulo key to a person who had one.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { STATES, useState, show, withKeys } from './_states.mjs';

test.beforeEach(async ({ page }) => { await page.addInitScript(() => { try { localStorage.clear(); } catch (e) { /* a frame without storage */ } }); });
const start = async (page, state, routes = {}) => {
  const sent = [];
  await seedToken(page); await useState(page, state);
  await page.route('**/api/**', (r) => {
    const q = r.request(), key = `${q.method()} ${new URL(q.url()).pathname}`;
    if (q.method() !== 'GET') sent.push(`${key} ${q.postData() || ''}`.trim());
    return routes[key] ? r.fulfill(routes[key]) : q.method() === 'GET' ? r.fallback() : r.fulfill({ json: { ok: true } });
  });
  await openApp(page);
  return sent;
};
const ability = (id, over) => ({ json: { abilities: [{ id, on: true, by: 'auto', now: '', state: 'ok', price: '', choices: [], ...over }] } });

const NEEDS = 'This check needs a Mistral key. Add one under AI first.';
test('moderation: the page says which key the checks need, and a refusal stands beside the button', async ({ page }) => {
  await start(page, withKeys('cumulo', ['cumulo']), { 'POST /api/orch': { status: 400, json: { ok: false, error: NEEDS } } });
  await show(page, 'assistant-safety');
  const sec = page.locator('#subpane-safety .sec', { has: page.locator('#modInbound') });
  await expect(sec).toContainText('Both need a Mistral key; a Cumulo key alone cannot run them.');
  await expect(sec).not.toContainText('Cumulo moderation');
  await expect(page.locator('#modKey')).toHaveText('');
  await page.locator('#modInbound').check();
  await page.locator('#modSave').click();
  await expect(page.locator('#modmsg')).toHaveText(NEEDS);
});
for (const [keys, on, words] of [
  [['cumulo'], { modInbound: 1 }, 'There is no Mistral key, so the checks that are on cannot run. Messages from guests and users get no answer. Add a Mistral key under AI, or switch them off.'],
  [['cumulo'], { modOutbound: 1 }, 'There is no Mistral key, so the checks that are on cannot run. Add a Mistral key under AI, or switch them off.'],
  [['cumulo', 'mistral'], { modInbound: 1, modOutbound: 1 }, ''],
]) test(`moderation that is on: ${keys} ${Object.keys(on)}`, async ({ page }) => {
  await start(page, withKeys('cumulo', keys, on)); await show(page, 'assistant-safety');
  await expect(page.locator('#modInbound')).toBeChecked({ checked: !!on.modInbound });
  await expect(page.locator('#modKey')).toHaveText(words);
});

for (const [key, can] of [['cumulo', false], ['zai', false], ['openai', true], ['anthropic', true], ['mistral', true]]) {
  test(`web search off, only a key of ${key}: sub-agents ${can ? 'can' : 'cannot'} still search`, async ({ page }) => {
    await start(page, withKeys('cumulo', [key]), { 'GET /api/abilities': ability('search', { on: false, state: 'off', onField: 'searchOn', byField: 'searchBy' }) });
    await show(page, 'assistant-tools');
    await expect(page.locator('#searchOn')).not.toBeChecked();
    await expect(page.locator('[data-ab=search] .abst')).toHaveText(can ? 'Sub-agents can still search the web.' : '');
  });
}

for (const [what, keys, locked, words] of [
  ['a Cumulo key is here, the memories are of another', ['cumulo'], true, 'The stored memories need the kind of key they were made with. They are under Library.'],
  ['a key that makes no memories, and stored ones', ['anthropic'], true, 'The stored memories need the kind of key they were made with. They are under Library.'],
  ['a key that makes no memories, and none stored', ['anthropic'], false, 'Nothing can do this yet. Add a Cumulo key or an OpenAI key under AI.'],
]) test(`the Memory card: ${what}`, async ({ page }) => {
  await start(page, withKeys('cumulo', keys), { 'GET /api/abilities': ability('memory', { state: 'no_key' }),
    'GET /api/mem/stats': { json: { ...STATES.paused.api['/api/mem/stats'], embedLocked: locked, sdPresent: true, sdMissing: false, flashFull: false } } });
  await page.evaluate(() => loadMemStats());
  await show(page, 'assistant-tools');
  await page.evaluate(() => _abLines());
  await expect(page.locator('[data-ab=memory] .abst')).toHaveText(words);
});

for (const [slug, name] of [['cumulo', 'Cumulo Nimbus'], ['mistral', 'Mistral'], ['openai', 'OpenAI']]) {
  test(`first setup: the voice step is there with only a key of ${name}, and saves it`, async ({ page }) => {
    const sent = await start(page, withKeys('cumulo', [slug]), { 'GET /api/state': { json: { ...STATES.cumulo.api['/api/state'], needsOnboarding: true, provVerified: true, sta: true, mode: 1 } } });
    await page.goto('/?onboard=telegram');
    await expect(page.locator('#onbTitle')).toHaveText('Telegram');
    await page.locator('#onbSkip').click();
    await expect(page.locator('#onbTitle')).toHaveText('Voice');
    await expect(page.locator('#onb_stt')).toHaveText(name); await expect(page.locator('#onb_tts')).toHaveText(name);
    await page.locator('#onb_voicesave').click();
    await expect(page.locator('#onb_voicemsg')).toHaveText('Saved ✓');
    const body = sent.find((s) => /^POST \/api\/orch .*sttProv/s.test(s));
    expect(body).toContain(slug);
  });
}
test('first setup: without a key that can speak or listen there is no voice step', async ({ page }) => {
  await start(page, withKeys('cumulo', ['anthropic']), { 'GET /api/state': { json: { ...STATES.cumulo.api['/api/state'], needsOnboarding: true, provVerified: true, sta: true, mode: 1 } } });
  await page.goto('/?onboard=telegram');
  await page.locator('#onbSkip').click();
  await expect(page.locator('#onbTitle')).toHaveText('How it should behave');
});

// An upload that is refused: the server's own sentence when there is one (a hosted Nimbus names its limit), else the page's.
const LIMIT = 'This file is larger than 2 MB, the most a Virtual Nimbus takes at once. Send a smaller one.';
for (const [what, answer, words] of [
  ['with a sentence', { status: 413, json: { error: 'too_large', message: LIMIT } }, LIMIT],
  ['with a word for a machine', { status: 413, json: { error: 'too_large' } }, ''],
  ['with a page of the way there', { status: 413, contentType: 'text/html', body: '<html><h1>413 Request Entity Too Large</h1></html>' }, ''],
]) test(`hosted: an upload refused ${what}`, async ({ page }) => {
  await start(page, 'hosted', { 'POST /api/files/upload': answer });
  const file = { name: 'plan.pdf', mimeType: 'application/pdf', buffer: Buffer.from('%PDF-1.4 example') };
  await show(page, 'chat');
  await page.locator('#chatFile').setInputFiles(file);
  await expect(page.locator('#chatUpMsg')).toContainText(words || "Couldn't attach plan.pdf. Try again, or try a smaller file.");
  await expect(page.locator('#chatUpMsg')).not.toContainText(/too_large|html/);
  await show(page, 'memory');
  await page.locator('#upFile').setInputFiles(file); await page.locator('#upBtn').click();
  await expect(page.locator('#upMsg')).toContainText(words || 'Upload failed (413) - check the file and try again.');
  await expect(page.locator('#upMsg')).not.toContainText(/too_large|html/);
});
