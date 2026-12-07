#pragma once
#include <cstdint>
#include <functional>
enum class TaskDomain : uint8_t { Voice, Network, Storage, Audio, Cleanup, NetworkIo, Image, Transfer };
class TaskExecutor {
public:
    static bool Schedule(std::function<void()> callback, TaskDomain domain = TaskDomain::Voice) {
        (void)domain;
        callback();
        return true;
    }
    static bool IsCurrent(TaskDomain) { return true; }
    static void SetRetained(TaskDomain, bool) {}
};
