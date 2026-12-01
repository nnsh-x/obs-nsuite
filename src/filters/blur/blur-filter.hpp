#pragma once

namespace nsuite::blur {

// Registers the rectangle blur filters: "nsuite_redact_blur" (always masks)
// and "nsuite_region_blur" (plain blur). Call from obs_module_load.
void register_filters();

} // namespace nsuite::blur
