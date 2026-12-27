#include "InvoBrowser.h"
#include "CoreGlobals.h"
#include "HAL/PlatformProcess.h"
#include "Logging/LogScopedVerbosityOverride.h"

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
