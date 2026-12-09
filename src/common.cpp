#include "common.hpp"

#include <cstdarg>

namespace sb {

double TicksToMs(LONG64 ticks) {
    static const double frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart);
    }();
    return static_cast<double>(ticks) * 1000.0 / frequency;
}

void Log(AnvilLogLevel level, const char* format, ...) {
    char buffer[1024];
    va_list args, again;
    va_start(args, format);
    va_copy(again, args);
    const int length = std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (length >= static_cast<int>(sizeof(buffer))) {
        // A longer line (the modules summary) is written whole, not cut at the buffer's end.
        try {
            std::string longer(static_cast<std::size_t>(length) + 1, '\0');
            std::vsnprintf(longer.data(), longer.size(), format, again);
            va_end(again);
            longer.resize(static_cast<std::size_t>(length));
            anvil::Host{}.log(level, longer.c_str());
            return;
        } catch (...) {
            // No memory: the cut line below.
        }
    }
    va_end(again);
    anvil::Host{}.log(level, buffer);  // nothing before the plugin loads
}

void LogStats(const char* name, const Stats& s) {
    if (s.mode == 0 && s.requests == 0) return;  // module not installed
    Log(ANVIL_LOG_INFO,
        "%s: requests %lld, hits %lld, misses %lld, skips %lld, verifications %lld, mismatches %lld, extra %lld%s%s",
        name, s.requests, s.hits, s.misses, s.skips, s.verifications, s.mismatches, s.duplicateKeys,
        s.cacheDisabled ? ", DISABLED after a mismatch" : "", s.readyDisabled ? ", stopped at ready" : "");
}

}  // namespace sb
