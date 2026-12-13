#pragma once
// The runtime's C functions, looked up by name in the shared library
// ogccdb_runtime_c when the module first needs them.
#include "ogccdb/runtime/ogccdb_runtime.h"

struct FOgcCdbRuntimeApi
{
	decltype(&ogccdb_rt_default_options) DefaultOptions = nullptr;
	decltype(&ogccdb_rt_open) Open = nullptr;
	decltype(&ogccdb_rt_close) Close = nullptr;
	decltype(&ogccdb_rt_last_error) LastError = nullptr;
	decltype(&ogccdb_rt_update) Update = nullptr;
	decltype(&ogccdb_rt_get_tile) GetTile = nullptr;
	decltype(&ogccdb_rt_get_stats) GetStats = nullptr;
	decltype(&ogccdb_rt_extent) Extent = nullptr;
	decltype(&ogccdb_rt_set_option) SetOption = nullptr;  // may be missing in older libraries
};
