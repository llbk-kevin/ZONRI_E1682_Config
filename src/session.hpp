#pragma once
#include "device.hpp"

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace e1682 {
enum class Action { connect, refresh, scan, range, rate, network, restart };
enum class Phase { offline, ready, busy, restartPending, restarting };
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
    bool macUnlocked{};
    bool allowUnverified{};
};
struct Hit {
    Target target;
    Info info;
};
enum class EventKind { state, snapshot, hit, networkPending, message };
struct Event {
    EventKind kind{};
    Phase phase{};
    std::wstring text;
    std::optional<Info> info;
    std::optional<Hit> hit;
    std::optional<Network> pending;
    std::optional<Network> previous;
};

class Session {
public:
    Session(bool elevated, std::function<void()> notify);
    ~Session();
    void submit(Job job);
    void cancel();
    std::deque<Event> drain();
private:
    void run(std::stop_token stop);
    void execute(const Job& job, std::stop_token stop);
    void emit(Event event);
    void state(Phase phase, std::wstring text);
    void snapshot(const Info& info);
    void pendingEvent();
    void scan(const Target& target, std::stop_token stop);
    void finishRestart(std::stop_token stop);
    void open(const Target& target, std::stop_token stop);
    void disconnect();
    void fail(const std::wstring& message);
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
    bool canWrite_{};
    std::jthread thread_;
};
}
