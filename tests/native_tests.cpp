#include "native.hpp"
#include <iostream>
#include <stdexcept>

using namespace e1682;

// Exercise address selection without creating an IPv4 alias or depending on Windows DAD timing.
static void temporaryAddressTests() {
    const Adapter adapter{{7,0xc0a801fd}, L"Test", 24};
    constexpr Subnet subnet{0xc0a80100,24};
    const auto end = Clock::now()+addressDetectionBudget;
    unsigned attempts{};
    const auto result = selectTemporaryAddress(adapter,subnet,subnet.last(),{},[&](Ip ip, auto deadline) {
        if (ip != subnet.last()-2-attempts || deadline!=end)
            throw std::runtime_error("address selection reused an excluded IP or extended its deadline");
        return ++attempts==4;
    }, end);
    if (attempts!=4 || result.index!=7 || result.source!=subnet.last()-5)
        throw std::runtime_error("fourth address should be usable");

    for (bool expired : {false,true}) {
        attempts = 0;
        try {
            selectTemporaryAddress(adapter,subnet,0,{},[&](Ip, auto) { ++attempts; return false; },
                                   expired ? Clock::now() : end);
            throw std::runtime_error("address selection accepted an unavailable candidate");
        } catch (const Failure& error) {
            if (attempts!=(expired?0u:4u) || (error.message.find(L"timed out")!=std::wstring::npos)!=expired)
                throw std::runtime_error("address conflict count or timeout reason");
        }
    }
    std::stop_source cancel;
    attempts = 0;
    try {
        selectTemporaryAddress(adapter,subnet,0,cancel.get_token(),[&](Ip,auto) {
            ++attempts;
            cancel.request_stop();
            return false;
        });
        throw std::runtime_error("address selection ignored cancellation");
    } catch (const Cancelled&) {
        if (attempts!=1) throw std::runtime_error("candidate retried after cancellation");
    }
}

int main() {
    try {
        temporaryAddressTests();
        const Mac pc{2, 0, 0, 0, 0, 1}, board{2, 0, 0, 0, 0, 2};
        const Ip local = 0xc0a801fe;
        const Bytes arp{
            0,1, 8,0, 6,4, 0,2,
            2,0,0,0,0,2, 192,168,1,250, 2,0,0,0,0,1, 192,168,1,254
        };
        const auto check = [&](const Bytes& frame, LinkFrame link, std::optional<Mac> expected) {
            if (arpReply(frame, link, factoryIp, local, pc) != expected)
                throw std::runtime_error("ARP reply decoding failed");
        };
        Bytes ethernet{2,0,0,0,0,1, 2,0,0,0,0,2, 8,6};
        ethernet.insert(ethernet.end(), arp.begin(), arp.end());
        check(ethernet, LinkFrame::ethernet, board);
        auto vlan = ethernet;
        vlan.insert(vlan.begin() + 12, {0x81, 0, 0, 1});
        check(vlan, LinkFrame::ethernet, board);
        ethernet[21] = 1; // Request opcode.
        check(ethernet, LinkFrame::ethernet, {});
        vlan[32] ^= 0xff; // Sender IPv4.
        check(vlan, LinkFrame::ethernet, {});
        Bytes wifi(26);
        wifi[0] = 0x88; // QoS data.
        wifi[1] = 0x42; // From DS; NDIS may leave the Protected bit set.
        std::copy(pc.begin(), pc.end(), wifi.begin() + 4);
        std::copy(board.begin(), board.end(), wifi.begin() + 16);
        wifi.insert(wifi.end(), {0xaa,0xaa,0x03,0,0,0,8,6});
        wifi.insert(wifi.end(), arp.begin(), arp.end());
        check(wifi, LinkFrame::wlan, board);
        auto broken = wifi;
        broken[16] = 4;
        check(broken, LinkFrame::wlan, {});
        wifi.pop_back();
        check(wifi, LinkFrame::wlan, {});
        std::cout << "ARP fixtures passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
