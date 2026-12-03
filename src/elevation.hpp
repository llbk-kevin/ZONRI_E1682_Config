#pragma once
#include "device.hpp"
#include <mutex>

namespace e1682 {
bool isElevated();
int serveNetworkRequests(DWORD parent);

class ElevatedNetwork final : public NetworkService {
public:
    ~ElevatedNetwork();
    bool request();
    std::wstring startupIssue() const override { return startupIssue_; }
    Binding acquire(const Adapter& adapter, Subnet subnet, Ip excluded, unsigned& handle) override;
    void renew(unsigned handle) override;
    void release(unsigned handle) noexcept override;
    MacCandidates collect(Binding binding, Ip target, std::stop_token stop) override;
    unsigned pin(Binding binding, Endpoint endpoint, const Mac& mac) override;
    void checkPin(Binding binding, Endpoint endpoint, const Mac& mac, unsigned owned) override;
    void renewPin(unsigned handle) override;
    void releasePin(unsigned handle) override;
private:
    struct Request;
    struct Reply;
    Reply exchange(const Request& request);
    HANDLE pipe_{INVALID_HANDLE_VALUE}, process_{};
    std::mutex mutex_;
    std::wstring startupIssue_;
    friend int serveNetworkRequests(DWORD parent);
};
}
