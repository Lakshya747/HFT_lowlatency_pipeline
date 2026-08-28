#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

#include <thread>

namespace Pipeline {

// Pin an existing std::thread to a specific logical CPU core.
inline bool pin_thread_to_core(std::thread& th, int core_id) {
#ifdef _WIN32
    HANDLE handle = reinterpret_cast<HANDLE>(th.native_handle());
    DWORD_PTR mask = static_cast<DWORD_PTR>(1) << core_id;
    DWORD_PTR result = SetThreadAffinityMask(handle, mask);
    return result != 0;
#else
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(core_id, &cpuset);
    int rc = pthread_setaffinity_np(th.native_handle(), sizeof(cpu_set_t), &cpuset);
    return rc == 0;
#endif
}

// Pin the current calling thread to a specific logical CPU core.
inline bool pin_current_thread_to_core(int core_id) {
#ifdef _WIN32
    HANDLE handle = GetCurrentThread();
    DWORD_PTR mask = static_cast<DWORD_PTR>(1) << core_id;
    DWORD_PTR result = SetThreadAffinityMask(handle, mask);
    return result != 0;
#else
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(core_id, &cpuset);
    int rc = pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset);
    return rc == 0;
#endif
}

} // namespace Pipeline
