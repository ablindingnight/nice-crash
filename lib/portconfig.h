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
bool UnderWine();
// A console-like setup where the game has the screen to itself (Batocera): a portable install, or started with --play
// (the launcher passes that on to its games). For behaviour that would be wrong on a desktop.
bool Kiosk();
std::string Dir();                 // %LOCALAPPDATA%\<PROJECT_DIRNAME>, or the portable one; created on demand
std::string DumpIniPath();         // Dir() + "\dump.ini"
std::string SetIndexPath();        // Dir() + "\sets.tsv"

typedef std::map<std::string, std::string> Values;
bool Read(const std::string& path, Values& out);
bool Write(const std::string& path, const Values& v, const char* header);

}  // namespace portcfg
