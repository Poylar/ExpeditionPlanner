// PlanWorker.h - the search for the chain on a thread of its own, so that neither the game's
// frames wait for it nor it for them. The thread touches only what it is given: the input's own
// copies and the shared ground, never the host.
#pragma once

#include "Route.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace ExpPlan {

class PlanWorker {
public:
    PlanWorker() = default;
    PlanWorker(const PlanWorker&) = delete;
    PlanWorker& operator=(const PlanWorker&) = delete;
    ~PlanWorker() { Stop(); }

    // Searches for this input now; a search under way is dropped.
    void Start(RouteInput in) {
        std::lock_guard<std::mutex> lock(m_lock);
        m_next = std::move(in);
        m_done.reset();
        m_drop = true;
        m_busy = true;
        if (!m_thread.joinable()) {
            m_quit = false;
            m_thread = std::thread([this] { Work(); });
        }
        m_wake.notify_all();
    }

    // Drops the search and its result.
    void Drop() {
        std::lock_guard<std::mutex> lock(m_lock);
        m_next.reset();
        m_done.reset();
        m_drop = true;
        m_busy = false;
    }

    // Before the plugin goes: the thread must not outlive its code.
    void Stop() {
        {
            std::lock_guard<std::mutex> lock(m_lock);
            m_next.reset();
            m_done.reset();
            m_drop = m_quit = true;
            m_busy = false;
        }
        m_wake.notify_all();
        if (m_thread.joinable()) m_thread.join();
    }

    bool Busy() const {
        std::lock_guard<std::mutex> lock(m_lock);
        return m_busy;
    }

    // The chain found for the last input, once. `wait`: until it is there (tests).
    bool Take(Route& out, bool wait = false) {
        std::unique_lock<std::mutex> lock(m_lock);
        if (wait) m_ready.wait(lock, [this] { return !m_busy || m_done; });
        if (!m_done) return false;
        out = std::move(*m_done);
        m_done.reset();
        m_busy = false;
        return true;
    }

private:
    static double Clock() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

    void Work() {
        for (;;) {
            RouteInput in;
            {
                std::unique_lock<std::mutex> lock(m_lock);
                m_wake.wait(lock, [this] { return m_quit || m_next; });
                if (m_quit) return;
                in = std::move(*m_next);
                m_next.reset();
                m_drop = false;
            }
            RoutePlanner planner(in);
            planner.Begin();
            bool whole = false;
            while (!m_drop && !(whole = planner.Run(&Clock, 0.003))) {}
            if (!whole) continue;
            Route route = planner.Result();
            std::lock_guard<std::mutex> lock(m_lock);
            if (m_drop) continue;   // another input came meanwhile
            m_done = std::move(route);
            m_ready.notify_all();
        }
    }

    mutable std::mutex m_lock;
    std::condition_variable m_wake, m_ready;
    std::optional<RouteInput> m_next;
    std::optional<Route> m_done;
    std::atomic<bool> m_drop{ false };
    bool m_quit = false, m_busy = false;
    std::thread m_thread;
};

} // namespace ExpPlan
