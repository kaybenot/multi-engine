#include "me/runtime/WorldHost.h"

#include "me/packages/Package.h"

namespace me {

void notifyServerWorldCreated(const PackageSet* packages, WorldHost& host) {
    if (packages) packages->each<WorldHooks>([&](WorldHooks& h) { h.onServerWorldCreated(host); });
}

void notifyServerWorldDestroyed(const PackageSet* packages, WorldHost& host) {
    if (packages) packages->eachReverse<WorldHooks>([&](WorldHooks& h) { h.onServerWorldDestroyed(host); });
}

void notifyClientWorldCreated(const PackageSet* packages, WorldHost& host) {
    if (packages) packages->each<WorldHooks>([&](WorldHooks& h) { h.onClientWorldCreated(host); });
}

void notifyClientWorldDestroyed(const PackageSet* packages, WorldHost& host) {
    if (packages) packages->eachReverse<WorldHooks>([&](WorldHooks& h) { h.onClientWorldDestroyed(host); });
}

}  // namespace me
