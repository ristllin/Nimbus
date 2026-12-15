// Lane E2-OWN1 (B3, owner, 15 Dec 2026): a skill marked to ride every message has its own room in each request;
// one that does not fit is listed and read when needed, and nothing is said in the chat. The Skills page shows
// which of the two each skill is, with its size (GET /api/skills/list "rides" and "bytes"). A skill the route says
// nothing about (a built-in, or the earlier engine) shows neither. Screenshots land in SHOT_DIR for a person to look at.
import { test, expect } from '@playwright/test';
import { seedToken, openApp } from './_helpers.mjs';

const SKILLS = [
  { id: 'meal-photo-addenda', title: 'Meal photo addenda', desc: 'read on every meal photo', source: 'sd', origin: 'user', rev: 4, inject: 'context', rides: true, bytes: 3487 },
  { id: 'big-reference', title: 'Big reference', desc: 'read before a long lookup', source: 'sd', origin: 'user', rev: 1, inject: 'context', rides: false, bytes: 5120 },
  { id: 'trip-planner', title: 'Trip planner', desc: 'read before planning a journey', source: 'sd', origin: 'user', rev: 2, inject: 'spawn', rides: false, bytes: 812 },
  { id: 'summarize', title: 'Summarize', source: 'builtin' },
];
const SHOT_DIR = process.env.SHOT_DIR || 'screenshots';

test('each skill card says whether it rides every message or is listed, with its size', async ({ page }, info) => {
  await page.route('**/api/skills/list', (r) => r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify({ sd: true, auto: false, skills: SKILLS }) }));
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=skills]').click();
  const list = page.locator('#skList');
  await expect(list).toContainText('meal-photo-addenda');
  await expect(list).toContainText('rides every message (3487 B)');
  await expect(list).toContainText('listed, read when needed (5120 B)');
  await expect(list).toContainText('listed, read when needed (812 B)');
  // The built-in carries no attach state: no line.
  expect(await list.innerText()).toMatch(/summarize/);
  expect((await list.innerText()).match(/rides every message|listed, read when needed/g).length).toBe(3);
  await list.scrollIntoViewIfNeeded();
  await page.screenshot({ path: `${SHOT_DIR}/108-skill-attach-${info.project.name}.png`, fullPage: false });
});
