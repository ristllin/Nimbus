// Lane E2-Z74: the Models page says WHICH key is set (its last four characters, the most
// the device sends; none for a key shorter than twelve) and where it is used, then whose it
// is when the provider said so this boot (Anthropic's organization and workspace, OpenAI's
// organization). A provider that tells nothing shows no owner line at all.
//
// T4 (host) tier: /api/orch is overridden with a payload in buildOrchState's shape. Each
// state is captured at desktop and phone width; set E2Z74_SHOTS to a folder to keep them.
import { test, expect } from '@playwright/test';
import { seedToken, openApp } from './_helpers.mjs';

const prov = (hasKey, extra) => ({
  hasKey, verify: hasKey ? 1 : -1, vts: hasKey ? 1700000000 : 0,
  orchModel: '', subModel: '', choices: '', ...(extra || {}),
});

function orchPayload(over) {
  return {
    running: true,
    providers: {
      cumulo: prov(false),
      openai: prov(true, { keyTail: 'wxyz' }),
      anthropic: prov(true, { keyTail: 'q7Ab' }),
      mistral: prov(true),   // a key shorter than twelve characters: no tail
      zai: prov(false),
    },
    cust: { base: 'https://proxy.example/v1', conv: 'openai', model: 'm', hasKey: true, keyTail: 'c0de' },
    orchHost: '', orchHostEff: 'anthropic',
    provPrio: 'anthropic,openai', subPrio: 'openai',
    sttProv: 'openai', ttsOn: false, ttsProv: 'openai', ttsVoice: '',
    theme: 'nimbus', hasTav: true, tavTail: 'tv42', hasTg: false,
    tgAllow: '', tgBot: '', tgLive: false, tgVerify: -1, tgVts: 0,
    tavVerify: 1, tavVts: 1700000000,
    fetchPol: 'ask', compactKB: 0, loopRounds: 0, loopDeadline: '', orchLoop: false,
    orchTrace: false, midFail: 0, tlsSlots: 1, tlsVerify: 1,
    modInbound: 0, modOutbound: 0, modInjection: 0,
    sfxLvlN: 2, sfxLvlO: 2, sfxTheme: 'terran', sfxVol: 60, sfxTier: 'basic', sfxSync: 'idle',
    usage: { sessIn: 0, sessOut: 0, turns: 0, lastIn: 0, lastOut: 0, byProvider: [] },
    jobs: [],
    ...(over || {}),
  };
}

async function openModels(page, payload) {
  await page.route('**/api/orch', (route) =>
    route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(payload) }));
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=llm]').click();
  await page.locator('#subpane-llm details.setgroup').first().locator('summary').click();
  await expect(page.locator('#provs .provrow').first()).toBeVisible();
}

async function shot(page, testInfo, name) {
  const dir = process.env.E2Z74_SHOTS;
  if (!dir) return;
  await page.locator('#subpane-llm').screenshot({ path: `${dir}/${testInfo.project.name}-${name}.png` });
}

test('a set key shows its last four characters and where it is used', async ({ page }, testInfo) => {
  await openModels(page, orchPayload());
  await expect(page.locator('#kinfo_anthropic')).toHaveText('Key set, ends in q7Ab. In use: primary provider, fallback order.');
  await expect(page.locator('#kinfo_openai')).toHaveText('Key set, ends in wxyz. In use: fallback order, sessions.');
  await expect(page.locator('#kinfo_cumulo')).toHaveText('');
  await expect(page.locator('#kown_openai')).toBeHidden();   // nothing heard: no owner line
  await shot(page, testInfo, '1-tail');
});

test('a short key shows that it is set and no characters', async ({ page }, testInfo) => {
  await openModels(page, orchPayload());
  await expect(page.locator('#kinfo_mistral')).toHaveText('Key set.');
  await page.locator('#prov_mistral').scrollIntoViewIfNeeded();
  await shot(page, testInfo, '2-short');
});

test('an organization and workspace the provider named are shown under the key', async ({ page }, testInfo) => {
  const p = orchPayload();
  p.providers.anthropic.keyOrg = '0d0e7a3b-52f1-4c7e-9a51-3f6f2f7c1b9e';
  p.providers.anthropic.keyWs = 'wrkspc_01AbCdEfGhJkLmNpQrStUvWx';
  p.providers.openai.keyOrg = 'org-madeup123';
  await openModels(page, p);
  await expect(page.locator('#kown_anthropic')).toHaveText(
    'Organization: 0d0e7a3b-52f1-4c7e-9a51-3f6f2f7c1b9e, workspace: wrkspc_01AbCdEfGhJkLmNpQrStUvWx');
  await expect(page.locator('#kown_openai')).toHaveText('Organization: org-madeup123');
  await page.locator('#prov_anthropic').scrollIntoViewIfNeeded();
  await shot(page, testInfo, '3-owner');
});

test('a provider that tells nothing shows no owner line', async ({ page }, testInfo) => {
  const p = orchPayload();
  p.providers.anthropic.keyOrg = 'org-a';
  await openModels(page, p);
  for (const n of ['mistral', 'zai', 'cumulo', 'openai']) await expect(page.locator('#kown_' + n)).toBeHidden();
  await expect(page.locator('#kown_anthropic')).toHaveText('Organization: org-a');
  await expect(page.locator('#subpane-llm')).not.toContainText('unknown');
  await page.locator('#prov_mistral').scrollIntoViewIfNeeded();
  await shot(page, testInfo, '4-silent');
});

test('the custom endpoint and web-search keys show their tails too', async ({ page }, testInfo) => {
  await openModels(page, orchPayload());
  await page.locator('#subpane-llm details.setgroup').nth(1).locator('summary').click();
  await expect(page.locator('#custKeyInfo')).toHaveText('Key set, ends in c0de.');
  await page.locator('#custKeyInfo').scrollIntoViewIfNeeded();
  await shot(page, testInfo, '5-custom');
  await page.locator('.subtab[data-sp=tools]').click();
  await expect(page.locator('#tavKeyInfo')).toHaveText('Key set, ends in tv42.');
});
