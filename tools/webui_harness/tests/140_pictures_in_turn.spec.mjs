// Lane E2-PAGE2: the pictures of a chat are fetched one after the other. The review of the Cumulo relay asked for six at
// once over a slow line: the relay holds four until the browser has them and refuses the rest, so the last two were
// asked for three times in vain and stayed broken, although they were there.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { useState, show } from './_states.mjs';

const PNG = Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==', 'base64');
const NAMES = ['a.png', 'b.png', 'c.png', 'd.png', 'e.png', 'f.png'];
const drawn = (page) => page.locator('#chatLog img.cpic').evaluateAll((l) => l.filter((i) => i.naturalWidth === 1).length);

// The chat with six pictures, all of them in view. `answer(route, name, line)` is the way to the device.
async function sixPictures(page, answer) {
  const line = { open: 0, most: 0, asked: [] };
  await page.setViewportSize({ width: 390, height: 1900 });
  await useState(page, 'hosted');
  await page.route('**/api/mem/episodic?*', (r) => r.fulfill({ json: { total: 6, indexComplete: true, olderExists: false, messages: NAMES.map((n, i) => (
    { id: 'm' + (9 - i), session: 'web', channel: 'web', kind: 'message', role: 'assistant', text: '', tags: '', file: 'images/' + n })) } }));
  await page.route('**/api/files/dl?*', async (r) => {
    const name = new URL(r.request().url()).searchParams.get('name');
    line.asked.push(name); line.most = Math.max(line.most, ++line.open);
    await answer(r, name, line);
    line.open--;
  });
  await seedToken(page); await openApp(page);
  return line;
}

test('six pictures over a slow line: all of them arrive, each asked for once, one after the other', async ({ page }) => {
  // The line carries one picture in 1.3 s, shared by those on their way; the relay holds four and refuses the next.
  const way = [];
  const tick = setInterval(() => { const n = way.length; for (const w of way.slice()) if ((w.ms -= 50 / n) <= 0) { way.splice(way.indexOf(w), 1); w.done(); } }, 50);
  const line = await sixPictures(page, async (r) => {
    if (way.length >= 4) return r.fulfill({ status: 503, headers: { 'Retry-After': '2' }, body: 'busy' });
    await new Promise((done) => way.push({ ms: 1300, done }));
    return r.fulfill({ contentType: 'image/png', body: PNG });
  });
  await show(page, 'chat');
  await expect(page.locator('#chatLog img.cpic')).toHaveCount(6);
  await page.evaluate(() => loadChatHistory());      // drawn again while they are on their way: none is asked for twice
  await expect.poll(() => drawn(page), { timeout: 20000 }).toBe(6);
  await expect(page.locator('#chatLog')).not.toContainText("Couldn't load the picture");
  await page.evaluate(() => loadChatHistory());
  await page.waitForTimeout(500);
  expect(line.asked.slice().sort()).toEqual(NAMES);
  expect(line.most).toBe(1);
  clearInterval(tick);
});

test('a picture that never ends and one that is gone do not hold up the rest', async ({ page }) => {
  const line = await sixPictures(page, (r, name) => {
    if (name === 'b.png') return new Promise(() => {});
    return name === 'd.png' ? r.fulfill({ status: 404, body: '' }) : r.fulfill({ contentType: 'image/png', body: PNG });
  });
  expect(await page.evaluate(() => _picLoad.ms)).toBeGreaterThanOrEqual(20000);      // a slow picture has its time
  await page.evaluate(() => { _picLoad.ms = 400; });
  await show(page, 'chat');
  await expect.poll(() => drawn(page), { timeout: 15000 }).toBe(4);
  await expect(page.locator('#chatLog')).toContainText("Couldn't load the picture. It is under Library > Files if it is still there.");
  expect(line.asked.slice().sort()).toEqual(NAMES);
  expect(line.most).toBe(2);      // the one that never ends, and one more
});
