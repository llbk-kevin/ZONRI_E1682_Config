#pragma once
#include "device.hpp"
#include <mutex>

namespace e1682 {
bool isElevated();
int serveAddressRequests(DWORD parent);

class ElevatedAddresses final : public AddressService {
public:
    ~ElevatedAddresses();
    bool request();
    Binding acquire(const Adapter& adapter, Subnet subnet, Ip excluded, unsigned& handle) override;
    void renew(unsigned handle) override;
    void release(unsigned handle) noexcept override;
private:
    struct Request;
    struct Reply;
    Reply exchange(const Request& request);
    HANDLE pipe_{INVALID_HANDLE_VALUE};
    std::mutex mutex_;
    friend int serveAddressRequests(DWORD parent);
};
}
