// Lane E2-UI1 (third read of fc4bb0bdd): the skill editor has ONE target, the opened skill,
// named beside its buttons ("Editing: <id>"). The Skill field only finds and opens; it
// never decides where Save or Delete write. A new skill is made only by New, which asks
// for the id (the device's rule: letters in either case, digits, - and _, up to 23) and
// whether to start from the template or from the editor's text. A load that fails changes
// nothing; "No skill named" is said only when the device's list lacks the id. Opening
// another skill over unsaved changes asks first. The page's modal settles a dialog still
// open before it shows another. One case per row of the review's table.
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
const idOf = (post) => (post.match(/name="id"\r\n\r\n([^\r]*)/) || [])[1];

async function open(page, { delay = {} } = {}) {
  const st = { saves: [], dels: [], lists: 0 };
  await page.route('**/api/skills/list', (r) => { st.lists++; return r.fulfill(json({ sd: true, auto: false, skills: SKILLS })); });
  await page.route('**/api/skills/get**', async (r) => {
    const id = new URL(r.request().url()).searchParams.get('id');
    if (delay[id]) await delay[id];
    if (!SKILLS.some((s) => s.id === id)) return r.fulfill({ status: 404, contentType: 'application/json', body: '{"error":"not found"}' });
    return r.fulfill(json({ id, source: 'sd', md: MD(id) }));
  });
  await page.route('**/api/skills/save', (r) => { st.saves.push(r.request().postData() || ''); return r.fulfill(json({ ok: true, rev: 2 })); });
  await page.route('**/api/skills/delete', (r) => { st.dels.push(r.request().postData() || ''); return r.fulfill(json({ ok: true })); });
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
const modal = (page) => page.locator('#modalOv.show');

test('nothing opened: Save and Delete do nothing and say how to start', async ({ page }) => {
  const st = await open(page);
  await page.locator('#skId').fill('trip-planner');
  await page.keyboard.press('Escape');
  await page.locator('#skSave').click();
  await expect(page.locator('#skMsg')).toHaveText('Open a skill or create a new one first.');
  await page.locator('#skDel').click();
  await expect(page.locator('#skMsg')).toHaveText('Open a skill or create a new one first.');
  await expect(modal(page)).toHaveCount(0);
  expect(st.saves.length + st.dels.length).toBe(0);
  await expect(page.locator('#skTo')).toHaveText('');
});

test('opened skill + other text in the field: Save writes the opened skill, with no question', async ({ page }, ti) => {
  const st = await open(page);
  await loadVia(page, 'trip-planner');
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
  await page.locator('#skMd').fill('edited body');
  await page.locator('#skId').fill('Packing List');   // anything at all: a search word, a capital, a space
  await page.keyboard.press('Escape');
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
  await page.screenshot({ path: `${SHOT_DIR}/ui1-editing-${ti.project.name}.png` });
  await page.locator('#skSave').click();
  await expect(page.locator('#skMsg')).toContainText('Saved');
  await expect(modal(page)).toHaveCount(0);
  expect(st.saves.map(idOf)).toEqual(['trip-planner']);
});

test('New with a valid id starts from the template; capitals are allowed', async ({ page }, ti) => {
  const st = await open(page);
  await page.locator('#skNew').click();
  await expect(modal(page)).toBeVisible();
  await page.locator('#modalInput').fill('Packing-List');
  await expect(page.locator('#modalOk')).toHaveText('Start Empty');
  await expect(page.locator('#modalAlt')).toHaveText('Start From Editor');
  await expect(page.locator('#modalOk')).toBeEnabled();
  await page.screenshot({ path: `${SHOT_DIR}/ui1-new-dialog-${ti.project.name}.png` });
  await page.locator('#modalOk').click();
  await expect(page.locator('#skTo')).toHaveText('Editing: Packing-List');
  await expect(page.locator('#skMd')).toHaveValue(await page.locator('#skMd').getAttribute('placeholder'));
  await page.locator('#skSave').click();
  await expect.poll(() => st.saves.map(idOf)).toEqual(['Packing-List']);
});

test('New with an invalid id cannot start', async ({ page }) => {
  await open(page);
  await page.locator('#skNew').click();
  for (const bad of ['two words', 'x'.repeat(24), 'dot.ted', '']) {
    await page.locator('#modalInput').fill(bad);
    await expect(page.locator('#modalOk')).toBeDisabled();
    await expect(page.locator('#modalAlt')).toBeDisabled();
  }
  await page.locator('#modalCancel').click();
  await expect(page.locator('#skTo')).toHaveText('');
});

test('New with an existing id offers to open it instead', async ({ page }) => {
  await open(page);
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('notes');
  await page.locator('#modalOk').click();
  await expect(page.locator('#modalBody')).toContainText('"notes" already exists. Open it?');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skMd')).toHaveValue(MD('notes'));
  await expect(page.locator('#skTo')).toHaveText('Editing: notes');
});

test('New from the editor keeps the text (a copy) and moves the target only then', async ({ page }) => {
  const st = await open(page);
  await loadVia(page, 'trip-planner');
  await page.locator('#skNew').click();
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');   // the dialog alone changes nothing
  await page.locator('#modalInput').fill('trip-copy');
  await page.locator('#modalAlt').click();
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-copy');
  await expect(page.locator('#skMd')).toHaveValue(MD('trip-planner'));
  await page.locator('#skSave').click();
  await expect.poll(() => st.saves.map(idOf)).toEqual(['trip-copy']);
});

test('Load of an unknown id says so, offers New with the id, and never makes it the target', async ({ page }) => {
  await open(page);
  await loadVia(page, 'trip-planner');
  await page.locator('#skId').fill('brand-new');
  await page.locator('#skLoad').click();
  await expect(page.locator('#skMsg')).toHaveText('No skill named "brand-new".');
  await expect(page.locator('#modalBody')).toContainText('Make a new one?');
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
  await expect(page.locator('#skId')).toHaveValue('trip-planner');
  await page.locator('#modalOk').click();                         // New Skill
  await expect(page.locator('#modalInput')).toHaveValue('brand-new');
  await page.keyboard.press('Escape');
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
});

test('a failed load changes nothing; a 404 for a listed skill is not "not found"', async ({ page }) => {
  await open(page);
  await loadVia(page, 'trip-planner');
  await page.route('**/api/skills/get?id=plant-care', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"x"}' }));
  await page.route('**/api/skills/get?id=notes', (r) => r.fulfill({ status: 404, contentType: 'text/plain', body: 'proxy says no' }));
  for (const id of ['plant-care', 'notes']) {
    await page.locator('#skillspanel button.skcard', { hasText: id }).click();
    await expect(page.locator('#skMsg')).toHaveText(`Could not load "${id}" - try again.`);
    await expect(page.locator('#skMd')).toHaveValue(MD('trip-planner'));
    await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
    await expect(page.locator('#skId')).toHaveValue('trip-planner');
    await expect(modal(page)).toHaveCount(0);
  }
});

test("Delete acts on the opened skill, whatever the field holds", async ({ page }) => {
  const st = await open(page);
  await loadVia(page, 'plant-care');
  await page.locator('#skId').fill('notes');
  await page.keyboard.press('Escape');
  await page.locator('#skDel').click();
  await expect(page.locator('#modalBody')).toContainText('Delete the skill "plant-care"?');
  await page.locator('#modalOk').click();
  await expect.poll(() => st.dels.map(idOf)).toEqual(['plant-care']);
  await expect(page.locator('#skTo')).toHaveText('');
});

test('a double press of Save writes once', async ({ page }) => {
  let rel;
  const slow = new Promise((res) => { rel = res; });
  const st = await open(page);
  await loadVia(page, 'notes');
  await page.route('**/api/skills/save', async (r) => { st.saves.push(r.request().postData() || ''); await slow; return r.fulfill(json({ ok: true, rev: 3 })); });
  await page.locator('#skSave').click();
  await page.locator('#skSave').click();
  await expect(page.locator('#skMsg')).toHaveText('Still saving "notes".');
  rel();
  await expect(page.locator('#skMsg')).toHaveText('Saved "notes" (revision 3)');
  expect(st.saves.length).toBe(1);
});

test('opening another skill over unsaved changes asks first; Cancel keeps the text', async ({ page }, ti) => {
  await open(page);
  await loadVia(page, 'trip-planner');
  await page.locator('#skMd').fill('my unsaved edit');
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await expect(page.locator('#modalBody')).toContainText('Your unsaved changes to "trip-planner" are lost.');
  await page.screenshot({ path: `${SHOT_DIR}/ui1-confirm-discard-${ti.project.name}.png` });
  await page.locator('#modalCancel').click();
  await expect(page.locator('#skMd')).toHaveValue('my unsaved edit');
  await page.locator('#skId').fill('plant');
  await page.keyboard.press('Enter');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skMd')).toHaveValue(MD('plant-care'));
});

test('two dialogs in a row: the first is settled as cancelled, and a later Enter answers nothing', async ({ page }) => {
  const st = await open(page);
  await loadVia(page, 'notes');
  await page.locator('#skDel').click();                                  // dialog 1: delete notes?
  await expect(modal(page)).toBeVisible();
  await page.evaluate(() => { uiConfirm('Second question?'); });          // dialog 2 over it
  await expect(page.locator('#modalBody')).toContainText('Second question?');
  await page.locator('#modalCancel').click();
  await expect(modal(page)).toHaveCount(0);
  await page.locator('#skStat').click();
  await page.keyboard.press('Enter');
  await page.waitForTimeout(300);
  expect(st.dels.length).toBe(0);
});

test('a busy retry opens no dialog and is dropped once the editor changed', async ({ page }) => {
  await page.clock.install();
  await open(page);
  let busy = 1;
  await page.route('**/api/skills/get?id=plant-care', (r) => (busy-- > 0
    ? r.fulfill({ status: 503, contentType: 'application/json', headers: { 'Retry-After': '2' }, body: '{"error":"busy"}' }) : r.fallback()));
  await loadVia(page, 'notes');
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await page.locator('#skMd').fill('typed while it waited');
  await page.clock.runFor(5_000);
  await expect(modal(page)).toHaveCount(0);
  await expect(page.locator('#skMd')).toHaveValue('typed while it waited');
  await expect(page.locator('#skTo')).toHaveText('Editing: notes');
});

test('Enter: the highlighted or first option; after Escape it reopens the list when something matches', async ({ page }) => {
  await open(page);
  await page.locator('#skId').click();
  await page.locator('#skId').fill('plan');
  await page.keyboard.press('Escape');
  await page.keyboard.press('Enter');
  await expect(page.locator('#skDrop')).toBeVisible();
  await page.keyboard.press('Enter');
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
  await expect(page.locator('#skTo')).toHaveText('Editing: plant-care');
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

// ---- Fourth read of 9bf4c7bce ----
// A device's answer for an id it holds under another case (a FAT card matches names without
// regard to case): what the get route does on a card.
async function fatGet(page, { list = 'ok' } = {}) {
  if (list !== 'ok') {
    await page.unroute('**/api/skills/list');
    await page.route('**/api/skills/list', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"x"}' }));
  }
  await page.unroute('**/api/skills/get**');
  await page.route('**/api/skills/get**', (r) => {
    const id = new URL(r.request().url()).searchParams.get('id');
    const s = SKILLS.find((k) => k.id.toLowerCase() === id.toLowerCase());
    if (!s) return r.fulfill({ status: 404, contentType: 'application/json', body: '{"error":"unknown skill id"}' });
    return r.fulfill(json({ id, source: 'sd', md: MD(s.id) }));
  });
}

test('ui4-1: New with an id the card holds under another case asks the device, and opens it', async ({ page }) => {
  const st = await open(page);
  await fatGet(page);
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('Notes');
  await page.locator('#modalOk').click();
  await expect(page.locator('#modalBody')).toContainText('"notes" already exists. Open it?');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skTo')).toHaveText('Editing: notes');
  await expect(page.locator('#skMd')).toHaveValue(MD('notes'));
  expect(st.saves.length).toBe(0);
});

test('ui4-1: New while the list is unavailable still asks the device; no answer changes nothing', async ({ page }) => {
  const st = await open(page);
  await loadVia(page, 'trip-planner');
  await fatGet(page, { list: 'down' });
  await page.evaluate(() => { SKALL = []; });
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('notes');
  await page.locator('#modalOk').click();
  await expect(page.locator('#modalBody')).toContainText('"notes" already exists. Open it?');
  await page.locator('#modalCancel').click();
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
  await page.route('**/api/skills/get?id=draft', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"x"}' }));
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('draft');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skMsg')).toHaveText('Could not check "draft" - try again.');
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
  await expect(page.locator('#skMd')).toHaveValue(MD('trip-planner'));
  await expect(modal(page)).toHaveCount(0);
  expect(st.saves.length).toBe(0);
});

test('ui4-2: the page dialog: Enter on a focused Cancel cancels, Enter on the third button picks it', async ({ page }) => {
  await open(page);
  const r1 = page.evaluate(() => uiConfirm('Erase it?', { ok: 'Erase', danger: true }));
  await expect(modal(page)).toBeVisible();
  await page.keyboard.press('Tab');                                   // from OK, wraps to Cancel
  await expect(page.locator('#modalCancel')).toBeFocused();
  await page.keyboard.press('Enter');
  expect(await r1).toBe(false);
  const r2 = page.evaluate(() => _openModal({ kind: 'prompt', body: 'x', value: 'v', ok: 'One', alt: 'Two' }));
  await page.locator('#modalAlt').focus();
  await page.keyboard.press('Enter');
  expect(await r2).toEqual({ alt: 'v' });
});

test('ui4-2: Delete, Tab to Cancel, Enter deletes nothing', async ({ page }) => {
  const st = await open(page);
  await loadVia(page, 'notes');
  await page.locator('#skDel').click();
  await expect(page.locator('#modalOk')).toBeFocused();
  await page.keyboard.press('Tab');
  await page.keyboard.press('Enter');
  await expect(modal(page)).toHaveCount(0);
  await page.waitForTimeout(300);
  expect(st.dels.length).toBe(0);
  await expect(page.locator('#skTo')).toHaveText('Editing: notes');
});

test('ui4-3: text typed while an open is in flight is kept; the skill does not open', async ({ page }) => {
  let rel;
  const slow = new Promise((res) => { rel = res; });
  await open(page, { delay: { 'plant-care': slow } });
  await loadVia(page, 'trip-planner');
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await page.locator('#skMd').fill('typed while it loaded');
  rel();
  await expect(page.locator('#skMsg')).toHaveText('Did not open "plant-care": the editor changed while it loaded.');
  await expect(page.locator('#skMd')).toHaveValue('typed while it loaded');
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
  await expect(page.locator('#skId')).toHaveValue('trip-planner');
});

test('missed: a load landing behind an open Delete confirm never makes Delete remove another skill', async ({ page }) => {
  let rel;
  const slow = new Promise((res) => { rel = res; });
  const st = await open(page, { delay: { 'plant-care': slow } });
  await loadVia(page, 'trip-planner');
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await page.locator('#skDel').click();
  await expect(page.locator('#modalBody')).toContainText('Delete the skill "trip-planner"?');
  rel();
  await expect(page.locator('#skTo')).toHaveText('Editing: plant-care');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skMsg')).toHaveText('Not deleted: the editor now shows "plant-care".');
  await page.waitForTimeout(300);
  expect(st.dels.length).toBe(0);
});

test('ui5 low: a cancelled Delete drops nothing; a confirmed one removes the skill it named', async ({ page }) => {
  let rel;
  const slow = new Promise((res) => { rel = res; });
  const st = await open(page, { delay: { 'plant-care': slow } });
  await loadVia(page, 'trip-planner');
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await page.locator('#skDel').click();
  await page.locator('#modalCancel').click();
  rel();
  await expect(page.locator('#skTo')).toHaveText('Editing: plant-care');
  await page.locator('#skDel').click();
  await page.locator('#modalOk').click();
  await expect.poll(() => st.dels.map(idOf)).toEqual(['plant-care']);
  await expect(page.locator('#skMsg')).toHaveText('Deleted "plant-care"');
});

test('missed: a press of Save drops a load in flight and saves the skill shown', async ({ page }) => {
  let rel;
  const slow = new Promise((res) => { rel = res; });
  const st = await open(page, { delay: { 'plant-care': slow } });
  await loadVia(page, 'trip-planner');
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await page.locator('#skSave').click();
  rel();
  await expect(page.locator('#skMsg')).toHaveText('Saved "trip-planner" (revision 2)');
  await page.waitForTimeout(300);
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
  await expect(page.locator('#skMd')).toHaveValue(MD('trip-planner'));
  expect(st.saves.map(idOf)).toEqual(['trip-planner']);
});

test('ui4-4: a failed save names the skill', async ({ page }) => {
  await open(page);
  await loadVia(page, 'notes');
  await page.route('**/api/skills/save', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"card full"}' }));
  await page.locator('#skSave').click();
  await expect(page.locator('#skMsg')).toHaveText('Failed to save "notes": card full');
});

test('ui4-5: Delete on a new skill never saved discards it here, with no write', async ({ page }) => {
  const st = await open(page);
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('draft');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skTo')).toHaveText('Editing: draft');
  await page.locator('#skDel').click();
  await expect(page.locator('#modalBody')).toContainText('Discard the new skill "draft"? Nothing is stored yet.');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skTo')).toHaveText('');
  await expect(page.locator('#skMd')).toHaveValue('');
  expect(st.dels.length).toBe(0);
});

test('a late save answer never marks a skill opened since as saved', async ({ page }) => {
  let rel;
  const slow = new Promise((res) => { rel = res; });
  const st = await open(page);
  await loadVia(page, 'notes');
  await page.unroute('**/api/skills/save');
  await page.route('**/api/skills/save', async (r) => { st.saves.push(r.request().postData() || ''); await slow; return r.fulfill(json({ ok: true, rev: 2 })); });
  await page.locator('#skMd').fill('notes v2');
  await page.locator('#skSave').click();
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await page.locator('#modalOk').click();                                // Discard Changes (the save has not answered)
  await expect(page.locator('#skTo')).toHaveText('Editing: plant-care');
  await page.locator('#skMd').fill('notes v2');                          // exactly what the late save posted
  rel();
  await expect(page.locator('#skMsg')).toContainText('Saved "notes"');
  await page.locator('#skillspanel button.skcard', { hasText: 'trip-planner' }).click();
  await expect(page.locator('#modalBody')).toContainText('Your unsaved changes to "plant-care" are lost.');
});

test('New with unsaved changes, Start Empty, asks first; Cancel keeps the text', async ({ page }) => {
  await open(page);
  await loadVia(page, 'trip-planner');
  await page.locator('#skMd').fill('my unsaved edit');
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('packing');
  await page.locator('#modalOk').click();
  await expect(page.locator('#modalBody')).toContainText('Start "packing" empty? Your unsaved changes to "trip-planner" are lost.');
  await page.locator('#modalCancel').click();
  await expect(page.locator('#skMd')).toHaveValue('my unsaved edit');
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
});

test('a dialog settled by the next one resolves to its cancel value', async ({ page }) => {
  await open(page);
  const out = await page.evaluate(async () => {
    const p = uiConfirm('first?');
    const q = uiPrompt('second?');
    document.getElementById('modalCancel').click();
    return [await p, await q];
  });
  expect(out).toEqual([false, null]);
});

// ---- Fifth read of ed83a882c ----
test('ui5-1: the New check answers after the sequence moved (a failed open), the text unchanged: nothing starts', async ({ page }) => {
  let rel;
  const slow = new Promise((res) => { rel = res; });
  const st = await open(page, { delay: { draft: slow } });
  await loadVia(page, 'trip-planner');
  await page.route('**/api/skills/get?id=plant-care', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"x"}' }));
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('draft');
  await page.locator('#modalAlt').click();                              // Start From Editor
  await expect(page.locator('#skMsg')).toHaveText('Checking "draft"...');
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await expect(page.locator('#skMsg')).toHaveText('Could not load "plant-care" - try again.');
  await expect(page.locator('#skMd')).toHaveValue(MD('trip-planner'));   // the text did not change
  rel();
  await expect(page.locator('#skMsg')).toHaveText('Did not start "draft": the editor changed while checking.');
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
  expect(st.saves.length).toBe(0);
});

test('ui5-1: the New check answers after the text changed, the sequence not: nothing starts', async ({ page }) => {
  let rel;
  const slow = new Promise((res) => { rel = res; });
  const st = await open(page, { delay: { draft: slow } });
  await loadVia(page, 'trip-planner');
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('draft');
  await page.locator('#modalAlt').click();
  await page.locator('#skMd').fill('typed while it checked');
  rel();
  await expect(page.locator('#skMsg')).toHaveText('Did not start "draft": the editor changed while checking.');
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
  await expect(page.locator('#skMd')).toHaveValue('typed while it checked');
  expect(st.saves.length).toBe(0);
});

test('ui5-3: Delete on a new skill whose first save is in flight says it is still saving', async ({ page }) => {
  let rel;
  const slow = new Promise((res) => { rel = res; });
  const st = await open(page);
  await page.unroute('**/api/skills/save');
  await page.route('**/api/skills/save', async (r) => { st.saves.push(r.request().postData() || ''); await slow; return r.fulfill(json({ ok: true, rev: 1 })); });
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('draft');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skTo')).toHaveText('Editing: draft');
  await page.locator('#skSave').click();
  await page.locator('#skDel').click();
  await expect(page.locator('#skMsg')).toHaveText('Still saving "draft".');
  await expect(modal(page)).toHaveCount(0);
  await expect(page.locator('#skTo')).toHaveText('Editing: draft');
  rel();
  await expect(page.locator('#skMsg')).toHaveText('Saved "draft" (revision 1)');
});

test('ui5-4: an id the list holds in another case, which the device does not hold, has its own line', async ({ page }) => {
  const st = await open(page);
  await loadVia(page, 'trip-planner');
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('Notes');                     // a case-sensitive store: 404 for Notes
  await page.locator('#modalOk').click();
  await expect(page.locator('#skMsg')).toHaveText('"notes" exists with the same name in another case.');
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
  await expect(modal(page)).toHaveCount(0);
  expect(st.saves.length).toBe(0);
});

test('ui5-5: Save clears the card-busy note of the load it drops', async ({ page }) => {
  await open(page);
  await loadVia(page, 'trip-planner');
  await page.route('**/api/skills/get?id=plant-care', (r) => r.fulfill({ status: 503, contentType: 'application/json', headers: { 'Retry-After': '30' }, body: '{"error":"busy"}' }));
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  const note = page.locator('.cardbusy:has(+ #skMsg)');
  await expect(note).toBeVisible();
  await page.locator('#skSave').click();
  await expect(page.locator('#skMsg')).toHaveText('Saved "trip-planner" (revision 2)');
  await expect(note).toHaveCount(0);
});

test('ui5-6: a save with no answer is cut off at 25 s; Save works again', async ({ page }) => {
  await page.clock.install();
  const st = await open(page);
  await loadVia(page, 'notes');
  await page.unroute('**/api/skills/save');
  await page.route('**/api/skills/save', (r) => { st.saves.push(r.request().postData() || ''); });   // never answers
  await page.locator('#skSave').click();
  await page.clock.runFor(26_000);
  await expect(page.locator('#skMsg')).toHaveText('No answer in time. Your text is still here: press Save again.');
  await page.locator('#skSave').click();
  await expect(page.locator('#skMsg')).not.toHaveText(/Still saving/);
  await expect.poll(() => st.saves.length).toBe(2);
});

// A Delete pressed while the skill's save is in flight says Still saving (ui5-3), so the
// verifier's cancelled-Delete case cannot happen; a failed open in between moves the sequence
// the same way and the save's answer must still count the text as stored.
test('ui5 low: a save answered after the sequence moved, target and text unchanged, counts as saved', async ({ page }) => {
  let rel;
  const slow = new Promise((res) => { rel = res; });
  const st = await open(page);
  await loadVia(page, 'notes');
  await page.unroute('**/api/skills/save');
  await page.route('**/api/skills/save', async (r) => { st.saves.push(r.request().postData() || ''); await slow; return r.fulfill(json({ ok: true, rev: 2 })); });
  await page.route('**/api/skills/get?id=trip-planner', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"x"}' }));
  await page.locator('#skMd').fill('notes v2');
  await page.locator('#skSave').click();
  await page.locator('#skDel').click();
  await expect(page.locator('#skMsg')).toHaveText('Still saving "notes".');
  await page.locator('#skillspanel button.skcard', { hasText: 'trip-planner' }).click();
  await page.locator('#modalOk').click();                                // Discard Changes; the open then fails
  await expect(page.locator('#skMsg')).toHaveText('Could not load "trip-planner" - try again.');
  rel();
  await expect(page.locator('#skMsg')).toHaveText('Saved "notes" (revision 2)');
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await expect(page.locator('#skTo')).toHaveText('Editing: plant-care');   // opened at once: no discard ask
  await expect(modal(page)).toHaveCount(0);
});

// ---- Sixth read of 24c80274c ----
async function newDraft(page) {
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('draft');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skTo')).toHaveText('Editing: draft');
}

test('6-1: a new skill saved while the person typed on is stored: Delete asks the device, never Nothing is stored yet', async ({ page }) => {
  let rel;
  const slow = new Promise((res) => { rel = res; });
  const st = await open(page);
  await page.unroute('**/api/skills/save');
  await page.route('**/api/skills/save', async (r) => { st.saves.push(r.request().postData() || ''); await slow; return r.fulfill(json({ ok: true, rev: 1 })); });
  await newDraft(page);
  await page.locator('#skSave').click();
  await page.locator('#skMd').fill('typed on while it saved');
  rel();
  await expect(page.locator('#skMsg')).toHaveText('Saved "draft" (revision 1)');   // the list still lacks draft
  await page.locator('#skDel').click();
  await expect(page.locator('#modalBody')).toContainText('Delete the skill "draft"?');
});

test('6-1/6-2: a cut-off save of a new skill: its own line, the list re-read, and Delete asks the device', async ({ page }) => {
  await page.clock.install();
  const st = await open(page);
  await page.unroute('**/api/skills/save');
  await page.route('**/api/skills/save', () => undefined);           // never answers
  await newDraft(page);
  const n0 = st.lists;
  await page.locator('#skSave').click();
  await page.clock.runFor(26_000);
  await expect(page.locator('#skMsg')).toHaveText('No answer in time. Your text is still here: press Save again.');
  await expect.poll(() => st.lists).toBeGreaterThan(n0);
  await page.locator('#skDel').click();
  await expect(page.locator('#modalBody')).toContainText('Delete the skill "draft"?');
});

test('6-3: text typed while a Delete is in flight is kept, counted as unsaved', async ({ page }) => {
  let rel;
  const slow = new Promise((res) => { rel = res; });
  const st = await open(page);
  await loadVia(page, 'notes');
  await page.unroute('**/api/skills/delete');
  await page.route('**/api/skills/delete', async (r) => { st.dels.push(r.request().postData() || ''); await slow; return r.fulfill(json({ ok: true })); });
  await page.locator('#skDel').click();
  await page.locator('#modalOk').click();
  await page.locator('#skMd').fill('typed while it deleted');
  rel();
  await expect(page.locator('#skMsg')).toHaveText('Deleted "notes". Your text is still here: Save stores it again.');
  await expect(page.locator('#skMd')).toHaveValue('typed while it deleted');
  await expect(page.locator('#skTo')).toHaveText('Editing: notes');
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await expect(page.locator('#modalBody')).toContainText('Your unsaved changes to "notes" are lost.');
});

// A 404 for a listed id in the same case may be a stale list, or a skill whose text the device
// cannot read (a read error, a SKILL.md over the read cap): the list is read again and decides.
test('7-A: a 404 for a listed id, and the fresh list no longer holds it: the new skill starts', async ({ page }) => {
  const st = await open(page);
  await page.route('**/api/skills/get?id=notes', (r) => r.fulfill({ status: 404, contentType: 'application/json', body: '{"error":"unknown skill id"}' }));
  await page.unroute('**/api/skills/list');
  await page.route('**/api/skills/list', (r) => { st.lists++; return r.fulfill(json({ sd: true, auto: false, skills: SKILLS.filter((s) => s.id !== 'notes') })); });
  const n0 = st.lists;
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('notes');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skTo')).toHaveText('Editing: notes');
  await expect(page.locator('#skMsg')).toHaveText('New skill - Save creates it.');
  expect(st.lists).toBeGreaterThan(n0);
});

test('7-A: a 404 for a listed id the fresh list still holds (unreadable text): nothing starts, Save writes nothing', async ({ page }) => {
  const st = await open(page);
  await loadVia(page, 'trip-planner');
  await page.route('**/api/skills/get?id=notes', (r) => r.fulfill({ status: 404, contentType: 'application/json', body: '{"error":"unknown skill id"}' }));
  const n0 = st.lists;
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('notes');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skMsg')).toHaveText('Could not check "notes" - try again.');
  expect(st.lists).toBeGreaterThan(n0);
  await expect(page.locator('#skTo')).toHaveText('Editing: trip-planner');
  await page.locator('#skSave').click();
  await expect(page.locator('#skMsg')).toContainText('Saved "trip-planner"');
  expect(st.saves.map(idOf)).toEqual(['trip-planner']);                  // never notes
});

test('7-A: a 404 for a listed id while the list cannot be read: nothing starts', async ({ page }) => {
  await open(page);
  await page.route('**/api/skills/get?id=notes', (r) => r.fulfill({ status: 404, contentType: 'application/json', body: '{"error":"unknown skill id"}' }));
  await page.unroute('**/api/skills/list');
  await page.route('**/api/skills/list', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"x"}' }));
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('notes');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skMsg')).toHaveText('Could not check "notes" - try again.');
  await expect(page.locator('#skTo')).toHaveText('');
});

test('6-4: the other-case line re-reads the list', async ({ page }) => {
  const st = await open(page);
  const n0 = st.lists;
  await page.locator('#skNew').click();
  await page.locator('#modalInput').fill('Notes');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skMsg')).toHaveText('"notes" exists with the same name in another case.');
  await expect.poll(() => st.lists).toBeGreaterThan(n0);
});

test('6-5: New clears the card-busy note of the load it drops', async ({ page }) => {
  await open(page);
  await page.route('**/api/skills/get?id=plant-care', (r) => r.fulfill({ status: 503, contentType: 'application/json', headers: { 'Retry-After': '30' }, body: '{"error":"busy"}' }));
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  const note = page.locator('.cardbusy:has(+ #skMsg)');
  await expect(note).toBeVisible();
  await newDraft(page);
  await expect(note).toHaveCount(0);
});

test('6-5: the editor clear after a Delete clears the card-busy note', async ({ page }) => {
  await open(page);
  await newDraft(page);
  await page.route('**/api/skills/get?id=plant-care', (r) => r.fulfill({ status: 503, contentType: 'application/json', headers: { 'Retry-After': '30' }, body: '{"error":"busy"}' }));
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await page.locator('#modalOk').click();                                // Discard Changes: the template is unsaved
  const note = page.locator('.cardbusy:has(+ #skMsg)');
  await expect(note).toBeVisible();
  await page.locator('#skDel').click();
  await page.locator('#modalOk').click();                                // Discard the new skill
  await expect(page.locator('#skTo')).toHaveText('');
  await expect(note).toHaveCount(0);
});

test('the save answer counts the text as stored only while the editor holds what it posted', async ({ page }) => {
  let rel;
  const slow = new Promise((res) => { rel = res; });
  const st = await open(page);
  await loadVia(page, 'notes');
  await page.unroute('**/api/skills/save');
  await page.route('**/api/skills/save', async (r) => { st.saves.push(r.request().postData() || ''); await slow; return r.fulfill(json({ ok: true, rev: 2 })); });
  await page.locator('#skMd').fill('notes v2');
  await page.locator('#skSave').click();
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await page.locator('#modalOk').click();                                // Discard Changes
  await expect(page.locator('#skTo')).toHaveText('Editing: plant-care');
  await page.locator('#skillspanel button.skcard', { hasText: 'notes' }).click();
  await expect(page.locator('#skMd')).toHaveValue(MD('notes'));          // read before the save landed
  rel();
  await expect(page.locator('#skMsg')).toContainText('Saved "notes"');
  await page.locator('#skillspanel button.skcard', { hasText: 'plant-care' }).click();
  await expect(page.locator('#skTo')).toHaveText('Editing: plant-care');   // the editor matched what it loaded: no ask
  await expect(modal(page)).toHaveCount(0);
});

// ---- Seventh read of a7bfb9cd5 ----
test('7-B: a Delete the device refuses, for an id the list lacks, makes the next Delete discard here', async ({ page }) => {
  await page.clock.install();
  const st = await open(page);
  await page.unroute('**/api/skills/save');
  await page.route('**/api/skills/save', () => undefined);             // a cut-off save that did not land
  await newDraft(page);
  await page.locator('#skSave').click();
  await page.clock.runFor(26_000);
  await page.unroute('**/api/skills/delete');
  await page.route('**/api/skills/delete', (r) => { st.dels.push(r.request().postData() || ''); return r.fulfill({ status: 404, contentType: 'application/json', body: '{"error":"no such skill"}' }); });
  await page.locator('#skDel').click();
  await expect(page.locator('#modalBody')).toContainText('Delete the skill "draft"?');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skMsg')).toHaveText('Failed: no such skill');
  await page.clock.runFor(1_000);
  await page.locator('#skDel').click();
  await expect(page.locator('#modalBody')).toContainText('Discard the new skill "draft"? Nothing is stored yet.');
  await page.locator('#modalOk').click();
  await expect(page.locator('#skTo')).toHaveText('');
  expect(st.dels.length).toBe(1);
});

test('7-C: a Save pressed while a Delete is in flight writes nothing; a Delete with no answer is cut off', async ({ page }) => {
  await page.clock.install();
  const st = await open(page);
  await loadVia(page, 'notes');
  await page.unroute('**/api/skills/delete');
  await page.route('**/api/skills/delete', (r) => { st.dels.push(r.request().postData() || ''); });   // never answers
  await page.locator('#skDel').click();
  await page.locator('#modalOk').click();
  await page.locator('#skSave').click();
  await expect(page.locator('#skMsg')).toHaveText('Still deleting "notes".');
  expect(st.saves.length).toBe(0);
  await page.clock.runFor(26_000);
  await expect(page.locator('#skMsg')).toHaveText('No answer in time. The list shows what is stored.');
  await page.locator('#skSave').click();
  await expect.poll(() => st.saves.map(idOf)).toEqual(['notes']);
});
