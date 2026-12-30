#pragma once

#include "app_state.hpp"

#include <bamboo/core/app.hpp>
#include <bamboo/ui/element.hpp>

namespace nitrosense {

bamboo::Element build_root_view(bamboo::Ui& ui, AppState& app);

void register_global_shortcuts(bamboo::Ui& ui, AppState& app);

} // namespace nitrosense
