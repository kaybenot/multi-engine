#include "me/netcode/NetComponents.h"

namespace me {

void registerNetComponents(ComponentRegistry& registry) {
    registry.add<ServerOnly>(kServerOnlyName, {});

    // A marker with no fields is not "replicated" by itself; AlwaysRelevant is read by the
    // server's interest management and never sent.
    registry.add<AlwaysRelevant>(kAlwaysRelevantName, {});
}

}  // namespace me
