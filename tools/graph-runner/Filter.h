#pragma once

namespace graphc::worker {
// Install once after linking, before invoking any generated code. Failure is
// fatal to this worker. Process-only builds retain the outer resource limits.
bool restrictExecution(bool external = false) noexcept;
inline int restrictTask() noexcept { return restrictExecution(false); }
} // namespace graphc::worker
