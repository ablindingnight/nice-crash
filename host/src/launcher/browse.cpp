// The launcher's file and folder chooser (browse.h). Everything works with a D-pad and two buttons.
#include "browse.h"
#include "browsepath.h"
#include "tasks.h"
#include "ui.h"

#include <algorithm>
#include <vector>

using namespace ui;

namespace browse {
namespace {

enum Kind { UP, DRIVE, PLACE, FOLDER, DISC_FOLDER, IMAGE };
struct Entry {
    Kind kind;
    std::wstring name, path;  // UP and DRIVE with an empty path: the list of drives
};

const int ROWS = 9;  // rows on screen

struct State {
    bool folderOnly = false;
    std::wstring title, dir;
    std::vector<Entry> entries;
    int top = 0, want = 0;  // first row shown; the row to focus once listed
    float touchRows = 0;    // a finger's drag not yet a whole row
    bool reload = false;
    std::wstring next, from;  // the folder to list next; the one just left (focused on the way up)
} s;

std::string Utf8(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string out(n ? n - 1 : 0, 0);
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &out[0], n, nullptr, nullptr);
    return out;
}

bool IsDirW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring Join(const std::wstring& d, const std::wstring& name) {
    return d.back() == L'\\' ? d + name : d + L'\\' + name;
}

void List(const std::wstring& dir) {
    s.dir = dir;
    s.entries.clear();
    s.top = 0;
    if (dir.empty()) {
        for (const wchar_t* p : {L"Z:\\userdata\\roms\\wii", L"Z:\\userdata\\roms"})
            if (IsDirW(p)) s.entries.push_back({PLACE, p, p});
        wchar_t drives[512];
        DWORD n = GetLogicalDriveStringsW(511, drives);
        for (const wchar_t* d = drives; n && n < 511 && *d; d += wcslen(d) + 1) s.entries.push_back({DRIVE, d, d});
    } else {
        s.entries.push_back({UP, L"Up one folder", ParentDir(dir)});
        std::vector<Entry> folders, files;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(Join(dir, L"*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.cFileName[0] == L'.' || fd.cFileName[0] == L'$') continue;
                std::wstring path = Join(dir, fd.cFileName);
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    bool disc = !s.folderOnly && tasks::LooksLikeDump(Utf8(path));
                    folders.push_back({disc ? DISC_FOLDER : FOLDER, fd.cFileName, path});
                } else if (!s.folderOnly && tasks::IsDiscImage(Utf8(path))) {
                    files.push_back({IMAGE, fd.cFileName, path});
                }
            } while (FindNextFileW(h, &fd) && folders.size() + files.size() < 2000);
            FindClose(h);
        }
        auto byName = [](const Entry& a, const Entry& b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; };
        std::sort(folders.begin(), folders.end(), byName);
        std::sort(files.begin(), files.end(), byName);
        s.entries.insert(s.entries.end(), files.begin(), files.end());  // what can be picked comes first
        s.entries.insert(s.entries.end(), folders.begin(), folders.end());
    }
    // Focus the folder just left, else the first thing after "Up one folder".
    s.want = dir.empty() || s.entries.size() < 2 ? 0 : 1;
    for (size_t i = 0; i < s.entries.size(); i++)
        if (!s.from.empty() && !_wcsicmp(s.entries[i].path.c_str(), s.from.c_str()) && s.entries[i].kind != UP)
            s.want = (int)i;
    s.from.clear();
}

void GoTo(const std::wstring& dir, const std::wstring& from) {
    s.next = dir;
    s.from = from;
    s.reload = true;
}

}  // namespace

void Open(bool folderOnly, const std::wstring& title, const std::wstring& start) {
    s = State();
    s.folderOnly = folderOnly;
    s.title = title;
    List(NearestDir(start, IsDirW));
}

int DefaultIndex() { return s.want; }

Result Draw() {
    Result r;
    if (s.reload) {
        s.reload = false;
        List(s.next);
        g.focus = s.want;
    }
    const float x = 96, w = 1088, rowH = 40, top = 196;
    Eyebrow(s.folderOnly ? L"CHOOSE A FOLDER" : L"CHOOSE YOUR DISC", x, 78);
    Text(s.title, F_DISPLAY, 34, x, 100, col::fg);
    std::wstring where = s.dir.empty() ? L"This computer's drives" : s.dir;
    Text(Ellipsize(where, F_MONO, 14, w), F_MONO, 14, x, 160, col::dim);

    int n = (int)s.entries.size();
    // The list follows the focus; the wheel scrolls it too.
    if (g.focusVisible && g.focus < n) {
        if (g.focus < s.top) s.top = g.focus;
        if (g.focus >= s.top + ROWS) s.top = g.focus - ROWS + 1;
    }
    s.top -= (int)g.in.wheel * 3;
    // A finger dragged up or down the list moves it a row per row height it travels.
    s.touchRows += TouchScroll(x, top - 8, w, ROWS * rowH + 16) / rowH;
    const int rows = (int)s.touchRows;
    s.top += rows;
    s.touchRows -= rows;
    if (!g.in.down) s.touchRows = 0;
    s.top = std::max(0, std::min(s.top, n - ROWS));
    int page = g.in.left || g.in.prevTab ? -ROWS : g.in.right || g.in.nextTab ? ROWS : 0;
    if (page && n && g.focus < n) g.focus = std::max(0, std::min(n - 1, g.focus + page));

    FillRound(x, top - 8, w, ROWS * rowH + 16, 8, Alpha(col::panel, 0.92f));
    for (int i = 0; i < n; i++) {
        const Entry& e = s.entries[i];
        bool shown = i >= s.top && i < s.top + ROWS;
        float y = shown ? top + (i - s.top) * rowH : -1000;
        int fi = TakeFocus(x + 8, y, w - 24, rowH - 4);
        if (!g.consumed && ((shown && Clicked(x + 8, y, w - 24, rowH - 4)) || (Focused(fi) && g.in.accept))) {
            g.consumed = true;
            if (e.kind == IMAGE || e.kind == DISC_FOLDER) {
                r.what = Result::PICKED;
                r.path = Utf8(e.path);
            } else {
                GoTo(e.path, e.kind == UP ? s.dir : L"");
                r.what = Result::CHANGED;
            }
        }
        if (!shown) continue;
        bool sel = Focused(fi);
        if (sel) FillRound(x + 8, y, w - 24, rowH - 4, 5, col::panelHi);
        if (sel && g.focusVisible) StrokeRound(x + 8, y, w - 24, rowH - 4, 5, col::tilt, 2);
        bool pick = e.kind == IMAGE || e.kind == DISC_FOLDER;
        Icon(e.kind == IMAGE ? "disc" : "folder", x + 24, y + 9, 18, pick ? col::goldTxt : col::tilt, 1.7f);
        std::wstring name = e.name;
        Text(Ellipsize(name, F_BODY_SEMI, 17, w - 240), F_BODY_SEMI, 17, x + 56, y + 8,
             e.kind == UP ? col::dim : col::fg);
        const wchar_t* tag = e.kind == IMAGE ? L"DISC IMAGE" : e.kind == DISC_FOLDER ? L"DISC FOLDER" : nullptr;
        if (tag) Text(tag, F_DISPLAY_CAPS, 13, x + w - 40, y + 10, col::gold, RIGHT, 0.16f);
    }
    if (n > ROWS) {
        float h = ROWS * rowH, th = std::max(24.f, h * ROWS / n);
        FillRound(x + w - 12, top + (h - th) * s.top / (n - ROWS), 4, th, 2, col::faint);
    }
    if (n <= (s.dir.empty() ? 0 : 1))
        Text(s.folderOnly ? L"No folders in here." : L"No disc images or folders in here.", F_BODY, 15, x + 56,
             top + 2 * rowH, col::dim);

    float by = 600, bw = 0, bx = x;
    if (s.folderOnly && !s.dir.empty()) {
        if (Button2(L"Use this folder", bx, by, &bw)) {
            r.what = Result::PICKED;
            r.path = Utf8(s.dir);
        }
        bx += bw + 16;
    }
    if (Button2(L"Cancel", bx, by, &bw)) r.what = Result::CANCELLED;
    Text(L"A open  \u00B7  B up a folder  \u00B7  LB / RB page  \u00B7  START cancel", F_BODY_SEMI, 13, x + w, by + 12,
         col::dim, RIGHT);

    if (!g.consumed && (g.in.back || g.in.rclick)) {
        g.consumed = true;
        if (s.dir.empty()) r.what = Result::CANCELLED;
        else {
            GoTo(ParentDir(s.dir), s.dir);
            r.what = Result::CHANGED;
        }
    }
    if (!g.consumed && (g.in.start || g.in.settings)) {
        g.consumed = true;
        r.what = Result::CANCELLED;
    }
    return r;
}

}  // namespace browse
