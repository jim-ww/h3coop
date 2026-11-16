#pragma once

// Logs access violations with the faulting call stack, each faulting address
// once, so crashes can be located from the log alone.
namespace CrashLog {
    void Install();
    void Uninstall();
}
