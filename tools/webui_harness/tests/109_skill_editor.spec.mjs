// Lane E2-UI1 rework (review of f0d78cabb, group B): the skill editor never loses or
// misplaces text. Opening another skill while the editor holds unsaved changes asks first
// (the page's own confirm) and does nothing on No; Save writes to the skill that is loaded,
// shown beside it ("Saving to: <id>"), never to a search word typed in the field; Enter
// with the list open and nothing highlighted opens the first option; a reply for a skill
// no longer asked for is dropped; the list is re-read on focus once it is a few seconds
// old; the list and the cards have accessible names.
import { test, expect } from '@playwright/test';
import { seedToken, openApp } from './_helpers.mjs';
import { TOOLS } from '../fixtures.mjs';

const SHOT_DIR = process.env.SHOT_DIR || 'screenshots';
const SKILLS = [
  { id: 'trip-planner', title: 'Trip planner', desc: 'read before planning a journey', source: 'sd', origin: 'user', rev: 1 },
  { id: 'plant-care', title: 'Plant care', desc: 'read before advice on a houseplant', source: 'sd', origin: 'user', rev: 1 },
  { id: 'notes', title: 'Notes', desc: 'read before keeping notes', source: 'sd', origin: 'user', rev: 1 },
];
const MD = (id) => `---\ntitle: ${id}\n---\nBody of ${id}.`;
const json = (b) => ({ status: 200, contentType: 'application/json', body: JSON.stringify(b) });

async function open(page, { delay = {} } = {}) {
  const st = { saves: [], lists: 0 };
  await page.route('**/api/skills/list', (r) => { st.lists++; return r.fulfill(json({ sd: true, auto: false, skills: SKILLS })); });
  await page.route('**/api/skills/get**', async (r) => {
    const id = new URL(r.request().url()).searchParams.get('id');
    if (delay[id]) await delay[id];
    if (!SKILLS.some((s) => s.id === id)) return r.fulfill({ status: 404, contentType: 'application/json', body: '{"error":"not found"}' });
    return r.fulfill(json({ id, source: 'sd', md: MD(id) }));
  });
  await page.route('**/api/skills/save', (r) => {
    const f = Object.fromEntries(new URLSearchParams(r.request().postData() || ''));
    st.saves.push(r.request().postData() || '');
    return r.fulfill(json({ ok: true, rev: 2 }));
  });
  const rows = SKILLS.map((s) => ({ group: 'skill', name: 'skill:' + s.id, description: s.title, rides_loop: false }));
  await page.route('**/api/tools', (r) => r.fulfill(json({ ...TOOLS, tools: [...TOOLS.tools, ...rows] })));
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=skills]').click();
  await expect(page.locator('#skList')).toContainText('trip-planner');
  return st;
}
async function loadVia(page, id) {
  await page.locator('#skId').click();
  await page.locator('#skDrop [role=option]', { hasText: id }).click();
  await expect(page.locator('#skMd')).toHaveValue(MD(id));
}

test('opening another skill over unsaved changes asks first; No keeps the text, Yes opens it', async ({ page }, ti) => {
  await open(page);
  await loadVia(page, 'trip-planner');
  await page.locator('#skMd').fill('my unsaved edit');
  const card = page.locator('#skillspanel button.skcard', { hasText: 'plant-care' });
  await card.click();
  await expect(page.locator('#modalOv.show')).toBeVisible();
  await expect(page.locator('#modalBody')).toContainText('Your unsaved changes to "trip-planner" are lost.');
  await page.screenshot({ path: `${SHOT_DIR}/ui1-confirm-discard-${ti.project.name}.png` });
  await page.locator('#modalCancel').click();
  await expect(page.locator('#skMd')).toHaveValue('my unsaved edit');
  await expect(page.locator('#skTo')).toHaveText('Saving to: trip-planner');
  // The list, Enter and Load ask the same way.
  await page.locator('#skId').fill('plant');
  await page.keyboard.press('Enter');
  await expect(page.locator('#modalOv.show')).toBeVisible();
  await page.locator('#modalOk').click();
  await expect(page.locator('#skMd')).toHaveValue(MD('plant-care'));
  // Unchanged text opens without a question.
  await card.click();
  await expect(page.locator('#modalOv.show')).toHaveCount(0);
});

test('Save writes to the loaded skill, shown beside it; a different name in the field makes Save ask', async ({ page }, ti) => {
  const st = await open(page);
  await loadVia(page, 'trip-planner');
  await expect(page.locator('#skTo')).toHaveText('Saving to: trip-planner');
  await page.locator('#skMd').fill('edited body');
  await page.screenshot({ path: `${SHOT_DIR}/ui1-saving-to-${ti.project.name}.png` });
  await page.locator('#skId').fill('notes');   // a search word that is also another skill's id
  await page.keyboard.press('Escape');
  await expect(page.locator('#skTo')).toHaveText('Save asks: "trip-planner" or "notes"');
  await page.locator('#skSave').click();
  await expect(page.locator('#modalBody')).toContainText('saving there replaces that skill');
  await expect(page.locator('#modalOk')).toHaveText('Replace "notes"');
  expect(st.saves.length).toBe(0);                // nothing written before the answer
  await page.locator('#modalCancel').click();     // "Save to trip-planner"
  await expect(page.locator('#skMsg')).toContainText('Saved to trip-planner');
  expect(st.saves.at(-1)).toContain('name="id"\r\n\r\ntrip-planner');
  // A new skill: type an id that does not exist and load it; the target follows.
  await page.locator('#skId').fill('brand-new');
  await page.locator('#skLoad').click();
  await expect(page.locator('#skMsg')).toHaveText('Not found - Save creates it');
  await expect(page.locator('#skTo')).toHaveText('Saving to: brand-new');
});

test('ui2-2: a typed new id after a load asks which skill Save writes, and Create makes it', async ({ page }, ti) => {
  const st = await open(page);
  await loadVia(page, 'trip-planner');
  await page.locator('#skId').fill('packing-list');
  await page.keyboard.press('Escape');
  await page.locator('#skMd').fill('Pack light.');
  await page.locator('#skSave').click();
  await expect(page.locator('#modalOv.show')).toBeVisible();
  await expect(page.locator('#modalBody')).toContainText('"trip-planner" is open in the editor. "packing-list" is the name in the field: saving there creates it.');
  await expect(page.locator('#modalOk')).toHaveText('Create "packing-list"');
  await expect(page.locator('#modalCancel')).toHaveText('Save to "trip-planner"');
  await page.screenshot({ path: `${SHOT_DIR}/ui1-save-which-${ti.project.name}.png` });
  expect(st.saves.length).toBe(0);
  await page.keyboard.press('Escape');             // no answer: nothing is written
  await expect(page.locator('#modalOv.show')).toHaveCount(0);
  expect(st.saves.length).toBe(0);
  await page.locator('#skSave').click();
  await page.locator('#modalOk').click();
  await expect(page.locator('#skMsg')).toContainText('Saved to packing-list');
  expect(st.saves.at(-1)).toContain('name="id"\r\n\r\npacking-list');
  await expect(page.locator('#skTo')).toHaveText('Saving to: packing-list');
});

test('a load that fails for another reason than not-found changes neither the editor nor the target', async ({ page }) => {
  await open(page);
  await page.route('**/api/skills/get?id=plant-care', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"x"}' }));
  await loadVia(page, 'trip-planner');
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await expect(page.locator('#skMsg')).toHaveText('Could not load "plant-care" - try again.');
  await expect(page.locator('#skMd')).toHaveValue(MD('trip-planner'));
  await expect(page.locator('#skTo')).toContainText('trip-planner');
});

test('a busy retry goes through the same gate and a newer open cancels it', async ({ page }) => {
  await page.clock.install();
  await open(page);
  let busy = 1;   // busy once, then it answers
  await page.route('**/api/skills/get?id=plant-care', (r) => (busy-- > 0
    ? r.fulfill({ status: 503, contentType: 'application/json', headers: { 'Retry-After': '2' }, body: '{"error":"busy"}' }) : r.fallback()));
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await page.locator('#skillspanel button.skcard', { hasText: 'notes' }).click();
  await expect(page.locator('#skMd')).toHaveValue(MD('notes'));
  await page.locator('#skMd').fill('editing notes');
  await page.clock.runFor(5_000);
  await expect(page.locator('#modalOv.show')).toHaveCount(0);
  await expect(page.locator('#skMd')).toHaveValue('editing notes');
  await expect(page.locator('#skTo')).toHaveText('Saving to: notes');
});

test('ui2-4: a Save answered after a newer load does not move the target', async ({ page }) => {
  let relB, relSave;
  const slowB = new Promise((res) => { relB = res; });
  const slowSave = new Promise((res) => { relSave = res; });
  const st = await open(page);
  await loadVia(page, 'trip-planner');
  await page.route('**/api/skills/get?id=plant-care', async (r) => { await slowB; return r.fallback(); });
  await page.route('**/api/skills/save', async (r) => { await slowSave; return r.fallback(); });
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await page.locator('#skSave').click();
  await page.locator('#modalCancel').click();      // the field shows plant-care: save to trip-planner
  relB();
  await expect(page.locator('#skMd')).toHaveValue(MD('plant-care'));
  relSave();
  await expect(page.locator('#skMsg')).toContainText('Saved to trip-planner');
  await expect(page.locator('#skTo')).toHaveText('Saving to: plant-care');
});

test('ui2-8: Enter after Escape reopens the list when something matches', async ({ page }) => {
  await open(page);
  let gets = 0;
  page.on('request', (r) => { if (r.url().includes('/api/skills/get')) gets++; });
  await page.locator('#skId').click();
  await page.locator('#skId').fill('plan');
  await page.keyboard.press('Escape');
  await page.keyboard.press('Enter');
  await expect(page.locator('#skDrop')).toBeVisible();
  expect(gets).toBe(0);
  await page.keyboard.press('Escape');
  await page.locator('#skId').fill('zzz-none');
  await page.keyboard.press('Enter');
  await expect(page.locator('#skMsg')).toHaveText('Not found - Save creates it');
});

test('Enter with the list open and nothing highlighted opens the first option', async ({ page }) => {
  await open(page);
  await page.locator('#skId').click();
  await page.locator('#skId').fill('plan');
  await page.keyboard.press('Enter');
  await expect(page.locator('#skId')).toHaveValue('trip-planner');
  await expect(page.locator('#skMd')).toHaveValue(MD('trip-planner'));
});

test('a reply for a skill no longer asked for is dropped', async ({ page }) => {
  let releaseA;
  const slowA = new Promise((res) => { releaseA = res; });
  await open(page, { delay: { 'trip-planner': slowA } });
  await page.locator('#skillspanel button.skcard', { hasText: 'trip-planner' }).click();
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await expect(page.locator('#skMd')).toHaveValue(MD('plant-care'));
  releaseA();
  await page.waitForTimeout(400);
  await expect(page.locator('#skMd')).toHaveValue(MD('plant-care'));
  await expect(page.locator('#skTo')).toHaveText('Saving to: plant-care');
});

test('the list is re-read on focus once it is over 5 s old, not on every focus', async ({ page }) => {
  await page.clock.install();
  const st = await open(page);
  const n0 = st.lists;
  await page.locator('#skId').focus();
  await page.locator('#skStat').click();
  await page.locator('#skId').focus();
  expect(st.lists).toBe(n0);
  await page.clock.runFor(6_000);
  await page.locator('#skStat').click();
  await page.locator('#skId').focus();
  await expect.poll(() => st.lists).toBe(n0 + 1);
});

test('the list and the cards have accessible names', async ({ page }) => {
  await open(page);
  await expect(page.locator('#skDrop')).toHaveAttribute('aria-label', 'Skills');
  await expect(page.getByRole('button', { name: 'plant-care Plant care', exact: true })).toHaveCount(1);
});
