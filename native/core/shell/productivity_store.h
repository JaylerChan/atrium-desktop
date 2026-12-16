// SQLite-backed Todo list, multi-task countdown/stopwatch timers, and daily Markdown notes.
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

struct sqlite3;

namespace atrium {

struct TodoItem {
    int64_t id = 0;
    std::wstring title;
    bool done = false;
    int priority = 0; // 0 = normal, 1 = medium, 2 = high
    int64_t createdAt = 0;
};

struct TimerTask {
    int64_t id = 0;
    std::wstring label;
    bool countdown = true;
    int totalSec = 1500;
    int currentSec = 1500; // remaining seconds if countdown, elapsed seconds if stopwatch
    bool running = false;
};

class ProductivityStore {
public:
    ProductivityStore();
    ~ProductivityStore();
    ProductivityStore(const ProductivityStore&) = delete;
    ProductivityStore& operator=(const ProductivityStore&) = delete;

    std::function<void()> onChanged;

    void Shutdown();

    // Todos
    std::vector<TodoItem> ListTodos() const;
    int OpenTodoCount() const;
    bool AddTodo(const std::wstring& title, int priority = 0);
    bool ToggleTodo(int64_t id);
    bool CyclePriority(int64_t id);
    bool DeleteTodo(int64_t id);
    bool ClearDoneTodos();

    // Daily Markdown notes (<DataDir>\notes\YYYY-MM-DD.md)
    static std::wstring TodayDateStr();
    static std::wstring ShiftDateStr(const std::wstring& dateStr, int deltaDays);
    static std::wstring DailyNotePath(const std::wstring& dateStr);
    std::wstring LoadDailyNote(const std::wstring& dateStr) const;
    bool SaveDailyNote(const std::wstring& dateStr, const std::wstring& content);

    // Multi-task timers
    std::vector<TimerTask> ListTimers() const;
    bool AddTimer(const std::wstring& label, int minutes, bool countdown);
    bool ToggleTimer(int64_t id);
    bool ResetTimer(int64_t id);
    bool DeleteTimer(int64_t id);
    bool HasRunningTimer() const;
    std::wstring ActiveTimerSummary() const;
    void TickOneSecond(std::vector<std::wstring>& finishedLabelsOut);

private:
    bool EnsureOpenLocked();
    void CloseLocked();
    void LoadTimersLocked();
    void PersistTimerLocked(const TimerTask& t);

    mutable std::mutex mutex_;
    sqlite3* db_ = nullptr;
    std::vector<TimerTask> timers_;
};

} // namespace atrium
