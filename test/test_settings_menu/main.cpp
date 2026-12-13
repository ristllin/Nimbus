#include <unity.h>

#include <cstdio>
#include <string>

#include "nimbus/settings_menu.h"

using namespace nimbus;

void setUp() {}
void tearDown() {}

// --- helpers ---------------------------------------------------------------

static solide::menu::MenuView viewOf(const SettingsMenu& m) {
  solide::menu::MenuView v;
  m.view(v);
  return v;
}

static bool contains(const std::string& hay, const char* needle) {
  return hay.find(needle) != std::string::npos;
}

// Rotate CW `n` times.
static void cw(SettingsMenu& m, int n) {
  for (int i = 0; i < n; ++i) m.onRotate(+1);
}

// --- lifecycle -------------------------------------------------------------

static void test_open_close_visibility() {
  Config c;
  SettingsMenu m(c);
  TEST_ASSERT_FALSE(m.isOpen());
  TEST_ASSERT_FALSE(viewOf(m).visible);

  m.open();
  TEST_ASSERT_TRUE(m.isOpen());
  auto v = viewOf(m);
  TEST_ASSERT_TRUE(v.visible);
  TEST_ASSERT_EQUAL(16, int(v.items.size()));  // Mode, Profile, Tune, Connectivity, Sound, Theme, Saver, Update, Reset, Self-test, Battery, SD, Restart, Power off, Display >, Done
  TEST_ASSERT_EQUAL(0, v.selected);

  m.close();
  TEST_ASSERT_FALSE(m.isOpen());
}

// Rotation wraps at both ends of the Main list.
static void test_rotate_wraps() {
  Config c;
  SettingsMenu m(c);
  m.open();
  const int n = 16;   // Main rows (incl. Self-test + Battery + SD + Restart + Power off + Display flip)

  cw(m, n);  // full loop
  TEST_ASSERT_EQUAL(0, viewOf(m).selected);

  m.onRotate(-1);  // wrap backward past 0 -> last
  TEST_ASSERT_EQUAL(n - 1, viewOf(m).selected);
  m.onRotate(+1);  // wrap forward -> 0
  TEST_ASSERT_EQUAL(0, viewOf(m).selected);
}

// --- descend / ascend ------------------------------------------------------

static void test_click_descends_back_ascends() {
  Config c;
  SettingsMenu m(c);
  m.open();

  // Descend into Tune (row 2).
  cw(m, 2);
  m.onClick();
  auto v = viewOf(m);
  TEST_ASSERT_EQUAL(kParamCount + 1, int(v.items.size()));  // params + Back
  TEST_ASSERT_TRUE(contains(v.title, "Customize"));

  // Back ascends and restores the cursor to the Tune row.
  m.onLongPress();
  v = viewOf(m);
  TEST_ASSERT_EQUAL(16, int(v.items.size()));
  TEST_ASSERT_EQUAL(2, v.selected);

  // Long-press at Main closes.
  m.onLongPress();
  TEST_ASSERT_FALSE(m.isOpen());
}

// The Back row inside a sub-list ascends, restoring the parent cursor.
static void test_back_row_ascends() {
  Config c;
  SettingsMenu m(c);
  m.open();
  cw(m, 1);       // Profile row
  m.onClick();    // -> ProfilePick (cursor starts on current profile)
  const int backRow = kProfileCount;  // profiles occupy 0..kProfileCount-1
  while (viewOf(m).selected != backRow) m.onRotate(+1);
  m.onClick();    // Back -> Main, cursor restored to the Profile row
  auto v = viewOf(m);
  TEST_ASSERT_TRUE(contains(v.title, "Settings"));
  TEST_ASSERT_EQUAL(1, v.selected);
}

// --- profile change --------------------------------------------------------

static void test_profile_change_applies_to_config() {
  Config c;
  c.setProfile(ProfileId::Balanced);
  SettingsMenu m(c);
  m.open();

  // Move to the Profile row (row 1) and open the picker.
  while (viewOf(m).selected != 1) m.onRotate(+1);
  m.onClick();  // -> ProfilePick, cursor on the current profile (Balanced=1)
  TEST_ASSERT_EQUAL(int(ProfileId::Balanced), viewOf(m).selected);

  // Select Desk (index 2).
  while (viewOf(m).selected != int(ProfileId::Desk)) m.onRotate(+1);
  m.onClick();

  TEST_ASSERT_EQUAL(int(ProfileId::Desk), int(c.profile()));
  TEST_ASSERT_TRUE(m.dirty());
  // effective() now reflects Desk presets.
  TEST_ASSERT_EQUAL(presetValue(ProfileId::Desk, Param::RingBrightness),
                    c.effective(Param::RingBrightness));
  // Back at Main on the Profile row.
  TEST_ASSERT_EQUAL(1, viewOf(m).selected);
}

// Switching profile preserves sparse overrides (the whole point of the model).
static void test_profile_switch_preserves_overrides() {
  Config c;
  c.setProfile(ProfileId::Balanced);
  c.setOverride(Param::AttnLedIndex, 22);
  SettingsMenu m(c);
  m.open();
  while (viewOf(m).selected != 1) m.onRotate(+1);
  m.onClick();  // ProfilePick
  while (viewOf(m).selected != int(ProfileId::Desk)) m.onRotate(+1);
  m.onClick();
  TEST_ASSERT_TRUE(c.hasOverride(Param::AttnLedIndex));
  TEST_ASSERT_EQUAL(22, c.effective(Param::AttnLedIndex));
}

// --- tuning a param --------------------------------------------------------

// Navigate Main -> Tune -> edit the given param. Returns with cursor on the
// value row of the Edit screen (not yet adjusting).
static void gotoEdit(SettingsMenu& m, Param p) {
  m.open();
  while (viewOf(m).selected != 2) m.onRotate(+1);  // Tune row
  m.onClick();                                     // TuneList
  while (viewOf(m).selected != int(p)) m.onRotate(+1);
  m.onClick();                                     // Edit
}

// gotoEdit + click the value row to enter the adjusting sub-mode.
static void gotoAdjust(SettingsMenu& m, Param p) {
  gotoEdit(m, p);
  m.onClick();  // value row -> adjusting
}

static void test_tune_sets_override_and_dirty() {
  Config c;
  c.setProfile(ProfileId::Balanced);
  SettingsMenu m(c);
  TEST_ASSERT_FALSE(c.hasOverride(Param::RingBrightness));

  gotoAdjust(m, Param::RingBrightness);
  m.clearDirty();  // isolate the edit's dirty flip
  const int32_t before = c.effective(Param::RingBrightness);  // 30

  m.onRotate(+1);  // +step (5)
  TEST_ASSERT_TRUE(m.dirty());
  TEST_ASSERT_TRUE(c.hasOverride(Param::RingBrightness));
  TEST_ASSERT_EQUAL(before + 5, c.effective(Param::RingBrightness));

  // The Edit screen now shows a Clear override row (3 items).
  TEST_ASSERT_EQUAL(3, int(viewOf(m).items.size()));
}

// Int params clamp at their bounds; no wrap.
static void test_tune_clamps_at_bounds() {
  Config c;
  c.setProfile(ProfileId::Balanced);
  SettingsMenu m(c);
  gotoAdjust(m, Param::RingBrightness);  // Int, max 255, step 5

  for (int i = 0; i < 100; ++i) m.onRotate(+1);  // push past max
  TEST_ASSERT_EQUAL(255, c.effective(Param::RingBrightness));
  for (int i = 0; i < 100; ++i) m.onRotate(-1);  // push past min
  TEST_ASSERT_EQUAL(0, c.effective(Param::RingBrightness));
}

// AttnHue: -1 (auto) is the min sentinel; stepping down from 0 lands on auto.
static void test_attn_hue_auto_sentinel_boundary() {
  Config c;
  c.setProfile(ProfileId::Balanced);
  SettingsMenu m(c);
  gotoAdjust(m, Param::AttnHue);  // starts at -1 (auto)
  TEST_ASSERT_EQUAL(-1, c.effective(Param::AttnHue));
  TEST_ASSERT_TRUE(contains(viewOf(m).items[0], "Auto"));

  m.onRotate(+1);  // -1 + 8 clamped? -1+8 = 7
  TEST_ASSERT_EQUAL(7, c.effective(Param::AttnHue));
  m.onRotate(-1);  // 7 - 8 = -1 (clamped to min)
  TEST_ASSERT_EQUAL(-1, c.effective(Param::AttnHue));
  m.onRotate(-1);  // already at min, stays
  TEST_ASSERT_EQUAL(-1, c.effective(Param::AttnHue));
}

// Enum params (AttnAnim over ring::Anim 0..5) cycle with wrap.
static void test_enum_param_wraps() {
  Config c;
  c.setProfile(ProfileId::Balanced);
  SettingsMenu m(c);
  gotoAdjust(m, Param::AttnAnim);  // preset 2 (breathe)
  TEST_ASSERT_EQUAL(2, c.effective(Param::AttnAnim));

  for (int i = 0; i < 4; ++i) m.onRotate(+1);  // 2 ->3->4->5->0 (wrap at 5)
  TEST_ASSERT_EQUAL(0, c.effective(Param::AttnAnim));
  m.onRotate(-1);  // 0 -> 5 (wrap)
  TEST_ASSERT_EQUAL(5, c.effective(Param::AttnAnim));
}

// The value row is a two-state control: rotation only edits while "adjusting".
static void test_adjust_submode_gates_rotation() {
  Config c;
  c.setProfile(ProfileId::Balanced);
  SettingsMenu m(c);
  gotoEdit(m, Param::RingBrightness);  // cursor on value row, NOT adjusting

  // Not adjusting: rotation moves the cursor, never the value. With no override
  // yet, Edit has {value, Back} = 2 rows.
  const int32_t v0 = c.effective(Param::RingBrightness);
  m.onRotate(+1);
  TEST_ASSERT_EQUAL(1, viewOf(m).selected);          // moved to Back
  TEST_ASSERT_EQUAL(v0, c.effective(Param::RingBrightness));
  TEST_ASSERT_FALSE(c.hasOverride(Param::RingBrightness));

  // Back to the value row, click to enter adjusting, then rotate edits.
  m.onRotate(-1);
  TEST_ASSERT_EQUAL(0, viewOf(m).selected);
  m.onClick();                                        // enter adjusting
  m.onRotate(+1);
  TEST_ASSERT_EQUAL(v0 + 5, c.effective(Param::RingBrightness));

  // A long-press exits adjusting but stays in Edit (does not ascend).
  m.onLongPress();
  TEST_ASSERT_EQUAL(3, int(viewOf(m).items.size()));  // value, Clear, Back -> still Edit
  // Now rotation moves the cursor again.
  m.onRotate(+1);
  TEST_ASSERT_EQUAL(1, viewOf(m).selected);
}

// Clearing an override from the Edit screen falls back to the preset and drops
// the Clear row without leaving the cursor dangling.
static void test_clear_override_row() {
  Config c;
  c.setProfile(ProfileId::Balanced);
  c.setOverride(Param::RingFps, 55);
  SettingsMenu m(c);
  gotoEdit(m, Param::RingFps);
  TEST_ASSERT_EQUAL(3, int(viewOf(m).items.size()));  // value, Clear, Back

  m.onRotate(+1);                 // move cursor off the value row -> Clear row
  TEST_ASSERT_EQUAL(1, viewOf(m).selected);
  m.onClick();                    // Clear override

  TEST_ASSERT_FALSE(c.hasOverride(Param::RingFps));
  TEST_ASSERT_EQUAL(presetValue(ProfileId::Balanced, Param::RingFps),
                    c.effective(Param::RingFps));
  // Clear row gone -> 2 items, cursor clamped in range.
  auto v = viewOf(m);
  TEST_ASSERT_EQUAL(2, int(v.items.size()));
  TEST_ASSERT_TRUE(v.selected < 2);
}

// --- reset -----------------------------------------------------------------

static void test_reset_clears_all_overrides() {
  Config c;
  c.setProfile(ProfileId::Balanced);
  c.setOverride(Param::RingFps, 5);
  c.setOverride(Param::DwellMs, 1000);
  SettingsMenu m(c);
  m.open();
  while (viewOf(m).selected != 8) m.onRotate(+1);  // Reset row (Main row 8)
  m.onClick();                                     // -> Reset picker
  TEST_ASSERT_EQUAL(3, int(viewOf(m).items.size()));
  m.onClick();                                     // Reset settings -> ConfirmReset
  auto v = viewOf(m);
  TEST_ASSERT_EQUAL(2, int(v.items.size()));
  TEST_ASSERT_EQUAL(0, v.selected);  // defaults to "No"

  m.onRotate(+1);  // -> Yes
  m.onClick();

  TEST_ASSERT_FALSE(c.hasOverride(Param::RingFps));
  TEST_ASSERT_FALSE(c.hasOverride(Param::DwellMs));
  TEST_ASSERT_TRUE(m.dirty());
  // effective values back to presets.
  TEST_ASSERT_EQUAL(presetValue(ProfileId::Balanced, Param::RingFps),
                    c.effective(Param::RingFps));
  // Back at Main.
  TEST_ASSERT_EQUAL(16, int(viewOf(m).items.size()));
}

// The Reset row opens a picker: "Reset settings" keeps the old overrides-only
// contract, "Factory reset" arms the device-drained full erase (NVS + the SD
// memory store). The class rules from the other destructive confirms hold here
// too: the confirm defaults to Cancel, both ways out latch nothing, and
// confirming raises ONLY factoryResetRequested_ (owner report 2026-09-29: the
// old single reset read as a factory reset but left Wi-Fi passwords and
// paired computers on the board).
static void test_factory_reset_picker_and_confirm() {
  Config c;
  c.setOverride(Param::RingFps, 5);   // factory must not touch overrides itself
  SettingsMenu m(c);
  m.open();
  while (viewOf(m).selected != 8) m.onRotate(+1);
  TEST_ASSERT_EQUAL_STRING("Reset >", viewOf(m).items[8].c_str());
  m.onClick();                        // -> picker
  auto pk = viewOf(m);
  TEST_ASSERT_EQUAL_STRING("Settings > Reset", pk.title.c_str());
  TEST_ASSERT_EQUAL(3, int(pk.items.size()));
  TEST_ASSERT_EQUAL_STRING("Reset settings", pk.items[0].c_str());
  TEST_ASSERT_EQUAL_STRING("Factory reset", pk.items[1].c_str());
  TEST_ASSERT_EQUAL_STRING("< Back", pk.items[2].c_str());

  // No-thrash: enter + cancel the factory confirm both ways; nothing latches
  // and the cursor comes back to the SAME Factory reset row.
  for (int i = 0; i < 2; ++i) {
    while (viewOf(m).selected != 1) m.onRotate(+1);
    m.onClick();                      // -> ConfirmFactory
    auto cf = viewOf(m);
    TEST_ASSERT_EQUAL_STRING("Settings > Factory reset?", cf.title.c_str());
    TEST_ASSERT_EQUAL(2, int(cf.items.size()));
    TEST_ASSERT_EQUAL_STRING("Cancel", cf.items[0].c_str());
    TEST_ASSERT_EQUAL_STRING("Erase everything", cf.items[1].c_str());
    TEST_ASSERT_EQUAL(0, cf.selected);   // never one accidental click from erasing
    TEST_ASSERT_FALSE(m.factoryResetRequested());
    if (i == 0) m.onClick();          // Cancel via row 0
    else        m.onLongPress();      // Cancel via the back gesture
    TEST_ASSERT_FALSE(m.factoryResetRequested());
    TEST_ASSERT_EQUAL(1, viewOf(m).selected);   // no cursor drift
  }

  // Confirm: ONLY the factory flag rises, the menu closes, nothing dirtied,
  // overrides untouched (the device erases NVS wholesale on the drain - the
  // menu itself must not erase anything inline).
  m.onClick();                        // re-enter confirm
  m.onRotate(+1);                     // -> Erase everything
  m.onClick();
  TEST_ASSERT_TRUE(m.factoryResetRequested());
  TEST_ASSERT_FALSE(m.resetRequested());        // class isolation, both directions
  TEST_ASSERT_FALSE(m.restartRequested());
  TEST_ASSERT_FALSE(m.powerOffRequested());
  TEST_ASSERT_FALSE(m.isOpen());                // the reset UX owns the screen now
  TEST_ASSERT_FALSE(m.dirty());                 // a device action, not Config state
  TEST_ASSERT_TRUE(c.hasOverride(Param::RingFps));
  m.clearFactoryResetRequest();
  TEST_ASSERT_FALSE(m.factoryResetRequested());
}

// And the mirror: walking the settings-only confirm never arms the factory flag.
static void test_settings_reset_never_arms_factory() {
  Config c;
  c.setOverride(Param::RingFps, 5);
  SettingsMenu m(c);
  m.open();
  while (viewOf(m).selected != 8) m.onRotate(+1);
  m.onClick();      // picker
  m.onClick();      // Reset settings -> confirm
  m.onRotate(+1);   // -> Reset all
  m.onClick();
  TEST_ASSERT_TRUE(m.resetRequested());
  TEST_ASSERT_FALSE(m.factoryResetRequested());
  TEST_ASSERT_FALSE(c.hasOverride(Param::RingFps));
}

// The Sounds/Voice rows cycle in place (no submenu) and mark the menu dirty,
// mirroring the Mode-toggle contract: the device persists on dirty().
static void test_sfx_rows_cycle() {
  Config c;
  SettingsMenu m(c);
  m.open();
  m.setSfxLevel(0);
  m.setSfxVoice(0);
  m.clearDirty();
  // The audible rows live in the Sound submenu (Main row 4).
  cw(m, 4);
  TEST_ASSERT_TRUE(contains(viewOf(m).items[4], "Sound >"));
  m.onClick();                                     // -> Sound submenu
  TEST_ASSERT_TRUE(contains(viewOf(m).title, "Sound"));
  TEST_ASSERT_TRUE(contains(viewOf(m).items[0], "Sound effects: Off"));
  m.onClick();
  TEST_ASSERT_EQUAL(1, m.sfxLevel());
  TEST_ASSERT_TRUE(m.dirty());
  TEST_ASSERT_TRUE(contains(viewOf(m).items[0], "Low"));
  m.onClick(); m.onClick(); m.onClick();          // Medium -> High -> Off
  TEST_ASSERT_EQUAL(0, m.sfxLevel());
  // Sound theme row: one theme today - clicking cycles in place (stays Pulse),
  // still marks dirty so a future multi-theme cycle keeps this contract.
  cw(m, 1);
  TEST_ASSERT_TRUE(contains(viewOf(m).items[1], "Pulse"));
  m.onClick();
  TEST_ASSERT_EQUAL(0, m.sfxVoice());
  TEST_ASSERT_TRUE(contains(viewOf(m).items[1], "Pulse"));
  m.onClick(); m.onClick();
  TEST_ASSERT_EQUAL(0, m.sfxVoice());
  // Volume row (Sound row 2): CLASSIC adjust (owner 2026-07-13) - click captures
  // rotation (rotate = +/-5, ring gauge echoes), click again releases; the
  // cursor does NOT move while captured.
  cw(m, 1);                                        // Sound theme(1) -> Volume(2)
  m.setSfxVolume(50);
  TEST_ASSERT_TRUE(contains(viewOf(m).items[2], "Volume: 50%"));
  m.onClick();                                     // capture
  TEST_ASSERT_TRUE(m.valueAdjusting());
  TEST_ASSERT_EQUAL(50, m.adjustValuePct());
  m.onRotate(+1); m.onRotate(+1);                  // +10
  TEST_ASSERT_EQUAL(60, m.sfxVolume());
  TEST_ASSERT_EQUAL(2, viewOf(m).selected);        // cursor pinned while captured
  m.onRotate(-1);
  TEST_ASSERT_EQUAL(55, m.sfxVolume());
  TEST_ASSERT_TRUE(m.dirty());
  m.onClick();                                     // release
  TEST_ASSERT_FALSE(m.valueAdjusting());
  m.onRotate(+1);                                  // rotation moves the cursor again
  TEST_ASSERT_EQUAL(3, viewOf(m).selected);
  // Back returns to Main with the cursor on the Sound row.
  m.onLongPress();
  TEST_ASSERT_EQUAL(4, viewOf(m).selected);
}

// The LED-theme submenu: pick a theme, dirty flips, themeSlug() reflects it.
static void test_theme_picker() {
  Config c;
  SettingsMenu m(c);
  m.setTheme(0);   // seed the first theme (teal)
  m.open();
  while (viewOf(m).selected != 5) m.onRotate(+1);  // LED theme row (Mode,Profile,Tune,Conn,Reset,LED theme,Close)
  auto v = viewOf(m);
  TEST_ASSERT_TRUE(v.items[5].rfind("Theme:", 0) == 0);
  m.onClick();     // -> ThemePick
  v = viewOf(m);
  TEST_ASSERT_EQUAL_STRING("Settings > Theme", v.title.c_str());
  TEST_ASSERT_EQUAL(themeCount() + 1, int(v.items.size()));  // themes + Back
  TEST_ASSERT_FALSE(m.dirty());
  m.onRotate(+1); m.onRotate(+1);  // move to theme index 2
  m.onClick();                     // select it
  TEST_ASSERT_TRUE(m.dirty());
  TEST_ASSERT_EQUAL(2, m.theme());
  TEST_ASSERT_EQUAL_STRING(themeAt(2).c_str(), m.themeSlug().c_str());
  TEST_ASSERT_EQUAL(5, viewOf(m).selected);  // back on Main, cursor on the theme row
}

// Reset "No" leaves overrides untouched.
static void test_reset_no_keeps_overrides() {
  Config c;
  c.setOverride(Param::RingFps, 5);
  SettingsMenu m(c);
  m.open();
  // Walk the REAL path (the old version rotated to index 4, which had rotted
  // onto the Sound row when Main grew, so it asserted nothing).
  while (viewOf(m).selected != 8) m.onRotate(+1);  // Reset row
  m.onClick();      // -> Reset picker
  m.onClick();      // Reset settings -> ConfirmReset, cursor on No
  m.onClick();      // confirm No: back to the picker
  TEST_ASSERT_TRUE(c.hasOverride(Param::RingFps));
  TEST_ASSERT_FALSE(m.resetRequested());
}

// --- mode toggle -----------------------------------------------------------

static void test_mode_toggle() {
  Config c;
  SettingsMenu m(c);
  m.setMode(Mode::Notifier);
  m.open();
  TEST_ASSERT_TRUE(contains(viewOf(m).items[0], "Notifier"));
  m.onClick();  // toggle Mode (cursor starts at row 0)
  TEST_ASSERT_EQUAL(int(Mode::Orchestrator), int(m.mode()));
  TEST_ASSERT_TRUE(m.dirty());
  TEST_ASSERT_TRUE(contains(viewOf(m).items[0], "Orchestrator"));
  // Toggling stays on Main, cursor unchanged.
  TEST_ASSERT_EQUAL(0, viewOf(m).selected);
}

// --- connectivity submenu + config QR --------------------------------------

// Main "Connectivity" (row 3) opens a submenu whose QR and recovery-code rows
// enter honest full-screen destinations: no clipped credential and no chevron
// that does nothing. Both are view-only and any event returns to Connectivity.
static void test_connectivity_and_config_qr() {
  Config c;
  SettingsMenu m(c);
  m.open();
  TEST_ASSERT_FALSE(m.showingConfigQr());

  // Connectivity is Main row 3 (Mode, Power profile, Tune, Connectivity, Reset, Close).
  while (viewOf(m).selected != 3) m.onRotate(+1);
  TEST_ASSERT_TRUE(contains(viewOf(m).items[3], "Connectivity"));
  m.onClick();  // -> Connectivity submenu
  auto v = viewOf(m);
  TEST_ASSERT_TRUE(contains(v.title, "Connectivity"));
  TEST_ASSERT_EQUAL(8, int(v.items.size()));           // WiFi + Bluetooth + Forget + Re-probe SD + Sign-in QR + Token + Cloud + Back
  TEST_ASSERT_TRUE(contains(v.items[0], "Wi-Fi"));
  TEST_ASSERT_TRUE(contains(v.items[1], "Bluetooth"));
  TEST_ASSERT_TRUE(contains(v.items[2], "Forget"));
  TEST_ASSERT_TRUE(contains(v.items[3], "Rescan SD card"));
  TEST_ASSERT_TRUE(contains(v.items[4], "Sign-in QR"));
  TEST_ASSERT_TRUE(contains(v.items[5], "Device sign-in code"));   // canonical (CUM-45)
  TEST_ASSERT_TRUE(contains(v.items[5], ">"));             // real full-screen destination
  // Cloud link code (CUM-48 #4): appended enum, RENDERED before Back at index 6.
  TEST_ASSERT_TRUE(contains(v.items[6], "Cloud link code"));
  TEST_ASSERT_TRUE(contains(v.items[6], ">"));
  TEST_ASSERT_EQUAL_STRING("< Back", v.items[7].c_str());  // Back still last, now index 7

  // Config via QR (row 4) -> ConfigQr full-screen state.
  while (viewOf(m).selected != 4) m.onRotate(+1);          // -> Config via QR
  m.onClick();
  TEST_ASSERT_TRUE(m.showingConfigQr());
  TEST_ASSERT_TRUE(viewOf(m).items.empty());               // device draws the QR
  TEST_ASSERT_FALSE(m.dirty());                             // view-only
  TEST_ASSERT_TRUE(contains(viewOf(m).title, "Sign-in QR"));

  // Every event dismisses back to the Connectivity submenu (not Main).
  m.onRotate(+1);
  TEST_ASSERT_FALSE(m.showingConfigQr());
  TEST_ASSERT_TRUE(contains(viewOf(m).title, "Connectivity"));
  TEST_ASSERT_EQUAL(4, viewOf(m).selected);                // cursor on Config via QR (row 4)

  m.onClick();  TEST_ASSERT_TRUE(m.showingConfigQr());     // re-enter
  m.onClick();  TEST_ASSERT_FALSE(m.showingConfigQr());    // click dismisses
  m.onClick();  TEST_ASSERT_TRUE(m.showingConfigQr());     // re-enter
  m.onLongPress(); TEST_ASSERT_FALSE(m.showingConfigQr()); // long-press dismisses

  // Token row (5) opens a full-screen exact value, then returns to itself.
  while (viewOf(m).selected != 5) m.onRotate(+1);          // Token
  m.onClick();
  TEST_ASSERT_TRUE(m.showingTokenDetail());
  TEST_ASSERT_TRUE(viewOf(m).items.empty());
  TEST_ASSERT_TRUE(contains(viewOf(m).title, "Device sign-in code"));   // canonical (CUM-45)
  TEST_ASSERT_FALSE(m.dirty());
  m.onClick();
  TEST_ASSERT_FALSE(m.showingTokenDetail());
  TEST_ASSERT_EQUAL(5, viewOf(m).selected);

  m.onClick(); TEST_ASSERT_TRUE(m.showingTokenDetail());
  m.onRotate(+1); TEST_ASSERT_FALSE(m.showingTokenDetail());
  TEST_ASSERT_EQUAL(5, viewOf(m).selected);

  m.onClick(); TEST_ASSERT_TRUE(m.showingTokenDetail());
  m.onLongPress(); TEST_ASSERT_FALSE(m.showingTokenDetail());
  TEST_ASSERT_EQUAL(5, viewOf(m).selected);

  // Back row (7, after the appended Cloud row) returns to Main on Connectivity.
  while (viewOf(m).selected != 7) m.onRotate(+1);          // Back
  m.onClick();
  TEST_ASSERT_TRUE(contains(viewOf(m).title, "Settings"));
  TEST_ASSERT_EQUAL(3, viewOf(m).selected);                // Connectivity row
}

// CUM-48 #4: the appended "Cloud link code" row (enum ConnCloud, rendered at
// visible index 6, before Back) maps correctly through connRowAt() and, in
// Orchestrator mode, raises the cloud-pair request the device drains
// (relay::requestOptIn + requestPair). Notifier mode is a no-op (the relay does
// not run there); the row never dirties config and never enters a menu state.
static void test_connectivity_cloud_link_row() {
  Config c;
  SettingsMenu m(c);

  // --- Orchestrator: click raises the request, stays on the row, not dirty ----
  m.setMode(Mode::Orchestrator);
  m.open();
  while (viewOf(m).selected != 3) m.onRotate(+1);          // Connectivity
  m.onClick();
  TEST_ASSERT_TRUE(m.showingConnectivity());
  while (viewOf(m).selected != 6) m.onRotate(+1);          // Cloud link code (index 6)
  TEST_ASSERT_TRUE(contains(viewOf(m).items[6], "Cloud link code"));
  TEST_ASSERT_TRUE(m.onCloudRow());                        // connRowAt(6) == ConnCloud
  TEST_ASSERT_FALSE(m.cloudPairRequested());
  m.onClick();
  TEST_ASSERT_TRUE(m.cloudPairRequested());                // device drains -> requestPair
  TEST_ASSERT_TRUE(m.showingConnectivity());               // stays on the row
  TEST_ASSERT_EQUAL(6, viewOf(m).selected);
  TEST_ASSERT_FALSE(m.dirty());                            // a request flag, not Config state
  m.clearCloudPairRequest();
  TEST_ASSERT_FALSE(m.cloudPairRequested());

  // --- Notifier: the same click is a no-op (relay never runs in Notifier) -----
  SettingsMenu n(c);
  n.setMode(Mode::Notifier);
  n.open();
  while (viewOf(n).selected != 3) n.onRotate(+1);
  n.onClick();
  while (viewOf(n).selected != 6) n.onRotate(+1);          // Cloud link code
  TEST_ASSERT_TRUE(n.onCloudRow());
  n.onClick();
  TEST_ASSERT_FALSE(n.cloudPairRequested());               // no-op in Notifier
  TEST_ASSERT_FALSE(n.dirty());
}

// CUM-48 #3: "Show code" on the Sign-in QR jumps to the full device sign-in code
// (TokenDetail), the same destination as Connectivity > Device sign-in code, and
// is a no-op anywhere else. Dismissing TokenDetail returns to the ConnToken row.
static void test_show_code_from_signin_qr() {
  Config c;
  SettingsMenu m(c);
  m.open();
  while (viewOf(m).selected != 3) m.onRotate(+1);          // Connectivity
  m.onClick();
  while (viewOf(m).selected != 4) m.onRotate(+1);          // Sign-in QR
  m.onClick();
  TEST_ASSERT_TRUE(m.showingConfigQr());

  m.showCode();                                            // the tap action
  TEST_ASSERT_FALSE(m.showingConfigQr());
  TEST_ASSERT_TRUE(m.showingTokenDetail());
  TEST_ASSERT_FALSE(m.dirty());                            // view-only

  // Any event dismisses TokenDetail back to the Device-sign-in-code row.
  m.onClick();
  TEST_ASSERT_FALSE(m.showingTokenDetail());
  TEST_ASSERT_TRUE(m.showingConnectivity());
  TEST_ASSERT_EQUAL(5, viewOf(m).selected);                // ConnToken row

  // showCode() is inert off the Sign-in QR (guards a stale tap).
  m.showCode();
  TEST_ASSERT_TRUE(m.showingConnectivity());
  TEST_ASSERT_FALSE(m.showingTokenDetail());
}

// The Setup screen's code card (menu CLOSED) opens the same enlarged sign-in code
// the Connectivity row opens (TokenDetail). Any gesture there closes the menu again
// and asks the device to put the Setup screen back; nothing is dirtied, and the
// Connectivity path keeps its own dismissal (back to its row, no Setup request).
static void test_code_card_from_setup_screen() {
  Config c;
  const struct { const char* name; void (*dismiss)(SettingsMenu&); } ways[] = {
      {"click", [](SettingsMenu& m) { m.onClick(); }},
      {"rotate", [](SettingsMenu& m) { m.onRotate(+1); }},
      {"long-press", [](SettingsMenu& m) { m.onLongPress(); }},
      {"back", [](SettingsMenu& m) { m.onBack(); }},
  };
  for (const auto& w : ways) {
    SettingsMenu m(c);
    TEST_ASSERT_FALSE(m.isOpen());
    m.openCodeFromSetup();
    TEST_ASSERT_TRUE_MESSAGE(m.isOpen(), w.name);
    TEST_ASSERT_TRUE_MESSAGE(m.showingTokenDetail(), w.name);
    TEST_ASSERT_TRUE(viewOf(m).items.empty());
    TEST_ASSERT_TRUE(contains(viewOf(m).title, "Device sign-in code"));   // the same view
    TEST_ASSERT_FALSE(m.setupReturnRequested());
    TEST_ASSERT_TRUE(m.showingCodeFromSetup());
    w.dismiss(m);
    TEST_ASSERT_FALSE(m.showingCodeFromSetup());
    TEST_ASSERT_FALSE_MESSAGE(m.isOpen(), w.name);                         // back to Setup,
    TEST_ASSERT_TRUE_MESSAGE(m.setupReturnRequested(), w.name);           // not Settings
    TEST_ASSERT_FALSE_MESSAGE(m.dirty(), w.name);
    m.clearSetupReturnRequest();
    TEST_ASSERT_FALSE(m.setupReturnRequested());
  }

  // Swipe = several rotations in a row: the first closes the menu, the rest are
  // no-ops on the closed menu (never re-open, never wrap into another screen).
  SettingsMenu s(c);
  s.openCodeFromSetup();
  for (int i = 0; i < 5; i++) s.onRotate(-1);
  TEST_ASSERT_FALSE(s.isOpen());
  TEST_ASSERT_TRUE(s.setupReturnRequested());

  // The origin does not leak: after a Setup visit, the Connectivity row's own
  // TokenDetail still returns to its row and raises no Setup request.
  SettingsMenu m(c);
  m.openCodeFromSetup();
  m.onClick();
  m.clearSetupReturnRequest();
  m.open();
  while (viewOf(m).selected != 3) m.onRotate(+1);          // Connectivity
  m.onClick();
  while (viewOf(m).selected != 5) m.onRotate(+1);          // Device sign-in code
  m.onClick();
  TEST_ASSERT_TRUE(m.showingTokenDetail());
  TEST_ASSERT_FALSE(m.showingCodeFromSetup());   // the Setup hold does not own this one
  m.onClick();
  TEST_ASSERT_TRUE(m.showingConnectivity());
  TEST_ASSERT_EQUAL(5, viewOf(m).selected);
  TEST_ASSERT_FALSE(m.setupReturnRequested());

  // A close() while the Setup-origin code is showing (e.g. the device closing the
  // menu for a publish) drops the origin too: nothing to put back.
  SettingsMenu k(c);
  k.openCodeFromSetup();
  k.close();
  TEST_ASSERT_FALSE(k.setupReturnRequested());
  k.open();
  TEST_ASSERT_FALSE(k.showingTokenDetail());
}

// The Connectivity > Bluetooth row toggles bleEnabled() (menu-visible, device
// applies it live + persists), dirties, shows the on/off label, and stays put so
// the flip is visible. It never enters the ConfigQr state.
static void test_connectivity_bluetooth_toggle() {
  Config c;
  SettingsMenu m(c);
  m.setBleEnabled(true);
  m.open();
  while (viewOf(m).selected != 3) m.onRotate(+1);          // Connectivity
  m.onClick();                                             // -> submenu, cursor on WiFi (0)
  m.onRotate(+1);                                          // WiFi -> Bluetooth (row 1)
  TEST_ASSERT_EQUAL(1, viewOf(m).selected);
  TEST_ASSERT_TRUE(contains(viewOf(m).items[1], "Bluetooth: On"));

  m.onClick();                                             // toggle -> off
  TEST_ASSERT_FALSE(m.bleEnabled());
  TEST_ASSERT_TRUE(m.dirty());
  TEST_ASSERT_TRUE(m.showingConnectivity());               // stayed in the submenu
  TEST_ASSERT_EQUAL(1, viewOf(m).selected);                // stayed on the Bluetooth row
  TEST_ASSERT_TRUE(contains(viewOf(m).items[1], "Bluetooth: Off"));

  m.clearDirty();
  m.onClick();                                             // toggle -> on
  TEST_ASSERT_TRUE(m.bleEnabled());
  TEST_ASSERT_TRUE(m.dirty());
  TEST_ASSERT_TRUE(contains(viewOf(m).items[1], "Bluetooth: On"));
}

// Connectivity > Forget paired devices (row 1) raises the device-drained
// forgetBondsRequested() signal, stays on the row (so the new count is visible),
// and does NOT dirty the config (bonds live in NimBLE's NVS, not the Config).
static void test_connectivity_forget_paired() {
  Config c;
  SettingsMenu m(c);
  m.open();
  while (viewOf(m).selected != 3) m.onRotate(+1);          // Connectivity
  m.onClick();                                             // -> submenu, cursor on WiFi (0)
  m.onRotate(+1);                                          // WiFi -> Bluetooth (row 1)
  m.onRotate(+1);                                          // Bluetooth -> Forget (row 2)
  TEST_ASSERT_EQUAL(2, viewOf(m).selected);
  TEST_ASSERT_TRUE(contains(viewOf(m).items[2], "Forget"));
  TEST_ASSERT_TRUE(m.onForgetRow());
  TEST_ASSERT_FALSE(m.forgetBondsRequested());

  m.onClick();                                             // request forget
  TEST_ASSERT_TRUE(m.forgetBondsRequested());
  TEST_ASSERT_FALSE(m.dirty());                            // bonds aren't Config state
  TEST_ASSERT_TRUE(m.showingConnectivity());               // stayed in the submenu
  TEST_ASSERT_EQUAL(2, viewOf(m).selected);                // stayed on the Forget row

  m.clearForgetRequest();                                  // device drained it
  TEST_ASSERT_FALSE(m.forgetBondsRequested());
}

// Connectivity > Re-probe SD (row 3) raises the device-drained sdProbeRequested()
// signal (device calls memory::promoteSd() - SD.end()+begin()), stays on the row
// (so the new card state is visible), and does NOT dirty the config.
static void test_connectivity_sd_reprobe() {
  Config c;
  SettingsMenu m(c);
  m.open();
  while (viewOf(m).selected != 3) m.onRotate(+1);          // Connectivity
  m.onClick();                                             // -> submenu, cursor on WiFi (0)
  while (viewOf(m).selected != 3) m.onRotate(+1);          // -> Re-probe SD (row 3)
  TEST_ASSERT_TRUE(contains(viewOf(m).items[3], "Rescan SD card"));
  TEST_ASSERT_TRUE(m.onSdProbeRow());
  TEST_ASSERT_FALSE(m.sdProbeRequested());

  m.onClick();                                             // request re-probe
  TEST_ASSERT_TRUE(m.sdProbeRequested());
  TEST_ASSERT_FALSE(m.dirty());                            // SD mount isn't Config state
  TEST_ASSERT_TRUE(m.showingConnectivity());               // stayed in the submenu
  TEST_ASSERT_EQUAL(3, viewOf(m).selected);                // stayed on the Re-probe SD row

  m.clearSdProbeRequest();                                 // device drained it
  TEST_ASSERT_FALSE(m.sdProbeRequested());
}

// --- Wi-Fi: the on-device escape hatch -------------------------------------

// Main -> Connectivity -> click the Wi-Fi row (ConnWifi, index 0). Leaves the
// menu on the Wi-Fi submenu with the cursor on "Publish setup network".
static void gotoWifi(SettingsMenu& m) {
  m.open();
  while (viewOf(m).selected != 3) m.onRotate(+1);   // Connectivity
  m.onClick();                                     // -> submenu, cursor on Wi-Fi (0)
  m.onClick();                                     // -> Wi-Fi submenu
}

// THE bug this feature fixes: Connectivity > Wi-Fi was a read-only row whose
// click did nothing, so a device that could not join its network could only be
// recovered over USB. The row now opens a submenu - as a plain list on the
// EXISTING menu screen, not a new full-screen ScreenId (that number is mirrored
// positionally by the HIL harness).
static void test_wifi_row_opens_the_wifi_screen() {
  Config c;
  SettingsMenu m(c);
  m.open();
  while (viewOf(m).selected != 3) m.onRotate(+1);          // Connectivity
  m.onClick();
  TEST_ASSERT_EQUAL(0, viewOf(m).selected);                // cursor starts on Wi-Fi
  TEST_ASSERT_TRUE(m.onWifiRow());
  TEST_ASSERT_FALSE(m.showingWifi());

  m.onClick();                                             // was a no-op; now descends
  TEST_ASSERT_TRUE(m.showingWifi());
  TEST_ASSERT_FALSE(m.showingConnectivity());
  auto v = viewOf(m);
  TEST_ASSERT_EQUAL_STRING("Settings > Connectivity > Wi-Fi", v.title.c_str());
  TEST_ASSERT_EQUAL(4, int(v.items.size()));               // publish/choose/forget/Back
  TEST_ASSERT_EQUAL(0, v.selected);
  TEST_ASSERT_FALSE(m.dirty());                            // opening a screen changes nothing
  // A list screen, not one of the full-screen states.
  TEST_ASSERT_FALSE(m.showingConfigQr());
  TEST_ASSERT_FALSE(m.showingSelfTest());
  TEST_ASSERT_FALSE(m.showingBattery());

  m.onLongPress();                                         // back one level
  TEST_ASSERT_TRUE(m.showingConnectivity());
  TEST_ASSERT_EQUAL(0, viewOf(m).selected);                // cursor restored to Wi-Fi

  m.onClick();                                             // re-enter
  while (viewOf(m).selected != 3) m.onRotate(+1);          // the Back row
  m.onClick();
  TEST_ASSERT_TRUE(m.showingConnectivity());
  TEST_ASSERT_EQUAL(0, viewOf(m).selected);
}

// Copy is a contract on this surface: printable ASCII (the 5x7 font is
// 32-126), <=48 chars a line, "Wi-Fi" never "WiFi", sentence case.
static void test_wifi_menu_rows_wording() {
  Config c;
  SettingsMenu m(c);
  gotoWifi(m);
  auto v = viewOf(m);
  TEST_ASSERT_EQUAL(4, int(v.items.size()));
  TEST_ASSERT_EQUAL_STRING("Publish setup network", v.items[0].c_str());
  TEST_ASSERT_EQUAL_STRING("Choose network >", v.items[1].c_str());
  TEST_ASSERT_EQUAL_STRING("Forget network >", v.items[2].c_str());
  TEST_ASSERT_EQUAL_STRING("< Back", v.items[3].c_str());
  TEST_ASSERT_TRUE(contains(v.title, "Wi-Fi"));
  TEST_ASSERT_FALSE(contains(v.title, "WiFi"));
  TEST_ASSERT_TRUE(v.title.size() <= 48);
  for (const std::string& it : v.items) {
    TEST_ASSERT_FALSE(contains(it, "WiFi"));
    TEST_ASSERT_TRUE(it.size() <= 48);
    for (unsigned char ch : it) TEST_ASSERT_TRUE(ch >= 32 && ch <= 126);
  }
  // Each action row explains itself; the Back row shows no pane.
  TEST_ASSERT_FALSE(std::string(m.helpText()).empty());
  m.onRotate(+1);
  TEST_ASSERT_FALSE(std::string(m.helpText()).empty());
  m.onRotate(+1);
  TEST_ASSERT_FALSE(std::string(m.helpText()).empty());
  m.onRotate(+1);
  TEST_ASSERT_EQUAL_STRING("", m.helpText());

  // Both picker breadcrumbs stay inside the title budget too.
  m.onRotate(+1); m.onRotate(+1);                          // wrap to Choose network
  m.onClick();
  TEST_ASSERT_EQUAL_STRING("Settings > Connectivity > Wi-Fi > Choose network",
                           viewOf(m).title.c_str());
  TEST_ASSERT_TRUE(viewOf(m).title.size() <= 48);
  m.onLongPress();
  m.onRotate(+1);                                          // -> Forget network
  m.onClick();
  TEST_ASSERT_EQUAL_STRING("Settings > Connectivity > Wi-Fi > Forget network",
                           viewOf(m).title.c_str());
  TEST_ASSERT_TRUE(viewOf(m).title.size() <= 48);
}

// "Publish setup network" raises the device-drained publishApRequested() signal
// (the device brings the setup AP up), stays on the row so the new status is
// visible, and does NOT dirty the config - the radio is not Config state.
// Mirrors test_connectivity_forget_paired exactly.
static void test_wifi_publish_ap_raises_request_and_shows_no_dirty() {
  Config c;
  SettingsMenu m(c);
  gotoWifi(m);
  TEST_ASSERT_EQUAL(0, viewOf(m).selected);
  TEST_ASSERT_TRUE(contains(viewOf(m).items[0], "Publish setup network"));
  TEST_ASSERT_FALSE(m.publishApRequested());
  m.clearDirty();

  m.onClick();                                             // request publish
  TEST_ASSERT_TRUE(m.publishApRequested());
  TEST_ASSERT_FALSE(m.dirty());                            // not a config change
  TEST_ASSERT_TRUE(m.showingWifi());                       // stayed on the screen
  TEST_ASSERT_EQUAL(0, viewOf(m).selected);                // and on the row

  m.clearPublishApRequest();                               // device drained it
  TEST_ASSERT_FALSE(m.publishApRequested());
  m.clearPublishApRequest();                               // idempotent
  TEST_ASSERT_FALSE(m.publishApRequested());

  m.onClick();                                             // a second attempt works
  TEST_ASSERT_TRUE(m.publishApRequested());
  TEST_ASSERT_FALSE(m.dirty());
}

// The picker is a list on the same menu screen: rotation walks it (well past the
// panel's ~6-9 row window - the RENDERER owns the scroll window, the FSM emits
// every row) and never leaves. Only Back or a long-press exits.
static void test_wifi_picker_scrolls_and_does_not_exit_on_rotate() {
  Config c;
  SettingsMenu m(c);
  m.setWifiScan({"net-a", "net-b", "net-c", "net-d",
                 "net-e", "net-f", "net-g", "net-h"});
  gotoWifi(m);
  m.onRotate(+1);                                          // -> Choose network
  TEST_ASSERT_FALSE(m.wifiScanRequested());
  m.onClick();
  TEST_ASSERT_TRUE(m.wifiScanRequested());                 // device drains -> real scan
  m.clearWifiScanRequest();
  TEST_ASSERT_TRUE(m.showingWifiPicker());
  auto v = viewOf(m);
  TEST_ASSERT_EQUAL(9, int(v.items.size()));               // 8 networks + Back
  TEST_ASSERT_EQUAL(0, v.selected);

  for (int i = 1; i < 9; ++i) {
    m.onRotate(+1);
    TEST_ASSERT_TRUE(m.showingWifiPicker());               // still on the picker
    TEST_ASSERT_EQUAL(i, viewOf(m).selected);              // and it scrolled
    TEST_ASSERT_FALSE(m.wifiJoinRequested());              // rotation never joins
  }
  m.onRotate(+1);                                          // wraps forward
  TEST_ASSERT_TRUE(m.showingWifiPicker());
  TEST_ASSERT_EQUAL(0, viewOf(m).selected);
  m.onRotate(-1);                                          // and backward
  TEST_ASSERT_TRUE(m.showingWifiPicker());
  TEST_ASSERT_EQUAL(8, viewOf(m).selected);

  m.onLongPress();                                         // the way out
  TEST_ASSERT_FALSE(m.showingWifiPicker());
  TEST_ASSERT_TRUE(m.showingWifi());
  TEST_ASSERT_EQUAL(1, viewOf(m).selected);                // cursor on Choose network
}

// Picking a row raises the join request naming THAT network - the SSID the
// device hands to the radio, not the row above or below it.
static void test_wifi_pick_raises_join_with_the_right_ssid() {
  Config c;
  SettingsMenu m(c);
  m.setWifiScan({"cafe-guest", "TestNet", "neighbour-5g"});
  gotoWifi(m);
  m.onRotate(+1); m.onClick();                             // -> picker
  m.clearWifiScanRequest();
  m.onRotate(+1);                                          // -> TestNet (index 1)
  TEST_ASSERT_TRUE(contains(viewOf(m).items[1], "TestNet"));
  TEST_ASSERT_FALSE(m.wifiJoinRequested());
  m.clearDirty();

  m.onClick();
  TEST_ASSERT_TRUE(m.wifiJoinRequested());
  TEST_ASSERT_EQUAL_STRING("TestNet", m.wifiPickedSsid().c_str());
  TEST_ASSERT_FALSE(m.wifiForgetRequested());              // one click, one request
  TEST_ASSERT_FALSE(m.dirty());                            // credentials aren't Config state
  TEST_ASSERT_TRUE(m.showingWifi());                       // join under way -> status screen
  TEST_ASSERT_EQUAL(1, viewOf(m).selected);                // cursor on Choose network
  m.clearWifiJoinRequest();                                // device drained it
  TEST_ASSERT_FALSE(m.wifiJoinRequested());

  // The LAST network is pickable - the Back row sits after it, not on it.
  m.onClick(); m.clearWifiScanRequest();                   // -> picker again
  while (viewOf(m).selected != 2) m.onRotate(+1);
  m.onClick();
  TEST_ASSERT_TRUE(m.wifiJoinRequested());
  TEST_ASSERT_EQUAL_STRING("neighbour-5g", m.wifiPickedSsid().c_str());
}

// Nothing in range is the case that MUST still have a way out: the picker keeps
// its Back row (never an empty screen a gesture cannot leave) and the help pane
// says what to do instead.
static void test_wifi_pick_empty_shows_back_only() {
  Config c;
  SettingsMenu m(c);
  gotoWifi(m);                                             // no scan seeded
  m.onRotate(+1); m.onClick();                             // -> picker
  auto v = viewOf(m);
  TEST_ASSERT_EQUAL(1, int(v.items.size()));
  TEST_ASSERT_EQUAL_STRING("< Back", v.items[0].c_str());
  TEST_ASSERT_EQUAL(0, v.selected);
  TEST_ASSERT_TRUE(contains(m.helpText(), "setup network"));

  m.onRotate(+1);                                          // harmless with one row
  TEST_ASSERT_TRUE(m.showingWifiPicker());
  TEST_ASSERT_EQUAL(0, viewOf(m).selected);

  m.onClick();                                             // Back is a real exit
  TEST_ASSERT_FALSE(m.wifiJoinRequested());
  TEST_ASSERT_TRUE(m.wifiPickedSsid().empty());
  TEST_ASSERT_TRUE(m.showingWifi());
  TEST_ASSERT_EQUAL(1, viewOf(m).selected);

  // Same for an empty saved-network list.
  m.onRotate(+1); m.onClick();                             // -> Forget network
  v = viewOf(m);
  TEST_ASSERT_EQUAL(1, int(v.items.size()));
  TEST_ASSERT_EQUAL_STRING("< Back", v.items[0].c_str());
  m.onClick();
  TEST_ASSERT_FALSE(m.wifiForgetRequested());
  TEST_ASSERT_TRUE(m.showingWifi());
  TEST_ASSERT_EQUAL(2, viewOf(m).selected);
}

// Forget names the network it was pointing at, stays in the list (forgetting is
// often plural), and survives the device re-seeding a shorter list underneath it.
static void test_wifi_forget_raises_forget_with_ssid() {
  Config c;
  SettingsMenu m(c);
  m.setWifiKnown({"TestNet", "hotel-wifi"});
  gotoWifi(m);
  m.onRotate(+1); m.onRotate(+1);                          // -> Forget network
  TEST_ASSERT_TRUE(contains(viewOf(m).items[2], "Forget network >"));
  m.onClick();
  TEST_ASSERT_TRUE(m.showingWifiPicker());
  TEST_ASSERT_FALSE(m.showingWifi());
  auto v = viewOf(m);
  TEST_ASSERT_EQUAL_STRING("Settings > Connectivity > Wi-Fi > Forget network",
                           v.title.c_str());
  TEST_ASSERT_EQUAL(3, int(v.items.size()));               // 2 saved + Back
  TEST_ASSERT_FALSE(m.wifiScanRequested());                // forgetting needs no radio
  m.onRotate(+1);                                          // -> hotel-wifi (index 1)
  m.clearDirty();

  m.onClick();
  TEST_ASSERT_TRUE(m.wifiForgetRequested());
  TEST_ASSERT_EQUAL_STRING("hotel-wifi", m.wifiPickedSsid().c_str());
  TEST_ASSERT_FALSE(m.wifiJoinRequested());                // forgetting is not joining
  TEST_ASSERT_FALSE(m.dirty());
  TEST_ASSERT_TRUE(m.showingWifiPicker());                 // stays so the list can shrink
  m.clearWifiForgetRequest();
  TEST_ASSERT_FALSE(m.wifiForgetRequested());

  m.setWifiKnown({"TestNet"});                        // device re-seeded after draining
  v = viewOf(m);
  TEST_ASSERT_EQUAL(2, int(v.items.size()));
  TEST_ASSERT_TRUE(v.selected < 2);                        // cursor survived the row vanishing

  m.onLongPress();
  TEST_ASSERT_TRUE(m.showingWifi());
  TEST_ASSERT_EQUAL(2, viewOf(m).selected);                // cursor on Forget network
}

// --- view() tracking -------------------------------------------------------

static void test_view_marks_overrides_and_selected() {
  Config c;
  c.setProfile(ProfileId::Balanced);
  c.setOverride(Param::RingBrightness, 99);
  SettingsMenu m(c);
  m.open();
  while (viewOf(m).selected != 2) m.onRotate(+1);
  m.onClick();  // TuneList
  auto v = viewOf(m);
  // RingBrightness row carries the '*' override marker and its value.
  TEST_ASSERT_TRUE(contains(v.items[int(Param::RingBrightness)], "*"));
  TEST_ASSERT_TRUE(contains(v.items[int(Param::RingBrightness)], "99"));
  // A non-overridden row has no marker.
  TEST_ASSERT_FALSE(contains(v.items[int(Param::DwellMs)], "*"));
  // selected mirrors the FSM cursor.
  TEST_ASSERT_EQUAL(v.selected, viewOf(m).selected);
}

// --- breadcrumb titles -------------------------------------------------------

// Every screen titles itself with its full breadcrumb path (ASCII '>'
// separators - the font is 32-126 only) so the user always knows where
// they are. Exact-match per state.
static void test_titles_are_breadcrumb_paths() {
  Config c;
  SettingsMenu m(c);
  m.open();
  TEST_ASSERT_EQUAL_STRING("Settings", viewOf(m).title.c_str());

  cw(m, 1); m.onClick();  // -> ProfilePick
  TEST_ASSERT_EQUAL_STRING("Settings > Battery mode", viewOf(m).title.c_str());
  m.onLongPress();        // back to Main, cursor on the Power profile row (1)

  cw(m, 1); m.onClick();  // row 2 -> TuneList
  TEST_ASSERT_EQUAL_STRING("Settings > Customize", viewOf(m).title.c_str());

  m.onClick();            // param 0 -> Edit
  TEST_ASSERT_EQUAL_STRING("Settings > Customize > Ring level", viewOf(m).title.c_str());
  m.onLongPress();        // back to TuneList

  // Edit title carries the edited param's name; check a long one too.
  while (viewOf(m).selected != int(Param::TelemetryPeriodS)) m.onRotate(+1);
  m.onClick();
  TEST_ASSERT_EQUAL_STRING("Settings > Customize > On-screen status refresh",
                           viewOf(m).title.c_str());
  m.onLongPress();        // back to TuneList
  m.onLongPress();        // back to Main, cursor on the Tune row (2)

  cw(m, 1); m.onClick();  // row 3 -> Connectivity submenu (cursor on WiFi, row 0)
  TEST_ASSERT_EQUAL_STRING("Settings > Connectivity", viewOf(m).title.c_str());
  cw(m, 4); m.onClick();  // Config via QR (row 4) -> ConfigQr full-screen state
  TEST_ASSERT_EQUAL_STRING("Settings > Connectivity > Sign-in QR",
                           viewOf(m).title.c_str());
  m.onLongPress();        // back to Connectivity
  m.onLongPress();        // back to Main, cursor on the Connectivity row (3)

  cw(m, 1); m.onClick();  // row 4 -> Sound submenu
  TEST_ASSERT_EQUAL_STRING("Settings > Sound", viewOf(m).title.c_str());
  m.onLongPress();        // back to Main, cursor on the Sound row (4)

  while (viewOf(m).selected != 7) m.onRotate(+1);
  m.onClick();            // row 7 -> Software update
  TEST_ASSERT_EQUAL_STRING("Settings > Software update", viewOf(m).title.c_str());
  m.onLongPress();        // back to Main, cursor on the Software update row (7)

  cw(m, 1); m.onClick();  // row 8 -> Reset picker
  TEST_ASSERT_EQUAL_STRING("Settings > Reset", viewOf(m).title.c_str());
  m.onClick();            // Reset settings -> its confirm
  TEST_ASSERT_EQUAL_STRING("Settings > Reset settings?", viewOf(m).title.c_str());
  m.onLongPress();        // back to the picker, cursor on Reset settings
  cw(m, 1); m.onClick();  // Factory reset -> its confirm
  TEST_ASSERT_EQUAL_STRING("Settings > Factory reset?", viewOf(m).title.c_str());
}

// The Main row says "Battery mode" with the DISPLAY label (Dark/Balanced/Full),
// never the machine key (battery_saver/balanced/desk).
static void test_main_row_says_power_profile() {
  Config c;
  c.setProfile(ProfileId::Balanced);
  SettingsMenu m(c);
  m.open();
  TEST_ASSERT_EQUAL_STRING("Battery mode: Balanced", viewOf(m).items[1].c_str());
}

// --- parity rows (Screensaver / Software update / voice providers) -----------

// The Screensaver row cycles the color-panel bucket table
// Off -> 1 -> 2 -> 5 -> 10 -> 15 -> 30 -> 1 hr -> Off, dirtying on every step; an
// in-between value seeded by the console snaps to the next bucket up on the first click.
static void test_saver_cycle_and_snap() {
  Config c;
  SettingsMenu m(c);
  m.setSaverMinutes(0);
  m.open();
  while (viewOf(m).selected != 6) m.onRotate(+1);  // Screensaver row
  TEST_ASSERT_TRUE(contains(viewOf(m).items[6], "Screensaver: Off"));
  m.clearDirty();
  m.onClick();
  TEST_ASSERT_EQUAL(1, m.saverMinutes());
  TEST_ASSERT_TRUE(m.dirty());
  TEST_ASSERT_TRUE(contains(viewOf(m).items[6], "1 min"));
  m.onClick(); m.onClick();                        // 1 -> 2 -> 5
  TEST_ASSERT_EQUAL(5, m.saverMinutes());
  TEST_ASSERT_TRUE(contains(viewOf(m).items[6], "5 min"));
  while (m.saverMinutes() != 60) m.onClick();      // advance to the 1 hr bucket
  TEST_ASSERT_TRUE(contains(viewOf(m).items[6], "1 hr"));
  m.onClick();                                     // wraps to Off
  TEST_ASSERT_EQUAL(0, m.saverMinutes());
  // A console-set 45 shows as raw minutes and snaps up to 60 on click.
  m.setSaverMinutes(45);
  TEST_ASSERT_TRUE(contains(viewOf(m).items[6], "45 min"));
  m.onClick();
  TEST_ASSERT_EQUAL(60, m.saverMinutes());
}

// Sound > Dictation / Spoken replies cycle Mistral -> OpenAI -> Cumulo Nimbus and
// dirty. Class test (CUM-439): the row must visit EVERY voice provider and wrap,
// so a future added provider that is not in the cycle fails here.
static void test_provider_rows_cycle() {
  Config c;
  SettingsMenu m(c);
  m.setSttProvider(0);
  m.setTtsProvider(1);
  m.open();
  while (viewOf(m).selected != 4) m.onRotate(+1);
  m.onClick();                                     // -> Sound
  while (viewOf(m).selected != 3) m.onRotate(+1);  // -> Dictation row
  TEST_ASSERT_TRUE(contains(viewOf(m).items[3], "Dictation: Mistral"));
  TEST_ASSERT_TRUE(contains(viewOf(m).items[4], "Spoken replies: OpenAI"));
  m.clearDirty();
  m.onClick();                                     // 0 -> 1 OpenAI
  TEST_ASSERT_EQUAL(1, m.sttProvider());
  TEST_ASSERT_TRUE(m.dirty());
  TEST_ASSERT_TRUE(contains(viewOf(m).items[3], "Dictation: OpenAI"));
  m.onClick();                                     // 1 -> 2 Cumulo Nimbus
  TEST_ASSERT_EQUAL(2, m.sttProvider());
  TEST_ASSERT_TRUE(contains(viewOf(m).items[3], "Dictation: Cumulo Nimbus"));
  m.onClick();                                     // 2 -> 0 Mistral (wraps)
  TEST_ASSERT_EQUAL(0, m.sttProvider());
  TEST_ASSERT_TRUE(contains(viewOf(m).items[3], "Dictation: Mistral"));
  m.onRotate(+1);                                  // -> Spoken replies
  m.onClick();                                     // 1 -> 2 Cumulo Nimbus
  TEST_ASSERT_EQUAL(2, m.ttsProvider());
  TEST_ASSERT_TRUE(contains(viewOf(m).items[4], "Spoken replies: Cumulo Nimbus"));
  m.onClick();                                     // 2 -> 0 Mistral (wraps)
  TEST_ASSERT_EQUAL(0, m.ttsProvider());
  TEST_ASSERT_TRUE(contains(viewOf(m).items[4], "Spoken replies: Mistral"));
}

// Software update: the auto toggle dirties; Check raises a device-drained
// request WITHOUT dirtying; the Install row exists only when a version is
// available; ConfirmInstall defaults to Cancel and the confirm closes the menu.
static void test_update_menu_flow() {
  Config c;
  SettingsMenu m(c);
  m.setOtaAllowed(true);
  m.open();
  while (viewOf(m).selected != 7) m.onRotate(+1);
  m.onClick();                                     // -> Software update
  // Default usbConfirm OFF: Auto, Confirm USB updates, Check, Back (no arm/Install).
  TEST_ASSERT_EQUAL(4, int(viewOf(m).items.size()));
  TEST_ASSERT_TRUE(contains(viewOf(m).items[0], "Automatic updates: Off"));
  TEST_ASSERT_TRUE(contains(viewOf(m).items[1], "Confirm USB updates: Off"));
  m.clearDirty();
  m.onClick();                                     // toggle auto (cursor on row 0)
  TEST_ASSERT_TRUE(m.autoUpdate());
  TEST_ASSERT_TRUE(m.dirty());
  m.clearDirty();
  m.onRotate(+1);                                  // -> Confirm USB updates
  m.onRotate(+1);                                  // -> Check for updates
  TEST_ASSERT_FALSE(m.updateCheckRequested());
  m.onClick();
  TEST_ASSERT_TRUE(m.updateCheckRequested());      // device drains it
  TEST_ASSERT_FALSE(m.dirty());                    // a check is not config state
  m.clearUpdateCheckRequest();

  m.setUpdateAvailable("v9.9.9");                  // a check found one
  // Now: Auto, Confirm USB updates, Check, Install, Back.
  TEST_ASSERT_EQUAL(5, int(viewOf(m).items.size()));
  TEST_ASSERT_TRUE(contains(viewOf(m).items[3], "Install v9.9.9"));
  m.onRotate(+1);                                  // Check -> Install row (index 3)
  TEST_ASSERT_EQUAL(3, viewOf(m).selected);
  m.onClick();                                     // -> ConfirmInstall
  TEST_ASSERT_TRUE(contains(viewOf(m).title, "Install v9.9.9?"));
  TEST_ASSERT_EQUAL(0, viewOf(m).selected);        // defaults to Cancel
  m.onClick();                                     // Cancel -> back to UpdateMenu
  TEST_ASSERT_TRUE(contains(viewOf(m).title, "Software update"));
  TEST_ASSERT_FALSE(m.updateInstallRequested());
  TEST_ASSERT_EQUAL(3, viewOf(m).selected);        // cursor restored to Install
  m.onClick();                                     // -> ConfirmInstall again
  m.onRotate(+1); m.onClick();                     // "Install and restart"
  TEST_ASSERT_TRUE(m.updateInstallRequested());
  TEST_ASSERT_FALSE(m.isOpen());                   // menu closed; OTA UX owns the screen
}

// In Notifier mode (otaAllowed=false) Check renders "(unavailable)", clicking
// it is a no-op, the Install row never appears, and the help pane explains why.
static void test_update_unavailable_in_notifier() {
  Config c;
  SettingsMenu m(c);
  m.setOtaAllowed(false);
  m.setUpdateAvailable("v9.9.9");                  // even with a version known
  m.open();
  while (viewOf(m).selected != 7) m.onRotate(+1);
  m.onClick();
  // Auto, Confirm USB updates, Check, Back - no Install (OTA disabled).
  TEST_ASSERT_EQUAL(4, int(viewOf(m).items.size()));
  TEST_ASSERT_TRUE(contains(viewOf(m).items[2], "(unavailable)"));
  m.onRotate(+1);                                  // -> Confirm USB updates
  m.onRotate(+1);                                  // -> Check row
  m.onClick();                                     // no-op
  TEST_ASSERT_FALSE(m.updateCheckRequested());
  TEST_ASSERT_TRUE(contains(viewOf(m).title, "Software update"));  // still here
  TEST_ASSERT_TRUE(contains(m.helpText(), "Orchestrator"));
}

// Confirm USB updates (CUM-391): the toggle dirties + syncs like autoUpdate; the
// "Allow USB update (60s)" arm row appears ONLY when the flag is ON; clicking it
// raises usbArmRequested (a device-work request, not config state -> not dirty)
// and stays on the row; toggling the flag OFF removes the arm row and clamps.
static void test_usb_confirm_toggle_and_arm() {
  Config c;
  SettingsMenu m(c);
  m.setOtaAllowed(true);
  m.open();
  while (viewOf(m).selected != 7) m.onRotate(+1);
  m.onClick();                                     // -> Software update
  // Flag OFF by default: no arm row. Rows = Auto, Confirm USB updates, Check, Back.
  TEST_ASSERT_FALSE(m.usbConfirm());
  TEST_ASSERT_EQUAL(4, int(viewOf(m).items.size()));
  for (const std::string& it : viewOf(m).items)
    TEST_ASSERT_FALSE(contains(it, "Allow USB update"));
  // Toggle the flag ON (cursor -> Confirm USB updates row, index 1).
  m.onRotate(+1);
  TEST_ASSERT_TRUE(contains(viewOf(m).items[1], "Confirm USB updates: Off"));
  m.clearDirty();
  m.onClick();
  TEST_ASSERT_TRUE(m.usbConfirm());
  TEST_ASSERT_TRUE(m.dirty());                     // it IS config state
  TEST_ASSERT_TRUE(contains(viewOf(m).items[1], "Confirm USB updates: On"));
  // The arm row now appears right after the toggle: Auto, Confirm, Arm, Check, Back.
  TEST_ASSERT_EQUAL(5, int(viewOf(m).items.size()));
  TEST_ASSERT_TRUE(contains(viewOf(m).items[2], "Allow USB update (60s)"));
  // Move onto the arm row and press it.
  m.clearDirty();
  m.onRotate(+1);                                  // -> Allow USB update (index 2)
  TEST_ASSERT_EQUAL(2, viewOf(m).selected);
  TEST_ASSERT_TRUE(contains(m.helpText(), "60 seconds"));
  TEST_ASSERT_FALSE(m.usbArmRequested());
  m.onClick();
  TEST_ASSERT_TRUE(m.usbArmRequested());           // device drains -> localArmConfirm()
  TEST_ASSERT_FALSE(m.dirty());                    // arming is not config state
  TEST_ASSERT_TRUE(m.isOpen());                    // stays open on the row
  TEST_ASSERT_EQUAL(2, viewOf(m).selected);
  m.clearUsbArmRequest();
  // Toggle the flag back OFF from the toggle row: the arm row disappears.
  m.onRotate(-1);                                  // -> Confirm USB updates (index 1)
  m.onClick();                                     // OFF
  TEST_ASSERT_FALSE(m.usbConfirm());
  TEST_ASSERT_EQUAL(4, int(viewOf(m).items.size()));
  for (const std::string& it : viewOf(m).items)
    TEST_ASSERT_FALSE(contains(it, "Allow USB update"));
}

// The arm row is UNREACHABLE while the flag is OFF: rotating through every row of
// the Software update submenu never lands on "Allow USB update" and never raises
// the request. Guards the "shown only when ON" contract as a class, not a point.
static void test_usb_arm_unreachable_when_off() {
  Config c;
  SettingsMenu m(c);
  m.setOtaAllowed(true);
  m.setUpdateAvailable("v9.9.9");                  // include the Install row too
  m.open();
  while (viewOf(m).selected != 7) m.onRotate(+1);
  m.onClick();                                     // -> Software update
  TEST_ASSERT_FALSE(m.usbConfirm());
  const int n = int(viewOf(m).items.size());       // Auto,Confirm,Check,Install,Back
  TEST_ASSERT_EQUAL(5, n);
  // Rotate over every row (no clicks, so the flag stays OFF): the arm row is never
  // rendered and the arm request is never raised.
  for (int i = 0; i < n; i++) {
    for (const std::string& it : viewOf(m).items)
      TEST_ASSERT_FALSE(contains(it, "Allow USB update"));
    TEST_ASSERT_FALSE(m.usbArmRequested());
    m.onRotate(+1);
  }
  TEST_ASSERT_FALSE(m.usbArmRequested());
}

// --- help pane ---------------------------------------------------------------

// helpText() feeds the renderer's help pane: the pointed-at param's description
// in TuneList, the edited param's in Edit (any row), and "" everywhere else.
static void test_help_text_per_state() {
  Config c;
  SettingsMenu m(c);
  TEST_ASSERT_EQUAL_STRING("", m.helpText());  // Closed
  m.open();                                    // Main, cursor on row 0 (Mode)
  // Main now clarifies the ambiguous top-level rows (Mode / Power profile /
  // Sounds); the other rows still show no pane.
  TEST_ASSERT_FALSE(std::string(m.helpText()).empty());  // row 0 Mode: has help
  cw(m, 1);                                    // row 1 Power profile
  TEST_ASSERT_FALSE(std::string(m.helpText()).empty());  //   has help
  cw(m, 1);                                    // row 2 Tune
  TEST_ASSERT_EQUAL_STRING("", m.helpText());  //   no pane
  cw(m, 4);                                    // row 6 Sounds
  TEST_ASSERT_FALSE(std::string(m.helpText()).empty());  //   has help
  cw(m, 10);                                   // wrap back to row 0 (Mode; 16 rows now)

  cw(m, 1); m.onClick();                       // ProfilePick (from row 1)
  TEST_ASSERT_FALSE(std::string(m.helpText()).empty());  // per-profile description
  m.onLongPress();

  cw(m, 1); m.onClick();                       // TuneList, cursor on param 0
  for (int i = 0; i < kParamCount; ++i) {      // every param row describes itself
    TEST_ASSERT_EQUAL_STRING(paramDescription(Param(i)), m.helpText());
    m.onRotate(+1);
  }
  TEST_ASSERT_EQUAL_STRING("", m.helpText());  // Back row: no pane

  m.onRotate(+1);                              // wrap to param 0 (posture)
  m.onClick();                                 // -> Edit, cursor on the value row
  TEST_ASSERT_EQUAL_STRING(paramDescription(Param::Posture), m.helpText());
  m.onRotate(+1);                              // Back row: Edit still shows help
  TEST_ASSERT_EQUAL_STRING(paramDescription(Param::Posture), m.helpText());
  m.onRotate(-1);
  m.onClick();                                 // adjusting: still shows help
  TEST_ASSERT_EQUAL_STRING(paramDescription(Param::Posture), m.helpText());
  m.onLongPress();                             // leave adjusting
  m.onLongPress();                             // back to TuneList
  m.onLongPress();                             // back to Main
  TEST_ASSERT_EQUAL_STRING("", m.helpText());

  cw(m, 1); m.onClick();                       // Connectivity submenu (row 3), cursor on Wi-Fi
  TEST_ASSERT_EQUAL_STRING(                     // Wi-Fi row: static help fallback
      "Wi-Fi status and this device's IP address. Click to join, "
      "forget, or publish the setup network.",
      m.helpText());
  m.onRotate(+1);                              // Bluetooth row: static help fallback
  TEST_ASSERT_EQUAL_STRING(
      "Lets the nimbus-notify broker on your computer send session "
      "status to this device.",
      m.helpText());
  m.onRotate(+1);                              // Forget row: static help fallback
  TEST_ASSERT_EQUAL_STRING(
      "Unpairs every bonded computer. Each re-pairs by itself the "
      "next time it connects.",
      m.helpText());
  m.onRotate(+1);                              // Re-probe SD row: static help fallback
  TEST_ASSERT_EQUAL_STRING(
      "Remounts a reseated card without restarting.",
      m.helpText());
  m.onRotate(+1);                              // Config via QR row: no pane
  TEST_ASSERT_EQUAL_STRING("", m.helpText());
  m.onLongPress();                             // back to Main, cursor on Connectivity (row 3)

  while (viewOf(m).selected != 8) m.onRotate(+1);
  m.onClick();                                 // Reset picker (row 8)
  TEST_ASSERT_TRUE(contains(std::string(m.helpText()), "Keeps"));   // settings row: what survives
  m.onRotate(+1);                              // Factory reset row: what it erases
  TEST_ASSERT_TRUE(contains(std::string(m.helpText()), "SD card"));
  m.onRotate(+1);                              // Back row: no pane
  TEST_ASSERT_EQUAL_STRING("", m.helpText());
  m.onRotate(+1); m.onClick();                 // wrap to Reset settings -> its confirm
  TEST_ASSERT_EQUAL_STRING("", m.helpText());  // settings confirm: no pane
  m.onLongPress();                             // back to the picker
  m.onRotate(+1); m.onClick();                 // Factory reset -> its confirm
  TEST_ASSERT_TRUE(contains(std::string(m.helpText()), "cannot be undone"));
}

// Every string the menu ever shows must be printable ASCII (32-126): the panel
// 5x7 font renders anything else as '?', so one UTF-8 arrow becomes three '?'s
// on the physical panel (observed live - the "many ???" bug). Walk EVERY menu
// state (main, profile pick, tune list, every param's edit incl. adjusting,
// confirm) and assert every title/item character is in range.
static void assertAsciiView(SettingsMenu& m, const char* where) {
  solide::menu::MenuView v = viewOf(m);
  for (unsigned char c : v.title)
    TEST_ASSERT_TRUE_MESSAGE(c >= 32 && c <= 126, where);
  for (const std::string& item : v.items)
    for (unsigned char c : item)
      TEST_ASSERT_TRUE_MESSAGE(c >= 32 && c <= 126, where);
  // helpText renders on glass now too (the list-mode pane), through the same
  // 5x7 printable-ASCII font - so it is subject to the same rule as the rows.
  for (unsigned char c : std::string(m.helpText()))
    TEST_ASSERT_TRUE_MESSAGE(c >= 32 && c <= 126, where);
}

// The device seeds NIMBUS_FW_VERSION into the Main title band; unset keeps the
// plain "Settings" so every other test (and a version-less host build) is unchanged.
static void test_fw_version_in_main_title() {
  Config c;
  SettingsMenu m(c);
  m.open();
  TEST_ASSERT_EQUAL_STRING("Settings", viewOf(m).title.c_str());
  m.setFwVersion("v2.0.0");
  TEST_ASSERT_EQUAL_STRING("Settings  v2.0.0", viewOf(m).title.c_str());
  for (unsigned char ch : viewOf(m).title)
    TEST_ASSERT_TRUE(ch >= 32 && ch <= 126);   // 5x7 font: printable ASCII only
  // Submenu breadcrumbs stay unversioned (band width is the deep path's budget).
  while (viewOf(m).selected != 3) m.onRotate(+1);
  m.onClick();
  TEST_ASSERT_EQUAL_STRING("Settings > Connectivity", viewOf(m).title.c_str());
}

static void test_all_views_are_printable_ascii() {
  Config c;
  SettingsMenu m(c);
  m.open();
  assertAsciiView(m, "main");

  m.onRotate(+1); m.onClick();  // Profile picker
  assertAsciiView(m, "profile-pick");
  m.onLongPress();              // back to main

  m.onRotate(+1); m.onClick();  // Tune list (main row 2)
  assertAsciiView(m, "tune-list");
  for (int i = 0; i < kParamCount; ++i) {
    m.onClick();                // enter Edit for the selected param
    assertAsciiView(m, "edit");
    m.onClick();                // enter adjusting
    m.onRotate(+1);             // change value (adds the override marker row)
    assertAsciiView(m, "edit-adjusting");
    m.onClick();                // leave adjusting
    m.onLongPress();            // back to tune list
    assertAsciiView(m, "tune-list-after-edit");
    m.onRotate(+1);             // next param
  }
  m.onLongPress();              // back to main, cursor on Tune (row 2)

  m.onRotate(+1); m.onClick();  // Connectivity submenu (main row 3), cursor on Wi-Fi
  assertAsciiView(m, "connectivity");

  // Wi-Fi escape hatch. An SSID is arbitrary bytes broadcast by someone else's
  // router, so seed UTF-8 (and an over-long) name and prove the FSM sanitises
  // + clips it - every consumer of view() must be safe, not just the panel
  // renderer. The RAW bytes still have to reach the radio, so the picked SSID
  // is checked against the original.
  m.setWifiScan({"caf\xC3\xA9-guest", "\xE2\x9C\x93 tick net",
                 "wide-open-network-with-a-very-long-name-that-runs-past-the-panel"});
  m.setWifiKnown({"h\xC3\xB4tel-wifi"});
  m.onClick();                  // Wi-Fi row (0) -> Wi-Fi submenu
  assertAsciiView(m, "wifi-menu");
  m.onRotate(+1); m.onClick();  // Choose network -> picker
  assertAsciiView(m, "wifi-pick");
  TEST_ASSERT_TRUE(contains(viewOf(m).items[0], "caf??-guest"));  // 2 UTF-8 bytes -> 2 '?'
  for (const std::string& it : viewOf(m).items) TEST_ASSERT_TRUE(it.size() <= 48);
  m.onClick();                  // pick row 0 -> join request, back on the Wi-Fi menu
  TEST_ASSERT_EQUAL_STRING("caf\xC3\xA9-guest", m.wifiPickedSsid().c_str());
  m.clearWifiJoinRequest();
  m.onRotate(+1); m.onClick();  // Forget network -> saved list
  assertAsciiView(m, "wifi-forget");
  m.onLongPress();              // back to the Wi-Fi submenu
  m.onLongPress();              // back to Connectivity, cursor on Wi-Fi (row 0)

  cw(m, 4); m.onClick();        // Sign-in QR (row 4) -> full-screen ConfigQr state
  assertAsciiView(m, "config-qr");
  m.onLongPress();              // back to Connectivity
  m.onLongPress();              // back to main, cursor on Connectivity (row 3)

  m.onRotate(+1); m.onClick();  // Sound submenu (main row 4)
  assertAsciiView(m, "sound");
  m.onLongPress();              // back to main, cursor on Sound (row 4)

  while (viewOf(m).selected != 7) m.onRotate(+1);
  m.setUpdateAvailable("v9.9.9");
  m.onClick();                  // Software update (main row 7)
  assertAsciiView(m, "update-menu");
  cw(m, 3); m.onClick();        // Install row (Auto,Confirm USB,Check,Install) -> ConfirmInstall
  assertAsciiView(m, "confirm-install");
  m.onLongPress();              // back to UpdateMenu
  m.onLongPress();              // back to main, cursor on Software update (7)

  m.onRotate(+1); m.onClick();  // Reset picker (main row 8)
  assertAsciiView(m, "reset-pick");
  m.onClick();                  // Reset settings -> ConfirmReset
  assertAsciiView(m, "confirm-reset");
  m.onLongPress();              // back to the picker
  m.onRotate(+1); m.onClick();  // Factory reset -> ConfirmFactory
  assertAsciiView(m, "confirm-factory");
}

// Self-test + Battery Main rows launch full-screen views (like ConfigQr): any
// encoder event dismisses them back to Main with the cursor on the row.
static void test_selftest_battery_fullscreen() {
  Config c;
  SettingsMenu m(c);
  m.open();
  // Self-test row (index 9): click -> full-screen; rotate dismisses.
  while (viewOf(m).selected != 9) m.onRotate(+1);
  m.onClick();
  TEST_ASSERT_TRUE(m.showingSelfTest());
  TEST_ASSERT_EQUAL(0, int(viewOf(m).items.size()));   // full-screen, not a list
  TEST_ASSERT_TRUE(contains(viewOf(m).title, "Self-test"));
  m.onRotate(+1);
  TEST_ASSERT_FALSE(m.showingSelfTest());
  TEST_ASSERT_EQUAL(9, viewOf(m).selected);

  // Battery row (index 10): click -> full-screen; click dismisses.
  while (viewOf(m).selected != 10) m.onRotate(+1);
  m.onClick();
  TEST_ASSERT_TRUE(m.showingBattery());
  TEST_ASSERT_TRUE(contains(viewOf(m).title, "Battery"));
  m.onClick();
  TEST_ASSERT_FALSE(m.showingBattery());
  TEST_ASSERT_EQUAL(10, viewOf(m).selected);
}

// CUM-188: the Display submenu (Settings > Display) groups the screen flip per
// the CUM-163 IA. The Main menu shows "Display >" (a submenu entry, not the flip
// toggle itself) just before Done; the flip lives one level down.
static void test_display_submenu_holds_the_flip() {
  Config c;
  SettingsMenu m(c);
  m.setScreenFlip(false);
  m.open();
  auto v = viewOf(m);
  const int n = int(v.items.size());
  TEST_ASSERT_EQUAL_STRING("Done", v.items[n - 1].c_str());
  TEST_ASSERT_EQUAL_STRING("Display >", v.items[n - 2].c_str());
  // Enter Display (the row just before Done).
  while (viewOf(m).selected != n - 2) m.onRotate(+1);
  m.onClick();
  auto d = viewOf(m);
  TEST_ASSERT_EQUAL_STRING("Settings > Display", d.title.c_str());
  TEST_ASSERT_EQUAL(3, int(d.items.size()));
  TEST_ASSERT_EQUAL_STRING("Display flip: Off", d.items[0].c_str());
  TEST_ASSERT_EQUAL_STRING("Calibrate touch >", d.items[1].c_str());
  TEST_ASSERT_EQUAL_STRING("< Back", d.items[2].c_str());
}

// CUM-224: the Main "Power off" row opens a confirm (defaults to Cancel), and
// only "Power off" raises powerOffRequested_ (device drains -> deep sleep) and
// closes the menu. Cancel / back returns to the row without raising it. The row
// sits just before "Display >", so it never shifts the tail Display/Done pair.
static void test_power_off_confirm_and_request() {
  Config c;
  SettingsMenu m(c);
  m.open();
  // "Power off" is the row two before Done (Power off, Display >, Done).
  auto v = viewOf(m);
  const int n = int(v.items.size());
  TEST_ASSERT_EQUAL_STRING("Power off", v.items[n - 3].c_str());
  TEST_ASSERT_EQUAL_STRING("Display >", v.items[n - 2].c_str());
  TEST_ASSERT_EQUAL_STRING("Done", v.items[n - 1].c_str());

  // Enter the confirm; it must default to Cancel (row 0), never one accidental
  // click from powering off. No request yet, and it is not Config state.
  while (viewOf(m).selected != n - 3) m.onRotate(+1);
  m.onClick();
  TEST_ASSERT_TRUE(m.showingPowerOffConfirm());
  auto cf = viewOf(m);
  TEST_ASSERT_EQUAL_STRING("Settings > Power off?", cf.title.c_str());
  TEST_ASSERT_EQUAL(2, int(cf.items.size()));
  TEST_ASSERT_EQUAL_STRING("Cancel", cf.items[0].c_str());
  TEST_ASSERT_EQUAL_STRING("Power off", cf.items[1].c_str());
  TEST_ASSERT_EQUAL(0, cf.selected);
  TEST_ASSERT_FALSE(m.powerOffRequested());
  TEST_ASSERT_FALSE(m.dirty());

  // Cancel (click row 0) returns to the Power off row without raising anything.
  m.onClick();
  TEST_ASSERT_FALSE(m.showingPowerOffConfirm());
  TEST_ASSERT_FALSE(m.powerOffRequested());
  TEST_ASSERT_EQUAL_STRING("Power off", viewOf(m).items[viewOf(m).selected].c_str());

  // Back gesture out of the confirm also cancels.
  m.onClick();                 // re-enter confirm
  TEST_ASSERT_TRUE(m.showingPowerOffConfirm());
  m.onLongPress();
  TEST_ASSERT_FALSE(m.showingPowerOffConfirm());
  TEST_ASSERT_FALSE(m.powerOffRequested());

  // Confirm: select "Power off" (row 1) and click -> request raised, menu closed.
  m.onClick();                 // re-enter confirm
  m.onRotate(+1);              // move to "Power off"
  TEST_ASSERT_EQUAL(1, viewOf(m).selected);
  m.onClick();
  TEST_ASSERT_TRUE(m.powerOffRequested());
  TEST_ASSERT_FALSE(m.isOpen());   // the shutdown UX owns the screen now
  TEST_ASSERT_FALSE(m.dirty());    // a device action, not Config state
  m.clearPowerOffRequest();
  TEST_ASSERT_FALSE(m.powerOffRequested());
}

// CUM-224: the power-off copy is honest per board - a board whose touch INT wakes
// it says "tap to wake", one that cannot says "reconnect power".
static void test_power_off_copy_is_variant_aware() {
  Config c;
  // Touch-wake board (Freenove): mentions tapping the screen.
  SettingsMenu mw(c);
  mw.setTouchWake(true);
  mw.open();
  while (viewOf(mw).selected != int(viewOf(mw).items.size()) - 3) mw.onRotate(+1);
  TEST_ASSERT_TRUE(contains(std::string(mw.helpText()), "Tap the screen"));
  mw.onClick();                // confirm screen
  TEST_ASSERT_TRUE(contains(std::string(mw.helpText()), "Tap the screen"));

  // No-touch-wake board (Solide): tells the owner to reconnect power instead.
  SettingsMenu mn(c);
  mn.setTouchWake(false);
  mn.open();
  while (viewOf(mn).selected != int(viewOf(mn).items.size()) - 3) mn.onRotate(+1);
  TEST_ASSERT_TRUE(contains(std::string(mn.helpText()), "Reconnect power"));
  TEST_ASSERT_FALSE(contains(std::string(mn.helpText()), "Tap the screen"));
}

// CUM-270: the Main "Restart" row sits just before "Power off" and opens a
// confirm (defaults to Cancel); only "Restart" raises restartRequested_ (device
// runs the deferred restart) and closes the menu. This pins the CLASS rule, not
// one point: (1) the tail order Restart / Power off / Display / Done is exact, so
// the CUM-224 size()-relative taps still land (Power off stays at size()-3);
// (2) a confirm row raises ONLY its own device action - restart never trips
// power-off; (3) enter/cancel cycles never drift the cursor or latch a request
// (no thrash), and the confirm is never one accidental click from restarting.
static void test_restart_row_confirm_and_class_isolation() {
  Config c;
  SettingsMenu m(c);
  m.open();
  auto v = viewOf(m);
  const int n = int(v.items.size());
  // Tail is exact: the new row is adjacent to Power off and leaves Display/Done last.
  TEST_ASSERT_EQUAL_STRING("Restart", v.items[n - 4].c_str());
  TEST_ASSERT_EQUAL_STRING("Power off", v.items[n - 3].c_str());
  TEST_ASSERT_EQUAL_STRING("Display >", v.items[n - 2].c_str());
  TEST_ASSERT_EQUAL_STRING("Done", v.items[n - 1].c_str());
  const int restartIdx = n - 4;

  // No-thrash: entering and cancelling the confirm (both ways out) always returns
  // to the SAME Restart row and never latches a request or dirties Config.
  for (int i = 0; i < 3; ++i) {
    while (viewOf(m).selected != restartIdx) m.onRotate(+1);
    m.onClick();                              // enter confirm
    TEST_ASSERT_TRUE(m.showingRestartConfirm());
    auto cf = viewOf(m);
    TEST_ASSERT_EQUAL_STRING("Settings > Restart?", cf.title.c_str());
    TEST_ASSERT_EQUAL(2, int(cf.items.size()));
    TEST_ASSERT_EQUAL_STRING("Cancel", cf.items[0].c_str());
    TEST_ASSERT_EQUAL_STRING("Restart", cf.items[1].c_str());
    TEST_ASSERT_EQUAL(0, cf.selected);        // never one accidental click from restarting
    TEST_ASSERT_FALSE(m.restartRequested());
    TEST_ASSERT_FALSE(m.dirty());
    TEST_ASSERT_TRUE(contains(std::string(m.helpText()), "on its own"));
    if (i == 0) { m.onClick(); }              // Cancel via row 0
    else        { m.onLongPress(); }          // Cancel via the back gesture
    TEST_ASSERT_FALSE(m.showingRestartConfirm());
    TEST_ASSERT_FALSE(m.restartRequested());
    TEST_ASSERT_EQUAL(restartIdx, viewOf(m).selected);   // no cursor drift
  }

  // Confirm: select "Restart" (row 1) and click -> ONLY restartRequested_ rises,
  // menu closes, nothing dirtied, and power-off is untouched (class isolation).
  m.onClick();                 // re-enter confirm
  m.onRotate(+1);              // -> "Restart"
  TEST_ASSERT_EQUAL(1, viewOf(m).selected);
  m.onClick();
  TEST_ASSERT_TRUE(m.restartRequested());
  TEST_ASSERT_FALSE(m.powerOffRequested());   // restart is not power-off
  TEST_ASSERT_FALSE(m.isOpen());              // the restart UX owns the screen now
  TEST_ASSERT_FALSE(m.dirty());               // a device action, not Config state
  m.clearRestartRequest();
  TEST_ASSERT_FALSE(m.restartRequested());
}

// CUM-189: the Display > Calibrate touch row raises a device-drained request
// (not Config state, so no dirty()) instead of toggling anything itself.
static void test_calibrate_touch_raises_a_request() {
  Config c;
  SettingsMenu m(c);
  m.open();
  const int dispIdx = int(viewOf(m).items.size()) - 2;   // "Display >"
  while (viewOf(m).selected != dispIdx) m.onRotate(+1);
  m.onClick();                       // enter Display (cursor on flip, row 0)
  m.onRotate(+1);                    // -> Calibrate touch (row 1)
  TEST_ASSERT_EQUAL(1, viewOf(m).selected);
  TEST_ASSERT_FALSE(m.calibrateRequested());
  m.onClick();
  TEST_ASSERT_TRUE(m.calibrateRequested());
  TEST_ASSERT_FALSE(m.dirty());      // a device-work request, never Config state
  m.clearCalibrateRequest();
  TEST_ASSERT_FALSE(m.calibrateRequested());
}

static void test_flip_toggle_dirties_and_labels() {
  Config c;
  SettingsMenu m(c);
  m.setScreenFlip(false);
  m.open();
  // Navigate Main -> "Display >" -> enter -> flip row (row 0 in the submenu).
  const int dispIdx = int(viewOf(m).items.size()) - 2;   // "Display >" just before Done
  while (viewOf(m).selected != dispIdx) m.onRotate(+1);
  m.onClick();                                            // enter Display; cursor on the flip row
  TEST_ASSERT_EQUAL(0, viewOf(m).selected);
  m.onClick();                                            // toggle the flip
  TEST_ASSERT_TRUE(m.screenFlip());
  TEST_ASSERT_TRUE(m.dirty());
  TEST_ASSERT_EQUAL_STRING("Display flip: On", viewOf(m).items[0].c_str());
  // Back returns to Main with the cursor parked on the Display row.
  m.onBack();
  TEST_ASSERT_EQUAL(dispIdx, viewOf(m).selected);
}

// CUM-187: helper - enter Customize (Main row RowTune = index 2) and return its view.
static solide::menu::MenuView openCustomize(SettingsMenu& m) {
  m.open();
  while (viewOf(m).selected != 2) m.onRotate(+1);   // RowTune
  m.onClick();
  return viewOf(m);
}

// A ring board (the default) shows every tunable param in Customize.
static void test_customize_shows_all_params_with_a_ring() {
  Config c;
  SettingsMenu m(c);
  m.setHasRing(true);
  auto v = openCustomize(m);
  TEST_ASSERT_EQUAL_STRING("Settings > Customize", v.title.c_str());
  TEST_ASSERT_EQUAL(13, int(v.items.size()));   // 12 params + Back
  bool sawRingLevel = false;
  for (const auto& row : v.items)
    if (row.rfind("Ring level", 0) == 0) sawRingLevel = true;
  TEST_ASSERT_TRUE(sawRingLevel);
}

// CUM-187: a ringless board hides every ring-only param (not greys it), keeps the
// five non-ring params, and leaves navigation + editing intact.
static void test_ringless_board_hides_ring_params() {
  Config c;
  SettingsMenu m(c);
  m.setHasRing(false);
  auto v = openCustomize(m);
  TEST_ASSERT_EQUAL(6, int(v.items.size()));   // 5 non-ring params + Back (was 12 + Back)
  for (const auto& row : v.items) {
    TEST_ASSERT_TRUE(row.rfind("Ring level", 0) != 0);
    TEST_ASSERT_TRUE(row.rfind("Brightness", 0) != 0);
    TEST_ASSERT_TRUE(row.rfind("Attention", 0) != 0);        // all four Attn* ring params
    TEST_ASSERT_TRUE(row.rfind("Animation smoothness", 0) != 0);
  }
  // A non-ring param is still present and reachable...
  bool sawNonRing = false;
  for (const auto& row : v.items)
    if (row.rfind("Needs-you hold time", 0) == 0) sawNonRing = true;
  TEST_ASSERT_TRUE(sawNonRing);
  // ...and editing one round-trips back onto its own visible row (index mapping holds).
  m.onClick();                              // enter Edit on the first visible param
  TEST_ASSERT_TRUE(m.rowCount() >= 2);      // value [+clear] + back
  m.onBack();                               // back to Customize
  TEST_ASSERT_EQUAL(0, viewOf(m).selected); // parked on the same (first) visible param
}

// CUM-514: Dark keeps two cues lit, a job error and the voice cue while you hold to
// talk, so every surface that explains Dark names both: the device menu's help and
// the web app's Battery mode hint said "only an error".
static void test_dark_help_names_voice_on_every_surface() {
  Config c;
  SettingsMenu m(c);
  m.open();
  cw(m, 1);
  m.onClick();   // -> ProfilePick
  while (viewOf(m).selected != 0) m.onRotate(+1);   // Dark
  const std::string help = m.helpText();
  TEST_ASSERT_TRUE_MESSAGE(contains(help, "error") && contains(help, "voice"), help.c_str());
  for (unsigned char ch : help) TEST_ASSERT_TRUE(ch >= 32 && ch <= 126);
  FILE* f = std::fopen("include/web/ui_device.h", "rb");
  TEST_ASSERT_NOT_NULL(f);
  std::string web;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) web.append(buf, n);
  std::fclose(f);
  const size_t at = web.find("<b>Dark</b>:");
  TEST_ASSERT_TRUE(at != std::string::npos);
  const std::string dark = web.substr(at, web.find("<b>Balanced</b>", at) - at);
  TEST_ASSERT_TRUE_MESSAGE(contains(dark, "error") && contains(dark, "voice"), dark.c_str());
}

// E2-B4 (ruling 187): the SD card row's help pane on the display. It never says the card was not detected; it gives
// both ways out in order (unplug the power, then reseat or replace) inside the pane's 144 characters.
static void test_e2b4_sd_card_help_gives_both_ways_out() {
  Config c;
  SettingsMenu m(c);
  m.open();
  std::string help;
  for (int i = 0; i < 40 && help.empty(); ++i) {
    const std::string h = m.helpText();
    if (h.find("FAT32") != std::string::npos) help = h;
    m.onRotate(+1);
  }
  TEST_ASSERT_FALSE_MESSAGE(help.empty(), "no SD card row found on the main menu");
  TEST_ASSERT_TRUE_MESSAGE(help.size() <= 144, help.c_str());
  TEST_ASSERT_TRUE_MESSAGE(help.find("Not detected") == std::string::npos, help.c_str());
  const size_t unplug = help.find("Unplug the power"), reseat = help.find("reseat or replace");
  TEST_ASSERT_TRUE_MESSAGE(unplug != std::string::npos && reseat != std::string::npos && unplug < reseat, help.c_str());
  TEST_ASSERT_TRUE_MESSAGE(help.find("any battery") != std::string::npos, help.c_str());   // ruling 191 item 1
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_e2b4_sd_card_help_gives_both_ways_out);
  RUN_TEST(test_selftest_battery_fullscreen);
  RUN_TEST(test_fw_version_in_main_title);
  RUN_TEST(test_all_views_are_printable_ascii);
  RUN_TEST(test_open_close_visibility);
  RUN_TEST(test_rotate_wraps);
  RUN_TEST(test_click_descends_back_ascends);
  RUN_TEST(test_back_row_ascends);
  RUN_TEST(test_profile_change_applies_to_config);
  RUN_TEST(test_profile_switch_preserves_overrides);
  RUN_TEST(test_tune_sets_override_and_dirty);
  RUN_TEST(test_tune_clamps_at_bounds);
  RUN_TEST(test_attn_hue_auto_sentinel_boundary);
  RUN_TEST(test_enum_param_wraps);
  RUN_TEST(test_adjust_submode_gates_rotation);
  RUN_TEST(test_clear_override_row);
  RUN_TEST(test_reset_clears_all_overrides);
  RUN_TEST(test_factory_reset_picker_and_confirm);
  RUN_TEST(test_settings_reset_never_arms_factory);
  RUN_TEST(test_sfx_rows_cycle);
  RUN_TEST(test_saver_cycle_and_snap);
  RUN_TEST(test_provider_rows_cycle);
  RUN_TEST(test_update_menu_flow);
  RUN_TEST(test_update_unavailable_in_notifier);
  RUN_TEST(test_usb_confirm_toggle_and_arm);
  RUN_TEST(test_usb_arm_unreachable_when_off);
  RUN_TEST(test_theme_picker);
  RUN_TEST(test_reset_no_keeps_overrides);
  RUN_TEST(test_connectivity_and_config_qr);
  RUN_TEST(test_connectivity_cloud_link_row);
  RUN_TEST(test_show_code_from_signin_qr);
  RUN_TEST(test_code_card_from_setup_screen);
  RUN_TEST(test_connectivity_bluetooth_toggle);
  RUN_TEST(test_connectivity_forget_paired);
  RUN_TEST(test_connectivity_sd_reprobe);
  RUN_TEST(test_wifi_row_opens_the_wifi_screen);
  RUN_TEST(test_wifi_menu_rows_wording);
  RUN_TEST(test_wifi_publish_ap_raises_request_and_shows_no_dirty);
  RUN_TEST(test_wifi_picker_scrolls_and_does_not_exit_on_rotate);
  RUN_TEST(test_wifi_pick_raises_join_with_the_right_ssid);
  RUN_TEST(test_wifi_pick_empty_shows_back_only);
  RUN_TEST(test_wifi_forget_raises_forget_with_ssid);
  RUN_TEST(test_mode_toggle);
  RUN_TEST(test_view_marks_overrides_and_selected);
  RUN_TEST(test_titles_are_breadcrumb_paths);
  RUN_TEST(test_main_row_says_power_profile);
  RUN_TEST(test_help_text_per_state);
  RUN_TEST(test_display_submenu_holds_the_flip);
  RUN_TEST(test_power_off_confirm_and_request);
  RUN_TEST(test_power_off_copy_is_variant_aware);
  RUN_TEST(test_restart_row_confirm_and_class_isolation);
  RUN_TEST(test_calibrate_touch_raises_a_request);
  RUN_TEST(test_flip_toggle_dirties_and_labels);
  RUN_TEST(test_customize_shows_all_params_with_a_ring);
  RUN_TEST(test_ringless_board_hides_ring_params);
  RUN_TEST(test_dark_help_names_voice_on_every_surface);
  return UNITY_END();
}
