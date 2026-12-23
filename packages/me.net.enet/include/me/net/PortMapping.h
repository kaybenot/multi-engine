#pragma once
// Asks the home router to forward a UDP port to this machine (docs/design/network-security.md, stage 4): what a player
// hosting a co-op game needs so friends on the internet can reach it, without opening the port by hand. Tries NAT-PMP
// (RFC 6886: Apple routers, many others, PCP routers answer it too) and then UPnP IGD (most home routers). Runs on a
// worker thread; the mapping is removed when the object is destroyed (and expires on the router by itself anyway).
//
// It does not help behind a carrier-grade NAT or a router with both turned off: then friends need port forwarding,
// a VPN or a relay (see the design note).
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace me {

struct PortMappingResult {
    bool ok = false;
    std::string method;           // "NAT-PMP" or "UPnP"
    std::string externalAddress;  // the router's public address ("" if it did not say)
    uint16_t externalPort = 0;
    std::string error;            // why it failed, for the log
};

struct PortMappingOptions {
    uint16_t port = 0;                    // the local UDP port (and the external one asked for)
    uint32_t lifetimeSeconds = 7200;      // how long the router keeps it (renewed before it runs out)
    std::string description = "Multi Engine game";
    // Tests: talk to these instead of the router found on the network.
    std::optional<std::string> gateway;   // NAT-PMP: the router's IPv4 address (default: the default gateway)
    uint16_t natPmpPort = 5351;
    bool natPmp = true;
    bool upnp = true;
    std::optional<std::string> upnpLocation;  // UPnP: the device description URL (default: found by SSDP)
    std::string ssdpAddress = "239.255.255.250";  // where the UPnP search goes: this group on every interface
    uint16_t ssdpPort = 1900;
    int timeoutMs = 2500;                     // per method
};

class PortMapping {
public:
    explicit PortMapping(PortMappingOptions options);
    ~PortMapping();  // removes the mapping (waits for the worker, at most about a second more)
    PortMapping(const PortMapping&) = delete;
    PortMapping& operator=(const PortMapping&) = delete;

    bool done() const { return done_.load(); }
    PortMappingResult result() const;

    // Building blocks (exposed for tests).
    static std::vector<uint8_t> natPmpMapRequest(uint16_t internalPort, uint16_t externalPort, uint32_t lifetime);
    // A NAT-PMP answer to a UDP map request: false if it is not one or the router refused (error set).
    static bool parseNatPmpMap(const uint8_t* data, size_t size, uint16_t& externalPort, uint32_t& lifetime, std::string* error);
    static bool parseNatPmpAddress(const uint8_t* data, size_t size, std::string& address);
    // The LOCATION header of an SSDP answer ("" if none).
    static std::string ssdpLocation(std::string_view response);
    // From a device description: the control URL and service type of its WANIPConnection / WANPPPConnection, resolved
    // against the description's URL. False if it has none.
    static bool findWanService(std::string_view description, std::string_view descriptionUrl, std::string& controlUrl,
                               std::string& serviceType);
    // The text of the first element with this local name ("NewExternalIPAddress"), "" if none.
    static std::string xmlValue(std::string_view xml, std::string_view name);

private:
    void run();
    bool tryNatPmp(PortMappingResult& out);
    bool tryUpnp(PortMappingResult& out);
    std::vector<std::string> findRouters();
    bool mapThrough(const std::string& location, PortMappingResult& out);
    void removeMapping();

    PortMappingOptions options_;
    mutable std::mutex mutex_;
    PortMappingResult result_;
    std::atomic<bool> done_{false};
    std::atomic<bool> stop_{false};
    // what removeMapping needs
    std::string upnpControl_, upnpService_;
    std::string gateway_;
    std::thread worker_;
};

// Default gateway (IPv4) of this machine, "" if unknown.
std::string defaultGatewayIPv4();

}  // namespace me
