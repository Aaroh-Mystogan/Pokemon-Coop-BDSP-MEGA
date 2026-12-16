// Pieces of src/common this module needs, without the rest of that folder
// (memory/string.cpp etc. aren't used here). nn_malloc / nn_free come from the
// game's own malloc/free, looked up at runtime.
#include "memory/nn_allocator.cpp"

// The ImGui renderer calls nvn::Device::GetInteger, an inline wrapper defined in
// nvn_CppMethods.h, from files that don't include that header. With hidden
// symbols nothing emitted it, so the module imported a function no one
// provides and crashed when the overlay started. Taking its address here makes
// this file emit the wrapper, so those calls link to it inside the module.
#include "nvn/nvn_CppMethods.h"

[[gnu::used]] static void (nvn::Device::*const kKeepDeviceGetInteger)(nvn::DeviceInfo, int*) const =
    &nvn::Device::GetInteger;
