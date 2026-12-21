// The page of an engine-2 image (-DNIMBUS_ENGINE=2).
#undef NIMBUS_ENGINE
#define NIMBUS_ENGINE 2
#define PAGE_FN engine2Page
#define sendConfigPage sendConfigPageE2
#define sendPageScript sendPageScriptE2
#define sendLogo sendLogoE2
#include "engine_page.inc"
