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
};
enum class EventKind { state, snapshot, hit, networkPending, progress };
struct Event {
    EventKind kind{};
    Phase phase{};
    std::wstring text;
    std::optional<Info> info;
    std::optional<Hit> hit;
    std::optional<Network> pending;
    std::optional<Network> previous;
    ScanProgress progress;
    Fields applied{};
};

class Session {
public:
    using OpenDevice = std::function<void(Connection&, Endpoint, Binding, std::stop_token)>;
    Session(bool elevated, std::function<void()> notify, AddressService* service = nullptr, OpenDevice openDevice = {});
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
    void pendingEvent(Fields applied = 0);
    void reserve(Endpoint endpoint, bool additional, std::stop_token stop);
    void finishRestart(std::stop_token stop);
    void open(const Target& target, std::stop_token stop);
    void disconnect();
    void fail(const std::wstring& message);
    void checkDestination(const Info& before, const Network& desired, std::stop_token stop);
    void stageNetwork(const Info& before, const Network& desired, Fields applied, std::stop_token stop);
    bool verified(const Info& before, const Info& after) const;
    Fields pendingAdc_{};
    void restore(Fields fields, std::stop_token stop);
    OpenDevice openDevice_;
    AddressService* service_;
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
    Target active_{};
    std::optional<Info> last_, pendingBoard_;
    std::optional<Network> previous_, pending_;
    bool online_{};
    std::mutex endpointMutex_;
    std::condition_variable_any endpointFree_;
    std::set<Ip> reserved_, probing_;
    Adapter sessionAdapter_;
    std::optional<Hit> verifiedHit_; // Protected by endpointMutex_, shared with discovery.
    std::jthread scanner_;
    std::jthread thread_;
};
}
