#pragma once

namespace nsuite::spout {

// Registers the "nsuite_spout_capture" input source, which shows the video of
// a Spout sender. Call from obs_module_load.
void register_source();

} // namespace nsuite::spout
