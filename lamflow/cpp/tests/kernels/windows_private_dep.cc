#include "lamflow/plugin.h"

#ifndef LAMFLOW_WINDOWS_DEP_VALUE
#define LAMFLOW_WINDOWS_DEP_VALUE 37
#endif

extern "C" LAMFLOW_PLUGIN_EXPORT int lamflow_windows_private_dep_value() {
  return LAMFLOW_WINDOWS_DEP_VALUE;
}
