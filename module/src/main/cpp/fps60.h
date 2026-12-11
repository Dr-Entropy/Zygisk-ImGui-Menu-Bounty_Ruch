#pragma once
#include "gg_engine.h"
#include <chrono>

namespace gg {

// Compatible with the existing menu and Engine interface.
// OFF means that both saved values were successfully restored and read back.
class Fps60 {
public:
    explicit Fps60(Engine &engine, uintptr_t baseOverride = 0)
        : e_(engine), baseOverride_(baseOverride) {}

    ~Fps60() { stopThread(); }
    bool enabled() const { return enabled_.load(); }

    void enableAsync() { dispatch(true); }
    void disableAsync() { dispatch(false); }

    static uintptr_t pickBase(const std::vector<MapEntry> &maps) {
        uintptr_t end = 0;
        for (const auto &m : maps) {
            if (m.path.find("libunity.so:bss") != std::string::npos)
                return m.start;
        }
        for (const auto &m : maps) {
            if (m.path.find("libunity.so") != std::string::npos) {
                end = m.end;
            } else {
                if (end && m.start == end &&
                    m.path.find("bss") != std::string::npos) return m.start;
                end = 0;
            }
        }
        return 0;
    }

    bool enable() {
        std::lock_guard<std::mutex> lock(mu_);
        if (enabled_) {
            e_.log("FPS 60: already active or restore pending");
            return false;
        }
        const uintptr_t base = baseOverride_ ? baseOverride_ : pickBase(Engine::readMaps());
        if (!base) {
            e_.log("FPS 60: base not found");
            return false;
        }
        for (int i = 0; i < 2; ++i) {
            addr_[i] = static_cast<uintptr_t>(static_cast<intptr_t>(base) + kOffsets[i]);
            if (!e_.rdMem(addr_[i], &orig_[i], sizeof(orig_[i])) ||
                (orig_[i] != 30 && orig_[i] != 60)) {
                e_.log("FPS 60: original value invalid at slot " + std::to_string(i + 1));
                return false;
            }
        }
        e_.log("FPS 60: saved originals = " + std::to_string(orig_[0]) + ", " + std::to_string(orig_[1]));
        if (orig_[0] == 60 && orig_[1] == 60)
            e_.log("FPS 60: original values already 60; Disable will restore 60, not force 30");

        enabled_ = true; // keep the undo action available until restoration succeeds
        for (int i = 0; i < 2; ++i) {
            if (!writeVerified(i, 60)) {
                e_.log("FPS 60: enable write failed; attempting rollback");
                restoreLocked();
                return false;
            }
        }
        startThread();
        e_.log("FPS 60: enabled");
        return true;
    }

    void disable() {
        std::lock_guard<std::mutex> lock(mu_);
        // Join the writer before restoring so it cannot overwrite saved values.
        stopThread();
        if (!enabled_) {
            e_.log("FPS 60: already disabled");
            return;
        }
        restoreLocked();
    }

private:
    static constexpr int64_t kOffsets[2] = {-95724, 437776};
    Engine &e_;
    uintptr_t baseOverride_;
    std::mutex mu_;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> run_{false};
    uintptr_t addr_[2] = {};
    int32_t orig_[2] = {};
    std::thread th_;

    void dispatch(bool turnOn) {
        if (e_.busy.exchange(true)) return;
        std::thread([this, turnOn] {
            if (turnOn) enable();
            else disable();
            e_.busy = false;
        }).detach();
    }

    bool writeVerified(int i, int32_t value) {
        int32_t actual = 0;
        if (e_.rdMem(addr_[i], &actual, sizeof(actual)) && actual == value)
            return true;
        if (!e_.wrMem(addr_[i], &value, sizeof(value))) return false;
        return e_.rdMem(addr_[i], &actual, sizeof(actual)) && actual == value;
    }

    void restoreLocked() {
        bool restored[2] = {false, false};
        // Bounded retries only; never keep a background freeze active on Disable.
        for (int attempt = 0; attempt < 3; ++attempt) {
            for (int i = 0; i < 2; ++i) {
                if (!restored[i]) restored[i] = writeVerified(i, orig_[i]);
            }
            if (restored[0] && restored[1]) break;
            if (attempt < 2) std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
        // Read both again before advertising a successful rollback.
        for (int i = 0; i < 2; ++i) {
            int32_t actual = 0;
            const bool read = e_.rdMem(addr_[i], &actual, sizeof(actual));
            restored[i] = restored[i] && read && actual == orig_[i];
            e_.log("FPS 60: restore slot " + std::to_string(i + 1) +
                   " expected=" + std::to_string(orig_[i]) +
                   " actual=" + (read ? std::to_string(actual) : std::string("unreadable")));
        }
        if (restored[0] && restored[1]) {
            enabled_ = false;
            e_.log("FPS 60: OFF - original memory values verified");
        } else {
            e_.log("FPS 60: restore incomplete; freeze stopped; press Disable to retry");
        }
    }

    void startThread() {
        run_ = true;
        th_ = std::thread([this] {
            while (run_) {
                for (int i = 0; i < 2 && run_; ++i) {
                    int32_t actual = 0;
                    if (e_.rdMem(addr_[i], &actual, sizeof(actual)) && actual != 60) {
                        const int32_t value = 60;
                        e_.wrMem(addr_[i], &value, sizeof(value));
                    }
                }
                for (int k = 0; k < 5 && run_; ++k)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        });
    }

    void stopThread() {
        run_ = false;
        if (th_.joinable()) th_.join();
    }
};

constexpr int64_t Fps60::kOffsets[2];
} // namespace gg
