// The transport this build carries itself: libcurl's, or none.
//
// Exactly one of CurlHttpTransport.cpp and NullHttpTransport.cpp defines it,
// chosen by XPCOG_WITH_CURL, the same one-of-two-translation-units arrangement
// as the Null* integrations in platform/.

#pragma once

#include "xpcog/core/net/HttpTransport.hpp"

#include <memory>

namespace xpcog::detail {

/// Shared and created once; null when the build has no transport of its own.
[[nodiscard]] std::shared_ptr<IHttpTransport> builtinHttpTransport();

}  // namespace xpcog::detail
