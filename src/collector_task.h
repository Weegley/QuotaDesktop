#pragma once
#include <string>
#include <string_view>

namespace quota {
enum class TaskMode { Install, Disable, Enable, Remove, Update };
enum class TaskStatus { Missing, Enabled, Disabled, Incomplete };
// Removing or disabling a task must remain possible after logging is turned off.
constexpr bool allowCollectorAction(TaskMode mode, TaskStatus state, bool active, bool changed) {
    switch (mode) {
    case TaskMode::Install:
        return active && state == TaskStatus::Missing;
    case TaskMode::Enable:
        return active && state == TaskStatus::Disabled;
    case TaskMode::Update:
        return active && changed && (state == TaskStatus::Enabled || state == TaskStatus::Disabled);
    case TaskMode::Disable:
        return state == TaskStatus::Enabled;
    case TaskMode::Remove:
        return state != TaskStatus::Missing;
    }
    return false;
}
unsigned long checkCollectorDefinition();
unsigned long collectorTaskStatus(TaskStatus& status, bool* update = nullptr);
unsigned long changeCollectorTask(TaskMode action, void* owner);
int manageCollectorTask(std::wstring_view action, std::wstring_view expectedSid);
unsigned long runCollectorTask(const std::wstring& argument);
std::wstring collectorPath();
bool sameCollectorUser(void* process);
} // namespace quota
