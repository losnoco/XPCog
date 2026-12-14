// The stand-in for a build configured without XPCOG_WITH_CURL. Such a build
// reaches the network only through a transport its platform installs -- which
// is what the Android player does -- and otherwise not at all.

#include "BuiltinHttpTransport.hpp"

namespace xpcog::detail {

std::shared_ptr<IHttpTransport> builtinHttpTransport() { return nullptr; }

}  // namespace xpcog::detail
