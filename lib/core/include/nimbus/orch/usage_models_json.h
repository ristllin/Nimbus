#pragma once
#include <cstddef>
#include <string>
#include <vector>

#include "nimbus/orch/usage_ledger.h"

// usage_models_json - the body of GET /api/usage/models (per-model prices, 2026-10).
// Portable so the worst-case size is host-tested; the device writes it into ONE
// PSRAM buffer sized by usageModelsJsonCap() and streams it chunked.
//
// {"asOf":"2026-10",
//  "models":[{prov,m,pIn,pOut,pCr,pCw,tIn,tOut,rIn,rOut,src,est}],   per model row
//  "residual":[{prov,pIn,pOut,pCr,pCw,rIn,rOut,src,est}],            earlier usage
//  "editable":{"<prov>":[{m,rIn,rOut,src,oIn,oOut}]},                the Prices table rows
//  "provRate":{"<prov>":{rIn,rOut,rCall,src,srcCall,fIn,fOut,fSrc,oIn,oOut,oSrc,est,
//                        callEst,approx,allEst,allApprox}}}
// provRate r* is the residual's price (earlier usage: spend from before model tracking
// started), f* the provider default (the owner's, else the built-in one: the Prices
// table's "Default for" row), o* the fold price (otherRate: the "~other" row's price;
// the page prices no day with it, usage_ledger.h bucketPrice does), allEst the all-time
// estimate (all-time tokens at today's prices, the All time tile). In editable[],
// oIn/oOut is the owner's own price for the model (0 = none) - not the fold price.
// Spend recorded
// after tracking started whose model was lost to a storage failure is part of the
// provider's "~other" entry in models[] (one is made when the ledger has none).
// Rates are micro-USD per 1M tokens (rCall: per 1000 calls); est is cents, src one of
// "owner" | "router" | "provider" | "est" | "none". p* are this period's tokens (as
// priced: clamped to the provider counters), t* all-time. For every provider, the
// models' est + its residual est + provRate.callEst add up EXACTLY to provRate.est,
// which equals byProvider.estCents (UsageLedger::estCents, the one formula).

namespace nimbus {
namespace orch {

struct EditableModels {
  std::string prov;
  std::string csv;   // comma-separated keys (editableModelKeys)
};

// An upper bound on the body for this ledger and these lists.
size_t usageModelsJsonCap(const UsageLedger& L, const std::vector<EditableModels>& editable);

// Write the body into buf (cap bytes, NUL-terminated). Returns the length, or 0 when
// it did not fit (never a truncated document).
size_t writeUsageModelsJson(const UsageLedger& L, const std::vector<EditableModels>& editable,
                            char* buf, size_t cap);

}  // namespace orch
}  // namespace nimbus
