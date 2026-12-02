// The QNX theme's CD Player: which program it controls.
#ifndef SHELL_SHELL_MEDIA_H
#define SHELL_SHELL_MEDIA_H

#include <Autolock.h>
#include <Roster.h>
#include <string>
#include "shell_types.h"
#include "shell_apps.h"

// The QNX theme's CD Player: which program it controls.
static const char* const kSuperMusicSignature = "application/x-vnd.HaikuSuperMusicThingy";
static const char* const kMediaPlayerSignature = "application/x-vnd.Haiku-MediaPlayer";

// The chosen one while it is installed, else SuperMusicThingy, else MediaPlayer.
static std::string QnxMediaApp() {
    std::string chosen;
    {
        BAutolock lock(gDockedLock);
        chosen = gQnxMediaApp;
    }
    entry_ref ref;
    if (!chosen.empty() && be_roster->FindApp(chosen.c_str(), &ref) == B_OK) return chosen;
    return be_roster->FindApp(kSuperMusicSignature, &ref) == B_OK ? kSuperMusicSignature : kMediaPlayerSignature;
}

#endif
