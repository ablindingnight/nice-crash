// "New version available": one HTTPS GET to GitHub's latest-release address when the launcher opens
// (launcher.check_updates, on by default). Nothing about the player is sent: no ids, no settings, no logs. GitHub sees
// the request like any web visit. The launcher only shows a notice and a link to the release page; it downloads and
// installs nothing.
//
// NICECRASH_UPDATE_FAKE=<tag> skips the network and pretends GitHub answered with that tag (tests, screenshots).
#pragma once
#include <string>

namespace update {

enum State { OFF, CHECKING, UP_TO_DATE, AVAILABLE, FAILED };

struct Result {
    State state = OFF;
    std::wstring tag;  // the newest release's tag ("v0.4-preview"), when known
    std::wstring url;  // its page on GitHub (https only)
};

void Allow();       // the real launcher window is open: checks may use the network
void Start();       // starts the background check once; cheap, call it every frame (it waits while the setting is off)
Result Get();       // the latest state; safe from any thread
bool NewerThanUs(const std::string& tag);  // "v0.4-preview" vs NICECRASH_VERSION, by number

}  // namespace update
