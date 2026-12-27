// Lane E2-UI1 (owner, 15 Dec 2026): the Skills page finds a skill by typing and
// opens one from its card. The "Skill" field drops down the list of skills on
// focus, typing filters it (id, title and description, any part, any case), a
// click or arrow keys and Enter load the chosen skill exactly as Load does, and
// Escape or a press elsewhere closes it. An id that does not exist still loads as
// "No skill named" (and offers New). Each card in the panel at the bottom is a button that loads its
// skill and brings the editor into view. Screenshots land in screenshots/ (or
// SHOT_DIR) for a person to look at.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { TOOLS } from '../fixtures.mjs';

const SKILLS = [
  { id: 'trip-planner', title: 'Trip planner', desc: 'read before planning a journey with trains or flights', source: 'sd', origin: 'user', rev: 1 },
  { id: 'plant-care', title: 'Plant care', desc: 'read before advice on watering, light or repotting a houseplant', source: 'sd', origin: 'user', rev: 3 },
  { id: 'recipe-scaler', title: 'Recipe scaler', desc: 'read before scaling a recipe up or down for a different number of people, converting cups to grams and oven temperatures between Celsius and Fahrenheit, and rounding odd amounts to something a kitchen scale can weigh', source: 'sd', origin: 'agent', rev: 2 },
  { id: 'markup-note', title: '<b>Bold</b> title', desc: 'shows <i>tags</i> & "quotes" as text', source: 'sd', origin: 'user', rev: 1 },
  { id: 'chess-coach', title: 'Chess coach', desc: 'read before reviewing a chess game', source: 'sd', origin: 'user', rev: 1 },
  { id: 'bike-repair', title: 'Bike repair', desc: 'read before fixing a puncture or adjusting gears', source: 'sd', origin: 'user', rev: 1 },
  { id: 'summarize', title: 'Summarize', source: 'builtin' },
];
const MD = (id) => `---\ntitle: ${id}\n---\nBody of ${id}.`;
const SHOT_DIR = process.env.SHOT_DIR || 'screenshots';

async function openSkills(page, { skills = SKILLS, cards = true } = {}) {
  const json = (body) => (r) => r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(body) });
  await page.route('**/api/skills/list', json({ sd: true, auto: false, skills }));
  await page.route('**/api/skills/get**', (r) => {
    const id = new URL(r.request().url()).searchParams.get('id');
    if (!skills.some((s) => s.id === id)) return r.fulfill({ status: 404, contentType: 'application/json', body: '{"error":"not found"}' });
    return json({ id, source: 'sd', md: MD(id) })(r);
  });
  const skillRows = cards ? skills.map((s) => ({ group: 'skill', name: 'skill:' + s.id, description: s.title, tag: 'read_file skills/' + s.id + '.md', rides_loop: false })) : [];
  await page.route('**/api/tools', json({ ...TOOLS, tools: [...TOOLS.tools, ...skillRows] }));
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=skills]').click();
  await expect(page.locator('#skList')).toContainText(skills.length ? skills[0].id : 'No skills yet');
}
const opts = (page) => page.locator('#skDrop [role=option]');

test('pressing into the field drops down every skill, id and description under it', async ({ page }) => {
  await openSkills(page);
  await expect(page.locator('#skDrop')).toBeHidden();
  await page.locator('#skId').click();
  await expect(page.locator('#skDrop')).toBeVisible();
  await expect(page.locator('#skId')).toHaveAttribute('aria-expanded', 'true');
  await expect(opts(page)).toHaveCount(SKILLS.length);
  await expect(opts(page).nth(1)).toContainText('plant-care');
  await expect(opts(page).nth(1)).toContainText('watering');
  // No description: the title stands under the id.
  await expect(opts(page).nth(6)).toContainText('Summarize');
  // The whole list is on screen and on top: neither the editor below it nor the phone's
  // tab bar covers it (a press at its top and its bottom edge lands in the list).
  const box = await page.locator('#skDrop').boundingBox();
  const hits = await page.evaluate(([x, t, b]) => [t, b].map((y) => !!document.elementFromPoint(x, y)?.closest('#skDrop')),
    [box.x + box.width / 2, box.y + 6, box.y + box.height - 6]);
  expect(hits).toEqual([true, true]);
  const last = opts(page).nth(6);
  await last.scrollIntoViewIfNeeded();   // the list scrolls inside itself to its last skill
  const lb = await last.boundingBox();
  const hit = await page.evaluate(([x, y]) => document.elementFromPoint(x, y)?.closest('[role=option]')?.dataset.skid, [lb.x + lb.width / 2, lb.y + lb.height / 2]);
  expect(hit).toBe('summarize');
});

test('typing filters by id, by title and by description, in any case', async ({ page }) => {
  await openSkills(page);
  const inp = page.locator('#skId');
  await inp.click();
  await inp.fill('BIKE');
  await expect(opts(page)).toHaveCount(1);
  await expect(opts(page)).toContainText('bike-repair');
  await inp.fill('Chess Coach');   // the title
  await expect(opts(page)).toHaveCount(1);
  await expect(opts(page)).toContainText('chess-coach');
  await inp.fill('fahrenheit');     // a word deep in one description
  await expect(opts(page)).toHaveCount(1);
  await expect(opts(page)).toContainText('recipe-scaler');
  await inp.fill('zzz-none');
  await expect(page.locator('#skDrop')).toBeHidden();
});

test('a click on an option loads that skill into the editor', async ({ page }) => {
  await openSkills(page);
  await page.locator('#skId').click();
  await opts(page).filter({ hasText: 'plant-care' }).click();
  await expect(page.locator('#skId')).toHaveValue('plant-care');
  await expect(page.locator('#skMd')).toHaveValue(MD('plant-care'));
  await expect(page.locator('#skMsg')).toHaveText('Loaded from the device');
  await expect(page.locator('#skDrop')).toBeHidden();
});

test('arrow keys and Enter load a skill; Escape closes the list', async ({ page }) => {
  await openSkills(page);
  const inp = page.locator('#skId');
  await inp.focus();
  await expect(page.locator('#skDrop')).toBeVisible();
  await page.keyboard.press('Escape');
  await expect(page.locator('#skDrop')).toBeHidden();
  await inp.pressSequentially('plan');   // trip-planner and plant-care
  await page.keyboard.press('ArrowDown');
  await page.keyboard.press('ArrowDown');
  const second = await opts(page).nth(1).getAttribute('data-skid');
  await expect(opts(page).nth(1)).toHaveAttribute('aria-selected', 'true');
  await expect(inp).toHaveAttribute('aria-activedescendant', await opts(page).nth(1).getAttribute('id'));
  await page.keyboard.press('Enter');
  await expect(inp).toHaveValue(second);
  await expect(page.locator('#skMd')).toHaveValue(MD(second));
  await expect(page.locator('#skDrop')).toBeHidden();
});

test('a list read again does not open the drop-down that was closed, and opens the one that waits for it', async ({ page }) => {
  await openSkills(page);
  await page.locator('#skId').focus();
  await expect(page.locator('#skDrop')).toBeVisible();
  await page.keyboard.press('Escape');
  await page.evaluate(() => loadSkills());   // the read that focus started comes in after Escape
  await expect(page.locator('#skDrop')).toBeHidden();
  // Pressed before the first list is there: it opens as soon as the list is in.
  await page.evaluate(() => { document.activeElement.blur(); SKALL = []; });
  await page.locator('#skId').focus();
  await expect(page.locator('#skDrop')).toBeHidden();
  await page.evaluate(() => loadSkills());
  await expect(opts(page)).toHaveCount(SKILLS.length);
});

test('pressing elsewhere closes the list', async ({ page }) => {
  await openSkills(page);
  await page.locator('#skId').click();
  await expect(page.locator('#skDrop')).toBeVisible();
  await page.locator('#skStat').click();
  await expect(page.locator('#skDrop')).toBeHidden();
});

test('an id that does not exist says so and offers New (E2-UI1 third read)', async ({ page }) => {
  await openSkills(page);
  await page.locator('#skId').fill('brand-new');
  await page.locator('#skLoad').click();
  await expect(page.locator('#skMsg')).toHaveText('No skill named "brand-new".');
  await expect(page.locator('#skDrop')).toBeHidden();
});

test('with no skills the field is a plain field', async ({ page }) => {
  await openSkills(page, { skills: [] });
  await page.locator('#skId').click();
  await page.locator('#skId').fill('first-one');
  await expect(page.locator('#skDrop')).toBeHidden();
  await expect(page.locator('#skId')).toHaveAttribute('aria-expanded', 'false');
  await page.locator('#skLoad').click();
  await expect(page.locator('#skMsg')).toHaveText('No skill named "first-one".');
});

test('a card is a button that loads its skill and brings the editor into view', async ({ page }) => {
  await openSkills(page);
  // A short window, the card at its bottom: the editor starts out of view (on the device
  // the Tools list makes the page long; the harness fixtures are short).
  const vp = page.viewportSize();
  await page.setViewportSize({ width: vp.width, height: 300 });
  const card = page.locator('#skillspanel button.skcard', { hasText: 'bike-repair' });
  await card.evaluate((el) => el.scrollIntoView({ block: 'end' }));
  await expect(page.locator('#skId')).not.toBeInViewport();
  await card.click();
  await expect(page.locator('#skId')).toHaveValue('bike-repair');
  await expect(page.locator('#skMd')).toHaveValue(MD('bike-repair'));
  await expect(page.locator('#skId')).toBeInViewport();
  await expect(page.locator('#skMd')).toBeInViewport();
  // From the keyboard: focus a card and press Enter.
  const kc = page.locator('#skillspanel button.skcard', { hasText: 'chess-coach' });
  await kc.focus();
  await page.keyboard.press('Enter');
  await expect(page.locator('#skMd')).toHaveValue(MD('chess-coach'));
});

test('screenshots: the list open, filtered, a card focused, the editor after a card press', async ({ page }, ti) => {
  const w = ti.project.name;
  await openSkills(page);
  await page.locator('#skId').click();
  await expect(opts(page)).toHaveCount(SKILLS.length);
  await page.screenshot({ path: `${SHOT_DIR}/ui1-list-open-${w}.png` });
  await opts(page).filter({ hasText: 'markup-note' }).evaluate((el) => el.scrollIntoView({ block: 'nearest' }));
  await expect(opts(page).filter({ hasText: 'markup-note' })).toContainText('<i>tags</i>');
  await page.screenshot({ path: `${SHOT_DIR}/ui1-list-markup-${w}.png` });
  await page.locator('#skId').fill('plan');
  await expect(opts(page).first()).toBeVisible();
  await page.screenshot({ path: `${SHOT_DIR}/ui1-list-filtered-${w}.png` });
  await page.keyboard.press('Escape');
  const card = page.locator('#skillspanel button.skcard', { hasText: 'markup-note' });
  await card.focus();
  await card.scrollIntoViewIfNeeded();
  await page.keyboard.press('Shift+Tab');
  await page.keyboard.press('Tab');   // a keyboard focus, so the ring shows
  await expect(card).toBeFocused();
  await card.evaluate((el) => el.scrollIntoView({ block: 'center' }));   // clear of the phone's tab bar
  await page.screenshot({ path: `${SHOT_DIR}/ui1-card-focused-${w}.png` });
  await page.keyboard.press('Enter');
  await expect(page.locator('#skMd')).toHaveValue(MD('markup-note'));
  await expect(page.locator('#skMd')).toBeInViewport();
  await page.screenshot({ path: `${SHOT_DIR}/ui1-editor-after-card-${w}.png` });
});

test('the field says it searches, and every checkbox on the page sits at the left of its label', async ({ page }) => {
  await openSkills(page);
  await expect(page.locator('label[for=skId]')).toContainText('Skill');
  await expect(page.locator('label[for=skId]')).toContainText('search your skills, or type an ID and press Load');
  await expect(page.locator('label[for=skId]')).not.toContainText('Skill ID');
  await expect(page.locator('#skId')).toHaveAttribute('placeholder', 'Search skills');
  // A centered box on its own line above its label shipped once under a green snapshot
  // (AGENTS.md section 3): the box's left edge is the label's left edge, and the label's
  // first line of text sits beside the box, not under it.
  const aligned = async (id) => {
    const r = await page.locator('#' + id).evaluate((cb) => {
      const label = cb.closest('label'), lb = label.getBoundingClientRect(), b = cb.getBoundingClientRect();
      const tn = [...label.childNodes].find((n) => n.nodeType === 3 && n.textContent.trim());
      const t = document.createRange(); t.selectNodeContents(tn);
      const first = t.getClientRects()[0];
      return { dl: Math.abs(b.left - lb.left), beside: !!first && first.top < b.bottom && first.bottom > b.top && first.left >= b.right - 1 };
    });
    expect(r.dl, id + ' box at the label left edge').toBeLessThan(2);
    expect(r.beside, id + ' box beside the first line of its label').toBe(true);
  };
  await aligned('skAuto');
  await page.locator('.subtab[data-sp=safety]').click();
  for (const id of ['modInbound', 'modOutbound', 'modInjection']) await aligned(id);
});

test('a long list in a short window scrolls inside itself and never runs off the bottom', async ({ page }, ti) => {
  const twelve = Array.from({ length: 12 }, (_, i) => ({
    id: 'skill-' + String(i + 1).padStart(2, '0'), title: 'Skill ' + (i + 1),
    desc: 'read before task number ' + (i + 1) + (i % 3 ? '' : ', a longer description that wraps onto a second line at phone width'),
    source: 'sd', origin: 'user', rev: 1 }));
  const vp = page.viewportSize();
  await page.setViewportSize({ width: vp.width, height: 520 });
  await openSkills(page, { skills: twelve });
  // Put the field near the bottom edge of the window before pressing into it.
  await page.locator('#skId').evaluate((el) => el.scrollIntoView({ block: 'end' }));
  await page.locator('#skId').click();
  const dd = page.locator('#skDrop');
  await expect(dd.locator('[role=option]')).toHaveCount(12);
  const m = await dd.evaluate((el) => {
    const r = el.getBoundingClientRect(), x = r.left + r.width / 2;
    const onTop = (y) => !!document.elementFromPoint(x, y)?.closest('#skDrop');
    return { bottom: r.bottom, h: innerHeight, scrolls: el.scrollHeight > el.clientHeight,
      maxH: getComputedStyle(el).maxHeight, top: onTop(r.top + 6), end: onTop(r.bottom - 6) };
  });
  expect(m.bottom).toBeLessThanOrEqual(m.h);
  expect(m.scrolls).toBe(true);
  expect(m.top && m.end).toBe(true);   // not under the phone's tab bar, not off the page
  await page.screenshot({ path: `${SHOT_DIR}/ui1-list-twelve-short-${ti.project.name}.png` });
  await dd.locator('[role=option]').last().scrollIntoViewIfNeeded();
  await dd.locator('[role=option]').last().click();
  await expect(page.locator('#skId')).toHaveValue('skill-12');
});
