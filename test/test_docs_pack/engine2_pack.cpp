// The docs reader of an engine-2 image: lib/core/src/docs_pack.cpp with NIMBUS_ENGINE=2, compiled with its namespace
// `docs` under another name, beside the engine-1 reader the native build links. The headers it shares with the rest
// of the program come first, under their own names.
#include <cstring>

#include "nimbus/inflate.h"
#include "nimbus/orch/lexical.h"
#include "nimbus/orch/psram_alloc.h"
#include "packs.h"

#undef NIMBUS_ENGINE
#define NIMBUS_ENGINE 2
#define docs docs_engine2
#include "../../lib/core/src/docs_pack.cpp"
#include "nimbus/docs_pack_e2_data.h"
#include "pack_ops.inc"

PackUnderTest engine2Pack() { return packUnderTest("engine 2"); }
