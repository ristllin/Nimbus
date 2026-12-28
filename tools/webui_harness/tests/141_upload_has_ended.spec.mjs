// Lane E2-PAGE2: the last word about an upload is how it ended. Through the cloud the page asks the relay every 0.4 s how
// far it is; an answer that came after the end wrote "Uploading photo.jpg... 100%" over "Attached photo.jpg." and stayed
// (5 to 12 of 20 uploads in the review of the relay).
import { test, expect } from './_test.mjs';
import { seedToken } from './_helpers.mjs';
import { show } from './_states.mjs';

const ENDS = {
  'it is stored': { end: (r) => r.fulfill({ json: { ok: true, name: 'notes.txt' } }), says: /^Attached notes\.txt\.$/, files: /^Uploaded notes\.txt\.$/ },
  'it is refused': { end: (r) => r.fulfill({ status: 400, json: { error: 'file too large' } }), says: /^Couldn't attach notes\.txt: file too large\.$/, files: /^Couldn't upload notes\.txt: file too large\.$/ },
  'the connection is lost': { end: (r) => r.abort(), says: /^Couldn't attach notes\.txt\. Try again/, files: /^Upload failed - check the file/ },
  'it is canceled': { end: (r, page) => page.evaluate(() => window.__xhr.abort()), says: /^Couldn't attach notes\.txt\. Try again/, files: /^Upload failed - check the file/ },
};
for (const [name, { end, says, files }] of Object.entries(ENDS)) for (const place of ['Chat', 'Files']) {
  test(`${place}: ${name}, and an answer about its progress comes after that: the last word stays`, async ({ page, baseURL }) => {
    const late = []; let upload = null;
    await page.addInitScript(() => { const send = XMLHttpRequest.prototype.send; XMLHttpRequest.prototype.send = function (b) { window.__xhr = this; return send.call(this, b); }; });
    await page.route(/\/d\/x\/(.*)$/, (r) => { const u = new URL(r.request().url()); return r.continue({ url: baseURL + u.pathname.replace(/^\/d\/x/, '') + u.search }); });
    await page.route('**/__upload_status?*', (r) => { late.push(r); });
    await page.route('**/api/files/upload?*', (r) => { upload = r; });
    await seedToken(page);
    await page.goto('/d/x/'); await expect(page.locator('nav.tabs')).toBeVisible();
    await show(page, place === 'Chat' ? 'chat' : 'memory');
    const file = { name: 'notes.txt', mimeType: 'text/plain', buffer: Buffer.from('hello') }, msg = page.locator(place === 'Chat' ? '#chatUpMsg' : '#upMsg');
    await page.locator(place === 'Chat' ? '#chatFile' : '#upFile').setInputFiles(file);
    if (place === 'Files') await page.locator('#upBtn').click();
    await expect.poll(() => late.length > 0 && !!upload).toBe(true);
    await late.shift().fulfill({ json: { known: true, acked: 40, total: 100 } });      // while it runs, the answer counts
    await expect(msg).toContainText('Uploading notes.txt… 40%');
    await expect.poll(() => late.length).toBeGreaterThan(0);
    await end(upload, page);
    await expect(msg).toHaveText(place === 'Chat' ? says : files);
    for (const r of late.splice(0)) await r.fulfill({ json: { known: true, acked: 100, total: 100 } });
    await page.waitForTimeout(700);
    await expect(msg).toHaveText(place === 'Chat' ? says : files);
    expect(late, 'and it is not asked about any more').toHaveLength(0);
  });
}
