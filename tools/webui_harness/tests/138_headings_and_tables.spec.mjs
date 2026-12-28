// Lane E2-PAGE2 (L5): an answer with a heading or a table is drawn as one. The words come from a model and from what it
// read: they are set as text, never as markup.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { useState, show } from './_states.mjs';

const start = async (page) => { await seedToken(page); await useState(page, 'own'); await openApp(page); await show(page, 'chat'); };
const draw = (page, text) => page.evaluate((t) => { const b = _chatBubble('a', t); b.id = 'drawn'; }, text);
const OFFERS = '## My advice\n\nThree offers:\n| Provider | Price per month | Contract | Cancel until |\n|:---|---:|---|---|\n| Example Power | **41 EUR** | 12 months | `15 | 01` |\n| Sample Energy | 39 EUR | 24 months |\n| Third | 44 EUR | none | any day | and more |\n\nTake the second.\n### Why ###\nIt is cheaper.';

test('a heading and a table are drawn, and no word of the answer is lost', async ({ page }) => {
  await start(page); await draw(page, OFFERS);
  const d = page.locator('#drawn');
  await expect(d.locator('.mdh')).toHaveText(['My advice', 'Why']);
  await expect(d.locator('th')).toHaveText(['Provider', 'Price per month', 'Contract', 'Cancel until']);
  await expect(d.locator('tr')).toHaveCount(4);
  await expect(d.locator('tr').nth(1).locator('td')).toHaveText(['Example Power', '41 EUR', '12 months', '15 | 01']);
  await expect(d.locator('tr').nth(1).locator('b')).toHaveText('41 EUR');
  await expect(d.locator('tr').nth(3)).toContainText('and more');
  await expect(d).toContainText('Take the second.');
  await expect(d).not.toContainText('---'); await expect(d).not.toContainText('##');
});

test('a wide table scrolls in its own box, the page stays where it is', async ({ page }) => {
  await page.setViewportSize({ width: 360, height: 640 });
  await start(page); await draw(page, OFFERS);
  const w = await page.locator('#drawn .mdt').evaluate((e) => [e.scrollWidth, e.clientWidth, getComputedStyle(e).overflowX, document.documentElement.scrollWidth]);
  expect(w[0]).toBeGreaterThan(w[1]); expect(w[2]).toBe('auto'); expect(w[3]).toBeLessThanOrEqual(360);
  expect(await page.locator('#drawn td').first().evaluate((e) => parseFloat(getComputedStyle(e).fontSize))).toBeGreaterThanOrEqual(12);
});

test('markup in a heading or a cell stays text', async ({ page }) => {
  await start(page);
  const bad = '<img src=x onerror="window.__fired=1">', cell = `<script>window.__fired=2</script><b onclick="window.__fired=3">x</b>`;
  await draw(page, `# ${bad}\n\n| ${bad} | b |\n|---|---|\n| ${cell} | [go](javascript:window.__fired=4) |\n| <svg onload="window.__fired=5"> | " onmouseover="window.__fired=6 |`);
  await page.waitForTimeout(300);
  const d = page.locator('#drawn');
  expect(await d.locator('img,script,svg,a,b').count()).toBe(0);
  await expect(d.locator('.mdh')).toHaveText(bad); await expect(d.locator('th').first()).toHaveText(bad); await expect(d.locator('td').first()).toHaveText(cell);
  expect(await page.evaluate(() => window.__fired)).toBeUndefined();
  expect(await d.evaluate((e) => [...e.querySelectorAll('*')].flatMap((x) => [...x.attributes].map((a) => a.name)).filter((n) => /^on/.test(n)))).toEqual([]);
});

test('lines that only look like one stay as they are', async ({ page }) => {
  await start(page);
  for (const t of ['a | b', '#tag and more', '| one line | alone |', 'x | y\nnot a line of dashes', '- item\n---', 'cost: 5 | 6\n']) {
    await page.evaluate(() => { const o = document.querySelector('#drawn'); if (o) o.remove(); });
    await draw(page, t);
    expect(await page.locator('#drawn').locator('table,.mdh').count(), t).toBe(0);
  }
});

test('a line that is made to be slow is not', async ({ page }) => {
  await start(page);
  const ms = await page.evaluate(() => { const n = 60000, t = performance.now();
    for (const x of ['# ' + '#'.repeat(n) + 'x', '# ' + ' #'.repeat(n / 2) + ' x', 'a|b\n-' + ' '.repeat(n) + 'x|', 'a|b\n' + '-'.repeat(n) + 'x|', '|'.repeat(n / 20) + '\n|-|', 'a|b\n-|-\n' + '`|'.repeat(n / 20)]) _mdInto(document.createElement('div'), x);
    return performance.now() - t; });
  expect(ms).toBeLessThan(1500);
});
