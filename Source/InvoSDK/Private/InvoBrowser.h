#pragma once

#include "CoreMinimal.h"

namespace InvoBrowser
{
    /**
     * Opens a page in the player's own browser. The only place in the plugin that does: Unreal
     * writes the whole address to the log when it opens one, and the address of a checkout or an
     * approval carries a session or a code. Its log is silent for the length of the call.
     *
     * On iOS Unreal logs the address once more, later, when the page could not be opened.
     *
     * @return false when the system said at once that it could not open the page.
     */
    bool Open(const FString& Url);
}
