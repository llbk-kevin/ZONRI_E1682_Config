#include "native.hpp"
#include <iostream>
#include <stdexcept>

using namespace e1682;

int main() {
    try {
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
