// PORT-ONLY: carries a save from Nice Crash 0.6.3 or earlier over to the Wii's track table order, once.
//
// The game saves its "last Versus course" as an index into the track table, after the table is sorted (eve.cpp
// SortEves). Nice Crash 0.6.3 and earlier sorted it with the host's qsort; from 0.6.4 the game's sorts are the Wii
// library's (sdk/mslsort.cpp), which leaves tied entries in another order (the career sort keys are all equal, so
// every track ties). An index saved by the older build would then open Versus on the neighbouring course. A save that
// came from a Wii already holds the Wii's order and must be left alone.
//
// How it works (patches/versus-order.patch.txt puts the calls in the game):
//   - SortEves tells us the table before it is sorted (port_eve_order_begin): we sort a copy with the host's qsort
//     and note which entry sat at each place, that is the old order; and after the game's own sort
//     (port_eve_order_end), where each entry went. The two give old index -> new index, by the entry itself (the
//     table's own "index" field, its position before sorting), not by its key, since the keys tie.
//   - Where the game reads the saved course (port_versus_order) the index is changed, if this PC ran an older Nice
//     Crash, and the game saves the new one with the next save. The save gets an option "port_mp_order" = 1 with it.
//     Only when a save holding that stamp is written (port_versus_order_saving) does game.versus_order = wii go into
//     settings.ini, so the carry-over is not lost if the game ends before a save, and a Wii save copied in afterwards
//     keeps its meaning.
//
// "An older Nice Crash ran here" is decided at the start, before this run adds to the evidence: the renderer name its
// last start left in settings.ini (0.6.2 and later), or the launcher's list of finished runs (logs\runs.tsv, every
// release), or an earlier run's log (logs\nicecrash_log.txt.1). A PC with none of them is a fresh install: the key
// is written at once and nothing is ever converted (a Wii save copied there keeps its meaning).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <windows.h>
#include "portconfig.h"
#include "settings.h"

namespace {
enum Mode { kUnset, kConvert, kDone };
Mode g_mode = kUnset;
std::vector<int> g_oldAt;      // the entry (its "index" field) the host's qsort put at each place
std::vector<int> g_oldToNew;   // old place -> where that entry is now; empty when the last table was not noted
bool g_haveMap = false;

bool FileExists(const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool EvidenceOfOlderRun() {
    if (!settings::Get("graphics.detected_gpu").empty()) return true;
    const std::string logs = portcfg::Dir() + "\\logs\\";
    return FileExists(logs + "runs.tsv") || FileExists(logs + "nicecrash_log.txt.1");
}

int IndexAt(const char* table, int pos, int size) { return *(const int*)(table + (size_t)pos * size); }  // Track::index, offset 0
}  // namespace

// Before the game sorts its track table: the order the host's qsort gives it, with the game's own compare.
void port_eve_order_begin(void* table, int n, int size, int (*cmp)(const void*, const void*)) {
    g_haveMap = false;
    if (n < 2 || n > 4096 || size < 4) return;
    std::vector<char> copy((const char*)table, (const char*)table + (size_t)n * size);
    qsort(copy.data(), (size_t)n, (size_t)size, cmp);  // sdk units keep the host's qsort (shim/include/port_prefix.h)
    g_oldAt.assign(n, 0);
    for (int p = 0; p < n; p++) g_oldAt[p] = IndexAt(copy.data(), p, size);
}

// After the game's sort, before it renumbers the table.
void port_eve_order_end(void* table, int n, int size) {
    if ((int)g_oldAt.size() != n || n < 2) return;
    std::vector<int> newPos(n, -1);
    for (int p = 0; p < n; p++) {
        const int id = IndexAt((const char*)table, p, size);
        if (id < 0 || id >= n || newPos[id] >= 0) return;  // not a permutation of 0..n-1: no map
        newPos[id] = p;
    }
    g_oldToNew.assign(n, 0);
    for (int p = 0; p < n; p++) {
        const int id = g_oldAt[p];
        if (id < 0 || id >= n) return;
        g_oldToNew[p] = newPos[id];
    }
    g_haveMap = true;
    std::string m;
    for (int p = 0; p < n; p++) m += std::to_string(p) + ">" + std::to_string(g_oldToNew[p]) + (p + 1 < n ? " " : "");
    fprintf(stderr, "[versus-order] track table of %d: old place > new place: %s\n", n, m.c_str());
}

// Once at start (runtime/port_main.cpp), before the game runs.
void port_versus_order_init() {
    const std::string v = settings::Get("game.versus_order");
    if (v == "wii") {
        g_mode = kDone;
    } else if (EvidenceOfOlderRun()) {
        g_mode = kConvert;
        fprintf(stderr, "[versus-order] an older Nice Crash ran here: a saved Versus course is carried over once\n");
    } else {
        g_mode = kDone;
        Settings_Set("game.versus_order", "wii");  // fresh install: the Wii's order from the first start
        fprintf(stderr, "[versus-order] fresh install: the track table is in the Wii's order, nothing to carry over\n");
    }
}

// Where the game has just read the saved Versus course into *track (-1 when there is none). `marked`: the save says
// its course is already in the Wii's order. Returns bit 1: *track was changed (save it), bit 2: stamp the save.
// The carry-over stays "to do" until a save that holds the stamp is written (port_versus_order_saving): if the game
// ends first, or the save is loaded again, the old save is converted again, the same way.
int port_versus_order(int* track, int marked) {
    if (g_mode == kUnset) port_versus_order_init();
    if (marked) {
        if (g_mode == kConvert) {  // a stamped save on a PC with no record yet (settings.ini was deleted or reset)
            Settings_Set("game.versus_order", "wii");
            g_mode = kDone;
        }
        return 0;
    }
    if (g_mode == kDone) return 2;
    if (!g_haveMap) return 0;  // this table was not noted: try again at the next read
    int r = 2;
    const int t = *track;
    if (t >= 0 && t < (int)g_oldToNew.size()) {
        *track = g_oldToNew[t];
        r |= 1;
    }
    fprintf(stderr, "[versus-order] saved Versus course %d -> %d\n", t, *track);
    return r;
}

// The game is about to write a save (the options chunk's pre-save event); `marked`: its options hold the stamp.
void port_versus_order_saving(int marked) {
    if (marked && g_mode == kConvert) {
        Settings_Set("game.versus_order", "wii");
        g_mode = kDone;
        fprintf(stderr, "[versus-order] the converted Versus course is in the save: game.versus_order = wii\n");
    }
}
