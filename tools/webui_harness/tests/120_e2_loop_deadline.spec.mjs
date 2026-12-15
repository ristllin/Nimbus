// Lane E2-PAR1 (review par-rules-1): on engine 2 a routine run is bounded by the owner's loop deadline
// (orchLoopDlS), so the Tools page keeps the "Time limit, seconds" control there and says under it what it
// bounds; a setting engine 2 does not read at all (Record tool calls) stays hidden with its one line.
//
// T4 (host) tier: /api/orch is overridden with an engine-2 payload carrying the device's inert rows.
import { test, expect } from '@playwright/test';
import { seedToken, openApp } from './_helpers.mjs';

const kLine = 'On the new engine this bounds each routine run (never under 180 s); Hard time limit below bounds a turn.';

const prov = (hasKey) => ({ hasKey, verify: hasKey ? 1 : -1, vts: hasKey ? 1700000000 : 0, orchModel: '', subModel: '', choices: '' });

// The shape buildOrchState sends (74_key_tail_owner.spec.mjs), on engine 2 with the device's inert rows.
function orchPayload() {
  return {
    running: true,
    providers: { cumulo: prov(false), openai: prov(false), anthropic: prov(true), mistral: prov(false), zai: prov(false) },
    cust: { base: '', conv: 'openai', model: '', hasKey: false },
    orchHost: '', orchHostEff: 'anthropic', provPrio: 'anthropic', subPrio: '',
    sttProv: 'openai', ttsOn: false, ttsProv: 'openai', ttsVoice: '',
    theme: 'nimbus', hasTav: false, hasTg: false, tgAllow: '', tgBot: '', tgLive: false, tgVerify: -1, tgVts: 0,
    tavVerify: -1, tavVts: 0,
    fetchPol: 'ask', compactKB: 0, loopRounds: 8, loopDeadline: 600, orchLoop: false,
    orchTrace: false, midFail: 0, tlsSlots: 1, tlsVerify: 1,
    modInbound: 0, modOutbound: 0, modInjection: 0,
    sfxLvlN: 2, sfxLvlO: 2, sfxTheme: 'terran', sfxVol: 60, sfxTier: 'basic', sfxSync: 'idle',
    usage: { sessIn: 0, sessOut: 0, turns: 0, lastIn: 0, lastOut: 0, byProvider: [] },
    jobs: [],
    engine: 2,
    inert: [
      ['orchTrace', 'The new engine always keeps the record of each turn; this switch does nothing there.', 0],
      ['loopDeadline', kLine, -1],
    ],
  };
}

test('engine 2 keeps the loop deadline control and says it bounds each routine run', async ({ page }) => {
  await page.route('**/api/orch', (route) =>
    route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(orchPayload()) }));
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=tools]').click();
  const group = page.locator('#subpane-tools details.setgroup', { hasText: 'Tool use' });
  await group.locator('summary').click();
  await expect(page.locator('#loopDeadline')).toBeVisible();
  await expect(group.getByText(kLine)).toBeVisible();
  await expect(page.locator('#orchTrace')).toBeHidden();   // the inert switch stays hidden
});
