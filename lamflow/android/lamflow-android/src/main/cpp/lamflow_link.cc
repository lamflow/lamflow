// Anchor translation unit for assembling liblamflow.so from liblamflow_core.a
// and liblamflow_kernels.a with whole-archive kernel registration.
#include "lamflow/flow.h"

static_assert(LAMFLOW_ABI_VERSION == 6u, "Unexpected LamFlow Core ABI version");
