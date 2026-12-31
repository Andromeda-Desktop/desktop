#include "model/model_ports.h"

#include "model/agent_port.h"
#include "model/color_port.h"
#include "model/lock_port.h"
#include "model/magnifier_port.h"
#include "model/overview_port.h"
#include "model/pointer_port.h"
#include "model/still_port.h"
#include "model/xwayland_port.h"

namespace andromeda {

  ModelPorts::ModelPorts()
      : agent(&noAgent()), overview(&noOverview()), pointer(&noPointer()), xwayland(&noXwayland()), lock(&noLock()), still(&noStill()),
        color(&noColor()), magnifier(&noMagnifier()) {}

} // namespace andromeda
