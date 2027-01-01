// CUM-25: the five-destination IA + fluid layout.
//  - exactly five destinations: Home, Chat, Memory, Assistant, Device
//  - each shows its expected content; Assistant is one page with seven exclusive subtabs
//  - default is Home; quick actions navigate; reduced-motion respected
//  - responsive: phone shows the bottom tab bar; content column caps at 1280px
import { test, expect } from './_test.mjs';
import { seedToken, collectErrors, openApp, goPage } from './_helpers.mjs';
import { ORCH } from '../fixtures.mjs';

const DESTS = ['home', 'chat', 'memory', 'assistant', 'device'];

// A session row whose provider/model would break mid-word ("anthropi/c") under the old
// phone layout (table-layout:fixed + overflow-wrap:anywhere jammed 5 columns into ~390px).
function routeLongSession(page) {
  return page.route('**/api/orch', (r) => r.fulfill({
    contentType: 'application/json',
    body: JSON.stringify({
      ...ORCH, running: true,
      jobs: [{ tag: 'session-with-a-long-name', backend: 'anthropic',
        model: 'claude-sonnet-5-20260101', category: 'orchestrator', state: 'running' }],
    }),
  }));
}

test('exactly five destinations with the approved labels', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  const phone = page.viewportSize().width < 860;
  const tabs = page.locator('nav.tabs .tab:visible');   // a phone has four, the desktop five
  await expect(tabs).toHaveCount(phone ? 4 : 5);
  await expect(tabs).toHaveText(phone ? [/Home/, /Chat/, /Library/, /Settings/] : [/Home/, /Chat/, /Library/, /Assistant/, /Device/]);
  for (const d of DESTS) await expect(page.locator(`.tab[data-p=${d}]`)).toHaveCount(1);
});

test('default destination is Home and shows tiles + active sessions + quick actions', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  await expect(page.locator('.tab[data-p=home]')).toHaveClass(/on/);
  await expect(page.locator('#pane-dash')).toBeVisible();
  if (await page.locator('#homeSys').isVisible()) await page.locator('#homeSys').click();   // a phone keeps them behind System details
  await expect(page.locator('#pane-dash #devtiles')).toBeVisible();
  await expect(page.locator('#pane-dash #dashJobs')).toBeVisible();
  await expect(page.locator('#pane-dash .sec [data-go]').first()).toBeVisible();
  await expect(page.locator('#pane-dash')).toContainText('Quick actions');
});

test('Home populates active sessions from the orchestrator on open', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  await expect(page.locator('#pane-dash #dashJobs')).toContainText('sess-1');
});

test('each destination reveals its content and hides the others', async ({ page }) => {
  await seedToken(page);
  const { errors } = collectErrors(page);
  await openApp(page);
  await page.locator('.tab[data-p=memory]').click();
  await expect(page.locator('#pane-mem')).toBeVisible();
  await expect(page.locator('#pane-dash')).toBeHidden();

  // Assistant is one page with seven exclusive subtabs; the default is Abilities
  // (only its subpane shows) and choosing another shows only that subpane.
  await goPage(page, 'assistant');
  await expect(page.locator('.subtab[data-sp=tools]')).toHaveClass(/on/);
  await expect(page.locator('#subpane-tools')).toBeVisible();
  await expect(page.locator('#subpane-llm')).toBeHidden();
  await expect(page.locator('#subpane-usage')).toBeHidden();
  await expect(page.locator('#subpane-safety')).toBeHidden();
  await page.locator('.subtab[data-sp=safety]').click();
  await expect(page.locator('#subpane-safety')).toBeVisible();
  await expect(page.locator('#subpane-tools')).toBeHidden();
  await expect(page.locator('#subpane-usage')).toBeHidden();

  await goPage(page, 'device');
  await expect(page.locator('#pane-set')).toBeVisible();
  await expect(page.locator('#pane-harness')).toBeHidden();
  expect(errors, errors.join('\n')).toEqual([]);
});

test('quick actions on Home navigate to other destinations', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  // Home may offer more than one shortcut into Assistant (a quick action plus an
  // alert's jump); any of them must navigate there.
  await page.locator('#pane-dash .sec [data-go=assistant]').first().click();
  await expect(page.locator('.tab[data-p=assistant]')).toHaveClass(/on/);
  await expect(page.locator('#pane-harness')).toBeVisible();
});

test('the old standalone Sessions destination is gone (folded into Home)', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  await expect(page.locator('.tab[data-p=fleet]')).toHaveCount(0);
  await expect(page.locator('#pane-fleet')).toHaveCount(0);
});

test('content column never scrolls the page body sideways', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  const overflow = await page.evaluate(() => document.documentElement.scrollWidth <= window.innerWidth + 1);
  expect(overflow).toBe(true);
});

// The active-sessions table (Home) on a phone: each session is a small block of its own, one fact per line, with whole
// words: never "anthropic" -> "anthropi/c", never a sideways scroll, in the box or of the page.
test('phone: active sessions stand one under the other and keep words whole', async ({ page }, testInfo) => {
  test.skip(testInfo.project.name !== 'phone', 'phone-only layout rule');
  await routeLongSession(page);
  await seedToken(page);
  await openApp(page);
  const box = page.locator('#pane-dash #dashJobs');
  await expect(box).toContainText('session-with-a-long-name');
  const m = await box.evaluate((el) => {
    const broken = [];
    for (const td of el.querySelectorAll('td')) for (const n of td.childNodes) if (n.nodeType === 3) {
      for (const w of n.nodeValue.matchAll(/[a-z]+/gi)) {
        const r = document.createRange(); r.setStart(n, w.index); r.setEnd(n, w.index + w[0].length);
        if (new Set([...r.getClientRects()].map((q) => Math.round(q.top))).size > 1) broken.push(w[0]);
      }
    }
    return { broken, over: el.scrollWidth - el.clientWidth };
  });
  expect(m.broken).toEqual([]);
  expect(m.over, 'nothing of a session is outside its box').toBeLessThanOrEqual(0);
  // The page body itself still never scrolls sideways (the hard rule).
  const bodyOk = await page.evaluate(() => document.documentElement.scrollWidth <= window.innerWidth + 1);
  expect(bodyOk).toBe(true);
});

// Desktop is unchanged: the sessions table keeps the global fixed-width .sec layout and no
// phone scroll box is introduced. Guards the "desktop unchanged" half of the ruling.
test('desktop: active-sessions table keeps the fixed full-width layout', async ({ page }, testInfo) => {
  test.skip(testInfo.project.name !== 'desktop', 'desktop layout invariant');
  await routeLongSession(page);
  await seedToken(page);
  await openApp(page);
  const box = page.locator('#pane-dash #dashJobs');
  await expect(box.locator('table')).toBeVisible();
  const m = await box.evaluate((el) => ({
    tableLayout: getComputedStyle(el.querySelector('table')).tableLayout,
    overflowX: getComputedStyle(el).overflowX,
    cellWrap: getComputedStyle(el.querySelector('td')).overflowWrap,
  }));
  expect(m.tableLayout).toBe('fixed');   // the global .sec table rule still governs
  expect(m.cellWrap).toBe('anywhere');   // unchanged on desktop
  expect(m.overflowX).toBe('visible');   // no phone scroll box on desktop
});
