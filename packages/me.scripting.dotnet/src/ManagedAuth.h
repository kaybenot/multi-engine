#pragma once
// Authentication by C# (package me.auth) for the netcode (me/replication/Auth.h). See ManagedAuth.cpp.
#include <cstdint>
#include <memory>

#include "me/replication/Auth.h"

namespace me {
class ManagedModule;
class ServerHost;
}  // namespace me

namespace me::managed_auth {

// Null when the project has no me.auth (or C# declines): the server takes everyone, the client sends no credential.
std::unique_ptr<IServerAuthenticator> createAuthenticator(const ManagedModule& module, ServerHost& server);
std::unique_ptr<ICredentialSource> createCredentialSource(const ManagedModule& module, int clientIndex);

// NativeApi::processAuthComplete: hands a verdict (JSON) to the server whose process pointer it names. Any thread.
int32_t complete(void* process, ClientId client, const char* decisionJson);
// NativeApi::processAccount / clientAccount: the account as JSON into the buffer; returns the JSON's length (0: none).
uint32_t writeAccount(const PlayerAccount* account, char* buffer, uint32_t capacity);

}  // namespace me::managed_auth
