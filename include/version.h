#pragma once

// Firmware identity - THE version constant for the whole build. Bump on release
// and tag the repo to match (git tag vX.Y.Z). Surfaced in /api/state (fw/build),
// the STATUS console line, the web UI header, and the settings menu title, so a
// running unit is always attributable to an exact build.
//
// NIMBUS_FW_BUILD is injected by tools/git_version.py (platformio extra_scripts)
// as `git describe --tags --dirty --always`; this fallback covers builds outside
// a git checkout (e.g. exported source).
//
// Engine 2 (the *-e2 envs, -DNIMBUS_ENGINE=2) reports its own line, NIMBUS_FW_VERSION_ENGINE2,
// above every engine-1 release: the updater installs only a strictly newer stable version
// (ota_logic eligibility against NIMBUS_FW_VERSION), so an engine-2 image is never pulled back to
// an engine-1 release, and the field tells the two apart by version. Engine-1 builds from the same
// tree keep the quoted NIMBUS_FW_VERSION line below. tools/release_gate/tag_shape.py reads both
// quoted lines, each by its own name (the engine-2 alias is neither; test_tag_shape.py pins it): a
// release tag names the line of the engine its firmware rows build, a virtual tag the engine-2 line,
// because the hosted image runs engine 2. release.yml takes the version from tag_shape.py.
// Lane E2-FLIP (v6.0.0; v6.0.1 by lane E2-CARD1; v6.1.0 by lane E2-REL610; v6.2.0 by lane E2-REL620; v6.3.0 by lane E2-REL630; v6.4.0 by lane E2-REL640; v6.4.1 by lane E2-FBK1; v6.4.2 by lane E2-REL642; v6.5.0 by lane E2-REL650; v6.5.1 by lane E2-FIX651; v6.6.0 by lane E2-REL660): the engine-1 line of THIS tree is v5.1.99. The released engine ships from
// its own branch (release/v5.2.x), so an engine-1 image of this tree is no release: it reads below
// every published v5.2.x and equal to none, and is never the engine-2 line (one version must name one
// engine). Only a rollback branch raises it, above the engine-2 line it undoes.
#define NIMBUS_FW_VERSION_ENGINE2 "v6.6.0"
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#define NIMBUS_FW_VERSION NIMBUS_FW_VERSION_ENGINE2
#else
#define NIMBUS_FW_VERSION "v5.1.99"
#endif

#ifndef NIMBUS_FW_BUILD
#define NIMBUS_FW_BUILD NIMBUS_FW_VERSION
#endif
