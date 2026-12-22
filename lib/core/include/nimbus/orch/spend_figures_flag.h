#pragma once
// Lane E2-SPD1: the owner's daily cap, monthly warning and their words are engine 2's (and the host's); an engine-1
// image compiles them out, so its behavior and bytes stay as they were (provider_caps.h kSpendFigures). In a header of
// its own (lane E2-SML2): the layout of a ledger row depends on it (model_ledger.h ModelSpend), so every file that
// sees a row must see the flag, and spend_ceiling.h includes that header itself.
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#define NIMBUS_SPEND_FIGURES 1
#else
#define NIMBUS_SPEND_FIGURES 0
#endif
