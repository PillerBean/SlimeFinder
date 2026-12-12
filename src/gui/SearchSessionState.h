#pragma once

#include <algorithm>
#include <string>
#include <utility>

namespace slime {

// Unified session state for the QML UI.  This is deliberately a small, pure
// state machine: it owns only the *state*, not the search engine.  MainWindow
// and QmlUiBridge feed it events, and QML renders one immutable snapshot.
enum class SearchSessionPhase {
    Idle,
    Preparing,
    Running,
    Cancelling,
    Completed,
    Empty,
    Failed,
};

enum class SearchSessionBackend {
    CPU,
    GPU,
};

struct SearchSessionSnapshot {
    SearchSessionPhase phase = SearchSessionPhase::Idle;
    SearchSessionBackend backend = SearchSessionBackend::CPU;
    bool determinate = false;
    double progress = 0.0;
    std::string error;
};

inline const char* searchSessionPhaseKey(SearchSessionPhase phase)
{
    switch (phase) {
    case SearchSessionPhase::Idle: return "idle";
    case SearchSessionPhase::Preparing: return "preparing";
    case SearchSessionPhase::Running: return "running";
    case SearchSessionPhase::Cancelling: return "cancelling";
    case SearchSessionPhase::Completed: return "completed";
    case SearchSessionPhase::Empty: return "empty";
    case SearchSessionPhase::Failed: return "failed";
    }
    return "idle";
}

inline const char* searchSessionBackendKey(SearchSessionBackend backend)
{
    return backend == SearchSessionBackend::GPU ? "gpu" : "cpu";
}

class SearchSessionState {
public:
    void begin(SearchSessionBackend backend, bool determinate)
    {
        m_snapshot = {};
        m_snapshot.phase = SearchSessionPhase::Running;
        m_snapshot.backend = backend;
        m_snapshot.determinate = determinate;
    }

    void setBackend(SearchSessionBackend backend)
    {
        m_snapshot.backend = backend;
    }

    void setDeterminate(bool determinate)
    {
        m_snapshot.determinate = determinate;
        if (!determinate) m_snapshot.progress = 0.0;
    }

    void setProgress(double progress)
    {
        m_snapshot.progress = std::clamp(progress, 0.0, 1.0);
    }

    void requestCancel()
    {
        if (m_snapshot.phase == SearchSessionPhase::Running ||
            m_snapshot.phase == SearchSessionPhase::Preparing) {
            m_snapshot.phase = SearchSessionPhase::Cancelling;
        }
    }

    // Cancellation is a user outcome, not an empty result: a cancelled run
    // must return to Idle and must never surface the red Empty state.
    void finishCancelled()
    {
        reset();
    }

    void finish(bool ok, bool empty, std::string error = {})
    {
        m_snapshot.error = std::move(error);
        if (!ok) {
            m_snapshot.phase = SearchSessionPhase::Failed;
            m_snapshot.determinate = false;
            m_snapshot.progress = 0.0;
            return;
        }
        m_snapshot.phase = empty ? SearchSessionPhase::Empty : SearchSessionPhase::Completed;
        m_snapshot.determinate = false;
        m_snapshot.progress = 1.0;
    }

    void reset()
    {
        m_snapshot = {};
    }

    const SearchSessionSnapshot& snapshot() const { return m_snapshot; }
    SearchSessionPhase phase() const { return m_snapshot.phase; }
    SearchSessionBackend backend() const { return m_snapshot.backend; }
    bool determinate() const { return m_snapshot.determinate; }
    double progress() const { return m_snapshot.progress; }
    const std::string& error() const { return m_snapshot.error; }

    bool active() const
    {
        return m_snapshot.phase == SearchSessionPhase::Preparing ||
               m_snapshot.phase == SearchSessionPhase::Running ||
               m_snapshot.phase == SearchSessionPhase::Cancelling;
    }

private:
    SearchSessionSnapshot m_snapshot;
};

} // namespace slime
