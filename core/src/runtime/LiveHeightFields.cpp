#include "me/physics/LiveHeightFields.h"

#include <atomic>

namespace me {

namespace {
std::atomic<const LiveHeightFields*> g_fields{nullptr};
}

void setLiveHeightFields(const LiveHeightFields* fields) { g_fields.store(fields, std::memory_order_release); }
const LiveHeightFields* liveHeightFields() { return g_fields.load(std::memory_order_acquire); }

}  // namespace me
