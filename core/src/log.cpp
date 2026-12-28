#include "log.h"

#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace pf {

namespace {

std::mutex g_mutex;
pf_log_callback g_callback = nullptr;
void *g_user = nullptr;

} // namespace

void set_log_callback(pf_log_callback callback, void *user)
{
    const std::lock_guard<std::mutex> lock(g_mutex);
    g_callback = callback;
    g_user = user;
}

void log(pf_log_level level, const char *format, ...)
{
    char message[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);

    // 持锁调用回调：保证 set_log_callback 返回后旧回调不会再被调到。
    const std::lock_guard<std::mutex> lock(g_mutex);
    if (g_callback != nullptr) {
        g_callback(level, message, g_user);
        return;
    }
    const char *prefix = level == PF_LOG_ERROR ? "error" : level == PF_LOG_WARNING ? "warning" : "info";
    std::fprintf(stderr, "[playfast %s] %s\n", prefix, message);
}

} // namespace pf
