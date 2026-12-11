#include "xpcog/platform/SingleInstance.hpp"

#include <utility>

// Where there is nothing to claim the instance with, every launch is the
// player. Launches are never handed over, so the handler is never called.

namespace xpcog::platform {
namespace {

class NullSingleInstance final : public SingleInstance {
public:
    bool isPrimary() const override { return true; }
    void setHandler(Handler) override {}
};

}  // namespace

std::unique_ptr<SingleInstance> SingleInstance::claim(const std::string&,
                                                      const std::vector<std::string>&) {
    return std::make_unique<NullSingleInstance>();
}

}  // namespace xpcog::platform
