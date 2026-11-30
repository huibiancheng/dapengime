#include <fcitx/addonfactory.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonmanager.h>
#include <fcitx/instance.h>

#include "engine.h"

namespace {

class DapengimeFactory : public fcitx::AddonFactory {
public:
    fcitx::AddonInstance *create(fcitx::AddonManager *manager) override {
        return new dapeng::Engine(manager->instance());
    }
};

} // namespace

FCITX_ADDON_FACTORY_V2(dapengime, DapengimeFactory);
