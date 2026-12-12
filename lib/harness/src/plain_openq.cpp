// plain/openq.h: openq.edit on engine 2 (lane E2-Z6, gap G04), engine 1's handler under engine 2's declaration.
#include "nimbus/harness/plain/openq.h"

#include "nimbus/harness/plain/request.h"   // toolDecl, declSchema

namespace agent {
namespace plain {

bool bindOpenQ(nimbus::orch::ToolRegistry& reg, const nimbus::orch::OpenQToolContext& ctx) {
  const auto* d = toolDecl("openq.edit");
  if (!d) return false;
  reg.add("openq.edit", d->description,
          [ctx](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who) {
            return nimbus::orch::openQEdit(ctx, a, who);
          },
          declSchema(*d, false));
  reg.setAdminOnly("openq.edit");
  return true;
}

}  // namespace plain
}  // namespace agent
