#pragma once

// Bundled kernels compile into either the SDK archive or a CLI plugin. Plugin
// builds must select the deferred-registration header before flow.hpp is seen.
#ifdef LAMFLOW_KERNEL_PLUGIN
#include "lamflow/plugin.hpp"
#else
#include "lamflow/flow.hpp"
#endif
