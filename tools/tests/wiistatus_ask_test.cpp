// wiistatus_ask_test: the launcher's status request (host/src/launcher/wiistatus.cpp, Ask) against a pretend remote.
// The write and the read are replaced by pretend ones, so no radio is used: this checks which ways Ask tries, and
// when, not Windows. Build (both widths):
//   zig c++ -target x86_64-windows-gnu -std=c++17 -I lib -I host/src/launcher tools/tests/wiistatus_ask_test.cpp -o t.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "wiihid.h"

// The pretend remote: which ways take a write, how long a SET takes, and which status requests it answers.
namespace pretend {
int okWays = 1 << wiihid::SET;  // the ways a write succeeds by
DWORD setMs = 3;                // how long HidD_SetOutputReport takes
int answerFrom = 0;             // status requests before this one get no reply (numbered from 0)
int requests = 0, sets = 0;
bool pendingReply = false;
}  // namespace pretend

namespace wiihid {
bool PretendWriteWay(HANDLE, HANDLE, const wiiproto::Report&, USHORT, int way, bool, DWORD* err, DWORD) {
    *err = 0;
    if (way == SET) {
        pretend::sets++;
        Sleep(pretend::setMs);
    }
    if (!(pretend::okWays & (1 << way))) {
        *err = ERROR_TIMEOUT;
        return false;
    }
    pretend::pendingReply = pretend::requests++ >= pretend::answerFrom;
    return true;
}
}  // namespace wiihid

static BOOL WINAPI PretendReadFile(HANDLE, LPVOID buf, DWORD cap, LPDWORD got, LPOVERLAPPED) {
    if (!pretend::pendingReply) {  // nothing to read: as a read that the wait gives up on
        Sleep(50);
        SetLastError(ERROR_TIMEOUT);
        return FALSE;
    }
    pretend::pendingReply = false;
    uint8_t* b = (uint8_t*)buf;
    memset(b, 0, cap);
    b[0] = wiiproto::IN_STATUS;
    b[6] = 200;
    *got = cap < 7 ? cap : 7;
    return TRUE;
}

#define WriteWay PretendWriteWay
#define ReadFile PretendReadFile
#include "../../host/src/launcher/wiistatus.cpp"
#undef ReadFile
#undef WriteWay

static int g_bad = 0, g_ok = 0;
static void Check(bool c, const char* what, const std::string& detail = "") {
    (c ? g_ok : g_bad)++;
    printf("%s %s%s%s\n", c ? "ok " : "BAD", what, detail.empty() ? "" : ": ", detail.c_str());
}

// Two looks at a new path; true when the second answered.
static bool TwoLooks(const wchar_t* path, bool plus, int okWays, DWORD setMs, int answerFrom, int* setsOut) {
    pretend::okWays = okWays, pretend::setMs = setMs, pretend::answerFrom = answerFrom;
    pretend::requests = pretend::sets = 0;
    WiiRemoteSeen r1{}, r2{};
    Ask(path, nullptr, 22, 22, plus, &r1);
    Ask(path, nullptr, 22, 22, plus, &r2);
    *setsOut = pretend::sets;
    return r2.answers;
}

int main() {
    const int setOnly = 1 << wiihid::SET;
    int sets = 0;
    // A SET-only remote whose first reply is lost, with a SET that came back fast: the second look tries SET again.
    bool a = TwoLooks(L"\\\\?\\hid#{00001124-0000-1000-8000-00805f9b34fb}_vid&0002057e_pid&0306#fast", false, setOnly, 3, 1, &sets);
    Check(a && sets == 2, "a fast SET with its reply lost: tried again on the next look, and answers", "sets " + std::to_string(sets));
    a = TwoLooks(L"\\\\?\\hid#{00001124-0000-1000-8000-00805f9b34fb}_vid&0002057e_pid&0306#near", false, setOnly, 900, 1, &sets);
    Check(a && sets == 2, "a 0.9 s SET with its reply lost: tried again", "sets " + std::to_string(sets));
    // A slow one keeps the path from SET: it has no time limit.
    a = TwoLooks(L"\\\\?\\hid#{00001124-0000-1000-8000-00805f9b34fb}_vid&0002057e_pid&0306#slow", false, setOnly, 1100, 1, &sets);
    Check(!a && sets == 1, "a 1.1 s SET: tried once only", "sets " + std::to_string(sets));
    // Never SET where it is not allowed (a 0330, or a USB slot).
    a = TwoLooks(L"\\\\?\\hid#vid_057e&pid_0330#plus", true, setOnly, 3, 0, &sets);
    Check(!a && sets == 0, "a path that may not use SET never does", "sets " + std::to_string(sets));
    // A remote that answered by SET keeps using it.
    a = TwoLooks(L"\\\\?\\hid#{00001124-0000-1000-8000-00805f9b34fb}_vid&0002057e_pid&0306#good", false, setOnly, 3, 0, &sets);
    Check(a && sets == 2, "a remote that answered by SET is asked by SET again", "sets " + std::to_string(sets));
    // An ordinary remote never needs SET.
    a = TwoLooks(L"\\\\?\\hid#{00001124-0000-1000-8000-00805f9b34fb}_vid&0002057e_pid&0306#exact", false, 1 << wiihid::EXACT, 3, 0, &sets);
    Check(a && sets == 0, "a remote that answers a plain write is never sent SET", "sets " + std::to_string(sets));
    printf("wiistatus_ask_test: %d ok, %d bad\n", g_ok, g_bad);
    return g_bad ? 1 : 0;
}
