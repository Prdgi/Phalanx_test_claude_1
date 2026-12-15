#pragma once

#include <cstddef>
#include <vector>

#include "phalanx/diagnostics.hpp"

namespace phalanx::detail {

/// Writes the payload of a failure diagnostic, read back by read_failure_diagnostic.
std::vector<std::byte> failure_payload(const FailureDiagnostic& diagnostic);

/// Writes the payload of a refusal diagnostic, read back by read_refusal_diagnostic.
std::vector<std::byte> refusal_payload(const RefusalDiagnostic& diagnostic);

} // namespace phalanx::detail
