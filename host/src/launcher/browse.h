// The launcher's own file and folder chooser, drawn like its other screens. Used under Wine instead of Windows' file
// window, which takes no controller and on Batocera came up as a black screen that only a reboot cleared.
#pragma once
#include <string>

namespace browse {

// folderOnly: choosing a folder to keep data in. Otherwise choosing the disc: an image, or an extracted disc folder.
// start: the folder to open first (empty, or not there: the list of drives).
void Open(bool folderOnly, const std::wstring& title, const std::wstring& start);

struct Result {
    enum What { NONE, CHANGED, PICKED, CANCELLED } what = NONE;  // CHANGED: another folder, draw it next frame
    std::string path;                                            // PICKED (UTF-8)
};
Result Draw();       // one frame of the screen, between BeginFrame and EndFrame
int DefaultIndex();  // the widget to focus when a listing has just opened

}  // namespace browse
