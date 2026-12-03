#pragma once
#include "device.hpp"

namespace e1682 {
constexpr Ip factoryIp = 0xc0a801fa;

void recordTemporaryAddress(const MIB_UNICASTIPADDRESS_ROW& row);
void forgetTemporaryAddress(const MIB_UNICASTIPADDRESS_ROW& row);
void recoverTemporaryAddresses();
void abortOwnedTcp(DWORD owner, Binding binding, Endpoint endpoint);

enum class LinkFrame { ethernet, wlan };
std::optional<Mac> arpReply(std::span<const std::uint8_t> frame, LinkFrame link,
                            Ip target, Ip source, const Mac& local);

class NativeCapture {
public:
    MacCandidates scan(Binding binding, Ip target, std::stop_token stop, DWORD owner = GetCurrentProcessId());
    static void recover();
};

class NeighborPin {
public:
    NeighborPin(Binding binding, Ip target, const Mac& mac, DWORD owner);
    ~NeighborPin();
    NeighborPin(const NeighborPin&) = delete;
    NeighborPin& operator=(const NeighborPin&) = delete;
    void verify() const;
    void release();
    static void recover();
    static void check(Binding binding, Ip target, DWORD owner, bool owned = false);
    static bool recoveryPending(NET_IFINDEX index, Ip target);
private:
    MIB_IPNET_ROW2 row_{};
    std::wstring record_;
    bool owned_{};
};
}
