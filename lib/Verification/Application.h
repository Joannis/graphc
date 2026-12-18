#pragma once
#include "graphc/Verification/Verification.h"

namespace graphc::detail {
// A source application requires unit coverage in addition to the launch
// policy. Only the latter identifies a pinned library selection.
Report verifyApplication(Engine &, const EvidencePolicy &launchPolicy, unsigned jobs);
} // namespace graphc::detail
