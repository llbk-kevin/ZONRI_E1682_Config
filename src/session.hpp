#pragma once
#include "device.hpp"

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <set>

namespace e1682 {
enum class Action { connect, refresh, range, rate, network, restart, restore };
enum class Field : unsigned { ip = 1, port = 2, gateway = 4, mask = 8, mac = 16, range = 32, rate = 64 };
using Fields = unsigned;
constexpr Fields flag(Field f) { return static_cast<Fields>(f); }
constexpr bool has(Fields fields, Field f) { return (fields & flag(f)) != 0; }
constexpr Fields networkFields = 31;
struct ScanSettings {
    unsigned concurrency{48}, intervalMs{14};
    bool valid() const { return concurrency >= 1 && concurrency <= 64 && intervalMs >= 14 && intervalMs <= 1000; }
};
Network restoredNetwork(Network current, Fields fields);
enum class Phase { offline, connecting, ready, busy, restartPending, restarting };
struct Target {
    Endpoint endpoint;
    Adapter adapter;
    Subnet subnet;
    std::optional<Mac> expectedMac{};
    bool directed{};
};
struct Job {
    Action action{};
    Target target{};
    std::uint16_t value{};
    Network network{};
    Fields fields{};
};
struct Hit {
    Target target;
    Info info;
};
std::vector<Subnet> recommendedSubnets(Ip local);
struct ScanProgress {
    unsigned checked{}, total{}, found{};
    bool finished{}, stopped{};
    std::vector<std::pair<Subnet, std::wstring>> skipped;
    std::wstring nativeNote;
};
enum class LinkPath { none, tcp, directed };
enum class EventKind { state, snapshot, hit, networkPending, progress };
struct Event {
    EventKind kind{};
    Phase phase{};
    std::wstring text;
    std::optional<Info> info;
    std::optional<Target> target;
    std::optional<Hit> hit;
    std::optional<Network> pending;
    std::optional<Network> previous;
    std::wstring adapterKey;
    ScanProgress progress;
    Fields applied{};
    LinkPath path{};
    bool directed{}, uncertain{}, verified{};
};

class Session {
public:
    using OpenDevice = std::function<void(Connection&, Endpoint, Binding, std::stop_token)>;
    Session(bool elevated, std::function<void()> notify, NetworkService* service = nullptr, OpenDevice openDevice = {});
    ~Session();
    void submit(Job job);
    void cancel();
    void startScan(Adapter adapter, std::uint16_t port, std::vector<Subnet> ranges, ScanSettings settings = {});
    void stopScan();
    std::deque<Event> drain();
private:
    void run(std::stop_token stop);
    void execute(const Job& job, std::stop_token stop);
    void emit(Event event);
    void state(Phase phase, std::wstring text);
    void snapshot(const Info& info, Fields applied = 0);
    void pendingEvent(Fields applied = 0, bool verified = false);
    struct ProbeAddress {
        NET_IFINDEX index{};
        Ip ip{};
        auto operator<=>(const ProbeAddress&) const = default;
        bool sharesLink(const ProbeAddress& other) const {
            return ip == other.ip && (!index || !other.index || index == other.index);
        }
    };
    void reserve(ProbeAddress endpoint, bool additional, std::stop_token stop);
    static bool containsAddress(const std::set<ProbeAddress>& entries, ProbeAddress address);
    void finishRestart(std::stop_token stop);
    void open(const Target& target, std::stop_token stop);
    std::wstring disconnect();
    void closeLink();
    void renewPin(bool force = false);
    Info readTarget(const Target& target, std::stop_token stop);
    void fail(const std::wstring& message);
    Target networkTarget(const Network& desired) const;
    Target checkDestination(const Info& before, const Network& desired, std::stop_token stop);
    void stageNetwork(const Info& before, const Network& desired, Target target, Fields applied, std::stop_token stop);
    void clearPending(bool verified);
    std::wstring pendingStatus(bool offLink = false) const;
    Target retryTarget(Target requested) const;
    Info readRestoredMac(const Info& before, std::stop_token stop, bool reconnect);
    void confirmMac(const Info& before, const Info& current);
    bool verified(const Info& before, const Info& after) const;
    Fields pendingAdc_{};
    void restore(Fields fields, std::stop_token stop);
    OpenDevice openDevice_;
    NetworkService* service_;
    bool elevated_;
    std::function<void()> notify_;
    std::mutex mutex_;
    std::condition_variable_any signal_;
    std::deque<Event> events_;
    std::optional<Job> job_;
    std::stop_source cancel_;
    Connection connection_;
    TemporaryAddress lease_;
    Binding binding_{};
    unsigned pin_{};
    Clock::time_point nextPinRenewal_{};
    Target active_{};
    std::optional<Info> last_, pendingBoard_, unverifiedMac_;
    std::optional<Target> pendingTarget_;
    bool networkUncertain_{}, restartRequested_{};
    std::optional<Network> previous_, pending_;
    bool online_{};
    std::mutex endpointMutex_;
    std::condition_variable_any endpointFree_;
    std::set<ProbeAddress> reserved_, probing_;
    std::optional<std::pair<ProbeAddress, std::stop_source>> nativeProbe_;
    Adapter sessionAdapter_;
    std::optional<Hit> verifiedHit_; // Protected by endpointMutex_, shared with discovery.
    std::jthread scanner_;
    std::jthread thread_;
};
}
