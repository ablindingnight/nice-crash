// The imported-dump config the importer writes and the host reads:
//   %LOCALAPPDATA%\<PROJECT_DIRNAME>\dump.ini   key=value lines (disc, dol, dol_sha1, verified, ...)
//   %LOCALAPPDATA%\<PROJECT_DIRNAME>\sets.tsv   the RST0 set index
// Only paths, hashes and counts: never game data.
#pragma once
#include <map>
#include <string>

namespace portcfg {

// The install folder when everything is kept beside the game (in <root>\userdata): a portable.txt there, or a
// Batocera <name>.pc folder under Wine. Empty otherwise (the usual Windows install).
const std::string& PortableRoot();
// Where a portable run keeps everything: <root>\userdata, or the folder a game launcher gives (RECOMPLAUNCHER_DATA).
// Empty for the usual Windows install (%LOCALAPPDATA%).
const std::string& UserDataDir();
bool UnderWine();
// "Is this a Batocera run" for the Wine focus workarounds: lib/kiosk.h (kiosk::Active), the one test.
std::string Dir();                 // %LOCALAPPDATA%\<PROJECT_DIRNAME>, or the portable one; created on demand
// A run nobody watches (a launcher mode without a window, which another program may be waiting for): when the portable
// folder can't be made, Dir() then says so on stderr and ends the program with exit code 1 instead of asking. Kiosk
// and hidden runs do the same without this call.
void Unattended();
std::string DumpIniPath();         // Dir() + "\dump.ini"
std::string SetIndexPath();        // Dir() + "\sets.tsv"

typedef std::map<std::string, std::string> Values;
bool Read(const std::string& path, Values& out);
bool Write(const std::string& path, const Values& v, const char* header);

}  // namespace portcfg
