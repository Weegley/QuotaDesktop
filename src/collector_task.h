#pragma once
#include <string>
#include <string_view>

namespace quota {
enum class TaskMode { Install, Disable, Enable, Remove, Update };
enum class TaskStatus { Missing, Enabled, Disabled, Incomplete };
unsigned long checkCollectorDefinition();
unsigned long collectorTaskStatus(TaskStatus& status, bool* update = nullptr);
unsigned long changeCollectorTask(TaskMode action, void* owner);
int manageCollectorTask(std::wstring_view action, std::wstring_view expectedSid);
unsigned long runCollectorTask(const std::wstring& argument);
std::wstring collectorPath();
bool sameCollectorUser(void* process);
} // namespace quota
