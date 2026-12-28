// Lane E2-PAGE2 (ruling 712): the list of voices follows who really speaks. Over a Cumulo key that is OpenAI until its
// speech ends on 6 Jan 2027 and Mistral after it, with no new version in between; a list of the wrong one offers voices
// that are refused or never heard. The voice_out card of GET /api/abilities says whose they are ("voices").
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { ABILITIES } from '../fixtures.mjs';
import { STATES, useState, show, withKeys } from './_states.mjs';

const OPENAI = [{ value: 'alloy', label: 'Alloy - neutral' }, { value: 'nova', label: 'Nova - female' }, { value: 'sage', label: 'Sage - calm' }];
const MISTRAL = [{ value: 'en_paul_neutral', label: 'Paul (male, US) - neutral', name: 'Paul', gender: 'male', lang: 'US', emotion: 'neutral' },
  { value: 'en_paul_happy', label: 'Paul (male, US) - happy', name: 'Paul', gender: 'male', lang: 'US', emotion: 'happy' },
  { value: 'gb_jane_neutral', label: 'Jane (female, UK) - neutral', name: 'Jane', gender: 'female', lang: 'UK', emotion: 'neutral' }];
// The card of the recorded answer, with nobody's voices named but by the test.
const card = (over) => ({ ...ABILITIES.cumulo, abilities: ABILITIES.cumulo.abilities.map(({ voices, ...a }) => a.id === 'voice_out' ? { ...a, now: 'cumulo', by: 'cumulo', state: 'ok', ...over } : a) });

test.beforeEach(async ({ page }) => { await page.addInitScript(() => { try { localStorage.clear(); } catch (e) { /* a frame without storage */ } }); });
// A Nimbus with only a Cumulo key. `is` is what the card says and may change while the page is open; `asked` collects the
// lists the page asked for, `sent` what it saved. A hosted instance has no list of its own and answers [].
const start = async (page, host, is, ttsVoice = '') => {
  const asked = [], sent = [], st = withKeys('cumulo', ['cumulo'], { ttsVoice, ttsOn: true });
  await seedToken(page);
  await useState(page, host === 'hosted' ? { ...st, hosted: true } : st);
  await page.route('**/api/abilities', (r) => r.fulfill({ json: card(is) }));
  await page.route('**/api/voices**', (r) => { const p = new URL(r.request().url()).searchParams.get('provider'); asked.push(p);
    return r.fulfill({ json: host === 'hosted' ? [] : p === 'mistral' ? MISTRAL : p === 'openai' ? OPENAI : [] }); });
  await page.route('**/api/orch', (r) => { if (r.request().method() === 'GET') return r.fallback(); sent.push(r.request().postData()); return r.fulfill({ json: { ok: true } }); });
  await openApp(page); await show(page, 'assistant-tools');
  await page.locator('[data-ab=voice_out]').evaluate((c) => c.querySelectorAll('details').forEach((d) => { d.open = true; }));
  return { asked, sent };
};
const options = (page, id) => page.locator(`#${id} option`).evaluateAll((o) => o.map((x) => x.value));

for (const host of ['device', 'hosted']) {
  test(`${host}: Cumulo speaks with Mistral's voices: those are offered, and one that is picked is saved`, async ({ page }) => {
    const { asked, sent } = await start(page, host, { voices: 'mistral' });
    await expect(page.locator('#vPersona')).toBeVisible();
    await expect(page.locator('#ttsVoice')).toBeHidden();
    expect([...new Set(asked)]).toEqual(['mistral']);
    expect(await options(page, 'vGender')).toEqual(['male', 'female']);
    await expect(page.locator('#voiceHint')).toHaveText('Cumulo Nimbus voices: pick gender, then persona, then emotion.');
    await page.locator('#vGender').selectOption('female');
    await expect.poll(() => sent).toEqual(['ttsVoice=gb_jane_neutral']);
  });
  for (const [what, is] of [['OpenAI\'s voices', { voices: 'openai' }], ['voices nobody named (an earlier version)', {}]]) {
    test(`${host}: Cumulo speaks with ${what}: the flat list`, async ({ page }) => {
      const { asked, sent } = await start(page, host, is);
      await expect(page.locator('#ttsVoice')).toBeVisible();
      await expect(page.locator('#vPersona')).toBeHidden();
      expect([...new Set(asked)]).toEqual(['openai']);
      expect(await options(page, 'ttsVoice')).toEqual(host === 'hosted' ? ['alloy', 'nova', 'onyx'] : ['alloy', 'nova', 'sage']);
      await page.locator('#ttsVoice').selectOption('nova');
      await expect.poll(() => sent).toEqual(['ttsVoice=nova']);
    });
  }
  test(`${host}: Cumulo changes from one to the other while the page is open, and back`, async ({ page }) => {
    const is = { voices: 'openai' };
    const { asked, sent } = await start(page, host, is, 'nova');
    await expect(page.locator('#ttsVoice')).toHaveValue('nova');
    const again = async () => { await show(page, 'home'); await show(page, 'assistant-tools'); };
    is.voices = 'mistral'; await again();
    await expect(page.locator('#vPersona')).toBeVisible();
    await expect(page.locator('#vPersona')).toHaveValue('Paul');      // the voice that is stored is not Mistral's: its first one
    delete is.voices; is.state = 'paused'; await again();             // nobody can speak for a moment: the list stays
    await page.waitForTimeout(600);
    await expect(page.locator('#vPersona')).toBeVisible();
    is.voices = 'openai'; is.state = 'ok'; await again();
    await expect(page.locator('#ttsVoice')).toBeVisible();
    await expect(page.locator('#ttsVoice')).toHaveValue('nova');
    expect(asked).toEqual(['openai', 'mistral', 'openai']);           // each list once: a read of the state builds nothing anew
    expect(sent).toEqual([]);                                         // and a page that is opened changes no voice
  });
}
test('without a Cumulo key the line says so, whoever would speak', async ({ page }) => {
  await start(page, 'device', { voices: 'mistral' });
  await page.evaluate(() => fillVoices('cumulo', '', false, 'mistral'));
  await expect(page.locator('#voiceHint')).toHaveText('Needs a Cumulo key to use this.');
});
test('hosted, an own Mistral key: nothing says that the list is live', async ({ page }) => {
  await seedToken(page); await useState(page, { ...withKeys('mistral', ['mistral']), hosted: true });
  await page.route('**/api/voices**', (r) => r.fulfill({ json: [] }));
  await openApp(page); await show(page, 'assistant-tools');
  await expect(page.locator('#voiceHint')).toHaveText('Mistral voices: pick gender, then persona, then emotion.');
});
