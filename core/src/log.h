// core 内部的日志出口。
#pragma once

#include "playfast/core.h"

namespace pf {

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
void log(pf_log_level level, const char *format, ...);

void set_log_callback(pf_log_callback callback, void *user);

} // namespace pf
