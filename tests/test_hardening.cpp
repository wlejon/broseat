// Adversarial, fuzz, and concurrency hardening tests for broseat.
#include "check.h"
#include "broseat/autostart.h"
#include "broseat/event_queue.h"
#include "broseat/inhibit.h"
#include "broseat/seat.h"
#include "broseat/session.h"
#include "common/utils.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <fcntl.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace broseat;

namespace {

// Mock Seat backend for testing SeatDevice lifecycle, invalid FDs, VT switching,
// rapid device open/close/revoke churn, and concurrent event dispatch under TSan.
class MockSeat final : public Seat {
public:
    SeatBackendType backend_type() const noexcept override { return SeatBackendType::Logind; }
    const std::string& seat_name() const noexcept override { return name_; }
    bool is_active() const noexcept override { return active_.load(std::memory_order_relaxed); }

    std::unique_ptr<SeatDevice> open_device(const std::string& path, std::string* error) override {
        if (path.empty() || path.find('\0') != std::string::npos) {
            if (error) *error = "invalid device path";
            return nullptr;
        }
        int fd = -1;
#if defined(__linux__)
        int p[2] = {-1, -1};
        if (pipe2(p, O_CLOEXEC) == 0) {
            close(p[1]);
            fd = p[0];
        }
#endif
        int id = next_id_.fetch_add(1, std::memory_order_relaxed);
        open_count_.fetch_add(1, std::memory_order_relaxed);
        return std::make_unique<SeatDevice>(this, id, fd, path, detect_device_type(path));
    }

    bool close_device(int device_id) override {
        if (device_id < 0) return false;
        close_count_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    int switch_vt(int vt_number) override {
        if (vt_number <= 0 || vt_number > 63) return -1;
        notify(VtSwitched{vt_number});
        return 0;
    }

    int poll_fd() const noexcept override { return -1; }
    int dispatch(int) override { return 0; }
    EventQueue& event_queue() noexcept override { return queue_; }

    void set_event_callback(std::function<void(const Event&)> cb) override {
        std::lock_guard<std::mutex> lk(cb_mu_);
        cb_ = std::move(cb);
    }

    void acknowledge_device_pause(int device_id) override {
        ack_count_.fetch_add(1, std::memory_order_relaxed);
        (void)device_id;
    }

    void simulate_toggle(bool active) {
        active_.store(active, std::memory_order_relaxed);
        notify(SeatActiveChanged{active});
    }

    void simulate_pause(int device_id, bool force) {
        notify(SeatDevicePaused{device_id, force});
    }

    int open_count() const { return open_count_.load(std::memory_order_relaxed); }
    int close_count() const { return close_count_.load(std::memory_order_relaxed); }

private:
    void notify(const Event& ev) {
        queue_.push(ev);
        std::function<void(const Event&)> cb;
        {
            std::lock_guard<std::mutex> lk(cb_mu_);
            cb = cb_;
        }
        if (cb) cb(ev);
    }

    std::string name_ = "seat-mock";
    std::atomic<bool> active_{true};
    std::atomic<int> next_id_{1};
    std::atomic<int> open_count_{0};
    std::atomic<int> close_count_{0};
    std::atomic<int> ack_count_{0};
    EventQueue queue_;
    std::mutex cb_mu_;
    std::function<void(const Event&)> cb_;
};

void test_desktop_and_exec_fuzz(const fs::path& dir) {
    // Broken symlinks and malformed .desktop files must never throw or crash.
    const fs::path scan_dir = dir / "scan";
    fs::create_directories(scan_dir);
    std::error_code ec;
    fs::create_symlink(dir / "nonexistent_target.desktop", scan_dir / "broken.desktop", ec);

    const std::vector<std::string> hostile_desktops = {
        "",
        "[",
        "[]\nKey=Val\n",
        "[Desktop Entry]\n=\nNoEquals\n[[\nName[\n",
        std::string("[Desktop Entry]\nType=Application\nName=Null\0App\nExec=/bin/true\n", 62),
        "[Desktop Entry]\nType=Application\nHidden=maybe\nNoDisplay=2\nTerminal=yes\nOnlyShowIn=;;;\n",
        std::string(4096, 'A') + "\n[Desktop Entry]\n" + std::string(4096, '=') + "\n",
    };
    for (size_t i = 0; i < hostile_desktops.size(); ++i) {
        const fs::path p = scan_dir / ("bad_" + std::to_string(i) + ".desktop");
        std::ofstream ofs(p, std::ios::binary);
        ofs.write(hostile_desktops[i].data(), static_cast<std::streamsize>(hostile_desktops[i].size()));
        ofs.close();
        AutostartEntry parsed;
        std::string err;
        (void)AutostartManager::parse_desktop_file(p, &parsed, &err);
    }

    // Passing a regular file as a search directory + broken symlinks in scan_dir.
    auto discovered = AutostartManager::discover({scan_dir, scan_dir / "bad_0.desktop", dir / "missing"}, AutostartFilter{});
    (void)discovered;

    // Exec= fuzzing: unterminated quotes, trailing escapes, field codes, random bytes.
    const std::vector<std::string> hostile_execs = {
        "", "   \t\n ", "\"unterminated", "'unterminated", "trailing\\", "app %", "app %f %F %u %U %k %% %z",
        "\"a\\\"b\" 'c\\d' \\ \\\\",
    };
    for (const auto& ex : hostile_execs) {
        (void)AutostartManager::expand_exec_arguments(ex);
    }
    std::mt19937 rng(0x5EA7u);
    for (int i = 0; i < 2000; ++i) {
        std::string s(size_t(rng() % 64), '\0');
        for (char& c : s) c = char(rng() % 128);
        (void)AutostartManager::expand_exec_arguments(s);
    }

    // Directories must NOT be reported as executables by find_in_path.
    CHECK(!utils::find_in_path(dir.string()).has_value());
    CHECK(!utils::find_in_path("").has_value());
    CHECK(!utils::find_in_path("/nonexistent/broseat/path").has_value());

    // Sanitize unit name on hostile strings.
    CHECK_EQ(utils::sanitize_unit_name(""), std::string("app"));
    CHECK(!utils::sanitize_unit_name("../evil;rm -rf /").empty());
    CHECK_EQ(utils::sanitize_unit_name(std::string("a\0b", 3)).size(), size_t(3));
}

void test_device_and_inhibitor_lifecycle() {
    // Invalid FDs, double close/release, self-move.
    {
        SeatDevice empty;
        CHECK(!empty.is_valid());
        empty.close();
        CHECK_EQ(empty.release_fd(), -1);

        SeatDevice invalid_fd(nullptr, -1, -1, "/dev/null", DeviceType::Other);
        CHECK(!invalid_fd.is_valid());
        invalid_fd.close();
    }
    {
        InhibitorLock empty;
        CHECK(!empty.is_held());
        empty.release();
        empty.release();

#if defined(__linux__)
        int p[2] = {-1, -1};
        REQUIRE(pipe2(p, O_CLOEXEC) == 0);
        int read_fd = p[0];
        close(p[1]);
        {
            InhibitorLock lock(read_fd, "idle", "test", "reason", InhibitMode::Block);
            CHECK(lock.is_held());
            InhibitorLock moved(std::move(lock));
            CHECK(!lock.is_held());
            CHECK(moved.is_held());
            moved.release();
            CHECK(!moved.is_held());
            moved.release();
        }
        // Descriptor must now be closed.
        CHECK(fcntl(read_fd, F_GETFD) == -1);
#endif
    }

    // Concurrent open/close/switch-VT/revoke churn on MockSeat under TSan.
    MockSeat seat;
    std::atomic<int> events_seen{0};
    seat.set_event_callback([&](const Event& ev) {
        events_seen.fetch_add(1, std::memory_order_relaxed);
        if (const auto* paused = std::get_if<SeatDevicePaused>(&ev)) {
            seat.acknowledge_device_pause(paused->device_id);
        }
    });

    CHECK_EQ(seat.switch_vt(0), -1);
    CHECK_EQ(seat.switch_vt(-5), -1);
    CHECK_EQ(seat.switch_vt(64), -1);
    std::string err;
    CHECK(seat.open_device("", &err) == nullptr);
    CHECK(seat.open_device(std::string("/dev/dri/card0\0bad", 18), &err) == nullptr);

    std::atomic<bool> stop{false};
    std::thread churn([&] {
        for (int i = 0; i < 60; ++i) {
            auto d1 = seat.open_device("/dev/dri/card0", &err);
            auto d2 = seat.open_device("/dev/input/event0", &err);
            if (d1) {
                seat.simulate_pause(d1->device_id(), (i & 1) != 0);
                d1->close();
                d1->close();
            }
            if (d2) d2->close();
        }
        stop.store(true, std::memory_order_release);
    });
    std::thread vt_switcher([&] {
        int vt = 1;
        while (!stop.load(std::memory_order_acquire)) {
            seat.simulate_toggle((vt & 1) != 0);
            seat.switch_vt((vt % 12) + 1);
            (void)seat.is_active();
            ++vt;
            std::this_thread::yield();
        }
    });
    std::thread drainer([&] {
        while (!stop.load(std::memory_order_acquire)) {
            (void)seat.event_queue().drain();
            std::this_thread::yield();
        }
    });
    churn.join();
    vt_switcher.join();
    drainer.join();
    CHECK_EQ(seat.open_count(), seat.close_count());
    CHECK(events_seen.load() > 0);
}

void test_idle_and_event_queue_tsan() {
    // Negative timeout clamped to 0; out-of-order timestamps; reentrant set_event_callback.
    IdleAggregator agg(std::chrono::milliseconds(-500));
    CHECK(agg.idle_timeout() == std::chrono::milliseconds(0));
    auto t0 = std::chrono::steady_clock::now();
    agg.report_activity(t0 + std::chrono::seconds(10));
    CHECK(agg.current_idle_time(t0) == std::chrono::milliseconds(0));

    int reentrant_hits = 0;
    agg.set_event_callback([&](const Event&) {
        ++reentrant_hits;
        agg.set_event_callback({});  // replace callback while it is running
    });
    agg.set_idle_timeout(std::chrono::milliseconds(10));
    CHECK(agg.check_idle(t0 + std::chrono::seconds(20)));
    CHECK_EQ(reentrant_hits, 1);

    // EventQueue concurrent stress with wake replacement, clear, drain, wait_for.
    EventQueue q;
    std::atomic<int> wakes{0};
    q.set_wake([&] { wakes.fetch_add(1, std::memory_order_relaxed); });
    std::atomic<bool> done{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 200; ++i) {
                if ((i & 3) == 0) q.push(SeatActiveChanged{(i & 1) != 0});
                else if ((i & 3) == 1) q.push(VtSwitched{t * 100 + i});
                else if ((i & 3) == 2) q.push(SessionLockedChanged{(i & 1) != 0});
                else q.push(IdleStateChanged{true, std::chrono::milliseconds(i)});
                if (i == 100 && t == 0) q.set_wake([&] { wakes.fetch_add(1, std::memory_order_relaxed); });
            }
        });
    }
    std::thread consumer([&] {
        while (!done.load(std::memory_order_acquire)) {
            q.wait_for(std::chrono::milliseconds(5));
            (void)q.drain();
            (void)q.size();
            (void)q.empty();
        }
    });
    for (auto& th : threads) th.join();
    done.store(true, std::memory_order_release);
    q.push(VtSwitched{999});
    consumer.join();
    q.clear();
    CHECK(q.empty());
    CHECK(wakes.load() > 0);
}

#if defined(__linux__)
void test_linux_adversarial_validation() {
    // Environment variable validation rejects hostile names/NUL values.
    std::string err;
    const std::vector<std::string> bad_env_names = {"1INVALID", "A=B", "A;rm -rf /", "-flag", std::string("A\0B", 3)};
    for (const std::string& bad : bad_env_names) {
        err.clear();
        const std::vector<std::pair<std::string, std::string>> pairs{{bad, "val"}};
        CHECK(!export_environment(pairs, &err));
        CHECK(!err.empty());
        err.clear();
        CHECK(!unset_environment({bad}, &err));
        CHECK(!err.empty());
    }
    err.clear();
    const std::vector<std::pair<std::string, std::string>> nul_val{{"BROSEAT_VALID_NAME", std::string("a\0b", 3)}};
    CHECK(!export_environment(nul_val, &err));
    CHECK(!err.empty());

    // Systemd unit name validation rejects hostile unit names.
    const std::vector<std::string> bad_units = {
        "", "-evil", "foo;bar", "foo bar", "../etc/passwd", std::string(300, 'a'), std::string("a\0b", 3)};
    for (const std::string& bad_unit : bad_units) {
        err.clear();
        CHECK(!start_unit(bad_unit, "replace", &err));
        CHECK(!stop_unit(bad_unit, "replace", &err));
        CHECK(!restart_unit(bad_unit, "replace", &err));
        CHECK(!reset_failed_unit(bad_unit, &err));
        CHECK(!is_unit_active(bad_unit, &err));
    }

    // InhibitManager adversarial & callback reentrancy (must NOT deadlock!).
    if (auto inh = InhibitManager::create(&err)) {
        err.clear();
        CHECK(inh->inhibit("", "who", "why", InhibitMode::Block, &err) == nullptr);
        CHECK(!err.empty());
        CHECK(inh->inhibit(std::string("idle\0x", 6), "who", "why", InhibitMode::Block, &err) == nullptr);
        CHECK(!inh->is_inhibited(""));

        bool reentered = false;
        inh->set_event_callback([&](const Event&) {
            // Re-entering InhibitManager from its own event callback used to deadlock!
            (void)inh->list_inhibitors(nullptr);
            reentered = true;
        });
        std::string ierr;
        auto lock = inh->inhibit("idle", "broseat-hardening-" + std::to_string(getpid()), "reentrancy-test",
                                 InhibitMode::Block, &ierr);
        if (lock && lock->is_held()) {
            CHECK(reentered);
            CHECK(inh->is_inhibited("idle"));
            // Partial substring must not falsely match colon-delimited "what" tokens.
            CHECK(!inh->is_inhibited("id"));
            lock->release();
        }
    }

    // SessionManager adversarial VT bounds & concurrent access under TSan.
    if (auto sm = SessionManager::create(&err)) {
        CHECK(!sm->switch_vt(0));
        CHECK(!sm->switch_vt(64));
        CHECK(!sm->switch_vt(std::numeric_limits<uint32_t>::max()));

        std::atomic<bool> stop{false};
        std::thread reader([&] {
            while (!stop.load(std::memory_order_acquire)) {
                (void)sm->is_locked();
                (void)sm->event_queue().drain();
                std::this_thread::yield();
            }
        });
        for (int i = 0; i < 50; ++i) {
            sm->set_event_callback([](const Event&) {});
            sm->event_queue().push(SessionLockedChanged{(i & 1) != 0});
            (void)sm->dispatch(0);
        }
        stop.store(true, std::memory_order_release);
        reader.join();
    }
}
#endif

}  // namespace

int main() {
    fs::path dir = fs::temp_directory_path() /
                   ("broseat_test_hardening_" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);

    test_desktop_and_exec_fuzz(dir);
    test_device_and_inhibitor_lifecycle();
    test_idle_and_event_queue_tsan();
#if defined(__linux__)
    test_linux_adversarial_validation();
#endif

    std::error_code ec;
    fs::remove_all(dir, ec);
    return bstest::finish("test_hardening");
}
