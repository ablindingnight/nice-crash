// Updates, from this project's own GitHub releases.
//
// The check: one HTTPS GET to GitHub's API when the launcher opens (launcher.check_updates, on by default), and at
// "Check now". Nothing about the player is sent: no ids, no settings, no logs. GitHub sees the request like any web visit.
//
// The update: only when the player asks for it. It downloads the release's Windows zip into <install>\update.new, compares
// its SHA-256 with the one GitHub's API gives for that file, unpacks it there, backs up the save, and puts the files that
// differ in place by renaming: the old ones go to <install>\update.old (Windows lets a running program be renamed, not
// overwritten). Then it starts the new launcher, which has to report back; if any step fails, the old files go back.
// Settings, saves, userdata, portable.txt and the unpacked disc are never touched. Not offered (only the notice is) when a
// game launcher looks after updates (RECOMPLAUNCHER=1), under Wine (Batocera), and in a build made from source.
//
// Testing:
//   NICECRASH_UPDATE_FAKE=<tag>      skips the network and pretends GitHub's newest release has that tag.
//   NICECRASH_UPDATE_TEST=<folder>   no network at all: the answer is <folder>\answer.txt (its first line the HTTP status, or
//                                    0 for no connection; the JSON after it) and the download <folder>\asset.zip.
//   NICECRASH_UPDATE_TEST_MS=<ms>    with it: how long each MB of that download takes.
#pragma once
#include <string>

namespace update {

enum State { OFF, CHECKING, UP_TO_DATE, AVAILABLE, FAILED };
enum Why { NONE, NO_INTERNET, RATE_LIMITED, GITHUB_TROUBLE, ODD_ANSWER, SECURE_FAILED };  // why a check FAILED

struct Result {
    State state = OFF;
    Why why = NONE;
    std::wstring tag;  // the newest release's tag ("v0.4-preview"), when known
    std::wstring url;  // its page on GitHub (https only)
    // Its Windows zip, when the answer describes one that can be checked.
    std::string assetUrl, assetSha256;
    long long assetSize = 0;
};

void Allow();       // the real launcher window is open: checks may use the network
void Start();       // starts the background check once; cheap, call it every frame (it waits while the setting is off, and
                    // starts over when the channel changes)
void CheckNow();    // asks again
bool Managed();     // a game launcher looks after updates (RECOMPLAUNCHER=1): no check, no update from here
Result Get();       // the latest state; safe from any thread
bool NewerThanUs(const std::string& tag);  // "v0.4-preview" vs this version, by number
std::wstring OurVersion();                 // "0.4.9", "0.4.9-preview2"
std::wstring Describe(Why why);            // one line for the player

// ---- installing (selfupdate.cpp) ----
enum Phase { IDLE, DOWNLOADING, VERIFYING, UNPACKING, BACKING_UP, SWAPPING, STARTING, HANDED_OVER, STOPPED };
struct Progress {
    Phase phase = IDLE;
    float part = -1;       // 0..1 of the download
    std::wstring tag;      // the version it installs
    unsigned long long since = 0;  // GetTickCount64 at the start
    // "Cancel" takes the place of "Update": the second click of a quick double one must not press it.
    bool CancelReady() const;
    std::wstring text;     // what it is doing; for STOPPED why, "" if the player cancelled it
    bool Busy() const { return phase > IDLE && phase < HANDED_OVER; }
    bool Final() const { return phase >= SWAPPING && phase <= HANDED_OVER; }  // no Cancel any more, and no new work
};
bool CanInstall(const Result& r);   // an update by the launcher itself is possible here
void Install(const Result& r);      // starts it on a worker thread
void CancelInstall();
Progress InstallProgress();
void SetDoneWindow(void* hwnd, unsigned msg);  // posted when the new launcher runs: close this one
void SetBusyCheck(bool (*busy)());  // is something running that closing the launcher would break off? Any thread.
// Around starting anything that lasts (the game, the checklist, a disc, a move): the files aren't swapped in between.
// False: they are being swapped right now, don't start it.
struct Hold {
    Hold();
    ~Hold();
    explicit operator bool() const { return ok; }
    bool ok;
};
bool MayClose();  // before closing the launcher: cancels a download; false while the files are being swapped

// The other side, in the new launcher, started as: NiceCrash.exe --after-update <old launcher's pid>
// "I work": then waits until the old launcher has ended. False: no update is waiting for that (TidyUp started this one).
bool ReportRunning(unsigned long oldPid);
// Every start: puts the old version back if an update was cut off half-way (power cut), and clears what updates left.
// True: this very program was replaced by that, and the right one has been started: end now.
bool TidyUp(bool afterUpdate);

}  // namespace update
