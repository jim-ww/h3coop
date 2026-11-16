#pragma once

#include <Logging.h>

// Logs are buffered; flush so each line survives a crash right after.
inline void Flush() {
    const auto s_Loggers = GetLoggers();

    for (size_t i = 0; i < s_Loggers.Count; ++i) {
        s_Loggers.Loggers[i]->flush();
    }
}

template <typename... Args>
void Log(spdlog::format_string_t<Args...> p_Format, const Args&... p_Args) {
    Logger::Info(p_Format, p_Args...);
    Flush();
}
