#include "InvoBrowser.h"
#include "CoreGlobals.h"
#include "HAL/PlatformProcess.h"
#include "Logging/LogScopedVerbosityOverride.h"

// Without this name the log would not be silenced, and nobody would notice.
#if (PLATFORM_WINDOWS || PLATFORM_IOS) && !defined(PLATFORM_GLOBAL_LOG_CATEGORY)
#error "Unreal names its platform log in another way now. InvoBrowser::Open must silence that one."
#endif

bool InvoBrowser::Open(const FString& Url)
{
    // The system's own text is not passed on either: it can repeat the address.
    FString Error;
    {
#ifdef PLATFORM_GLOBAL_LOG_CATEGORY
        // Puts back what was set before when it leaves this block.
        LOG_SCOPE_VERBOSITY_OVERRIDE(PLATFORM_GLOBAL_LOG_CATEGORY, ELogVerbosity::NoLogging);
#endif
        FPlatformProcess::LaunchURL(*Url, nullptr, &Error);
    }
    return Error.IsEmpty();
}
