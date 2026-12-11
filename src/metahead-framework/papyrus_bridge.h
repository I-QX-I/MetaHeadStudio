#pragma once
#include "../../include/MetaHeadStudio/API.h"
#include <atomic>

namespace metahead_script {
using SubmitForSession = uint32_t (*)(const MHS_Request*, MHS_Callback, void*, uint64_t) noexcept;
bool Install(const std::atomic<uint64_t>& session, SubmitForSession submit);
}
