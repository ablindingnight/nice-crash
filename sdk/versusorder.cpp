// PORT-ONLY: carries a saved Versus course from Nice Crash 0.6.3 or earlier over to the Wii's track table order.
//
// The game saves its "last Versus course" as an index into the track table, after the table is sorted (eve.cpp
// SortEves). Nice Crash 0.6.3 and earlier sorted it with the host's qsort; from 0.6.4 the game's sorts are the Wii
// library's (sdk/mslsort.cpp), which leaves tied entries in another order (the career sort keys are all equal, so
// every track ties). Without help an index saved by the older build would open Versus on the neighbouring entry.
//
// How it works (patches/versus-order.patch.txt puts the calls in the game):
//   - SortEves tells us the table before it is sorted (port_eve_order_begin): we sort a copy with the host's qsort
//     and note which entry sat at each place, that is the old order; and after the game's own sort
//     (port_eve_order_end), where each entry went. The two give old place -> new place, by the entry itself (the
//     table's own "index" field, its position before sorting), not by its key, since the keys tie.
//   - The save says by itself which order it is in. Of the 13 career tracks seven can be a Versus course (so far
//     as the data was read: the other six are the second track of each country pair): Canada, Fiji, Mexico and Scotland (seen in the menu, with everything unlocked) and presumably
//     China and Finland (their events are in the data; the menu showed them in no test) and the developers' test
//     course Hugh_test. They are the entries at the even places 0, 2 .. 12 of the host's order and, the Wii's order
//     being that one moved down by one (the first entry goes to the end), at the places 1, 3 .. 11 and 12 of the Wii's.
//     So a saved index that is even and not 12 can only have come from the older order and is converted; an odd one is
//     the Wii's (a Wii save, or one already converted) and is left alone. 12 is both: the Wii's Canada, and the old
//     order's Hugh_test, which no test showed the menu offering; it is left alone, so a 0.6.3 save that held it (if it
//     could be picked at all) opens on Canada, as it would without this carry-over. Converting never produces an even
//     index but 12, so doing it twice changes nothing: no settings.ini key and no marker in the save, and a game that
//     ends before it saves simply converts again next time. A new save holds no course (-1) and is never converted.
//   - Only the retail table (13 tracks, the Wii's order being the host's moved down by one) is converted; any other
//     table (a mod's) is left alone.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
std::vector<int> g_oldAt;      // the entry (its "index" field) the host's qsort put at each place
std::vector<int> g_oldToNew;   // old place -> where that entry is now
bool g_haveMap = false;        // g_oldToNew is for the table sorted last (career or challenge set), which is loaded
bool g_retail = false;         // ... and it is the retail shape

int IndexAt(const char* table, int pos, int size) { return *(const int*)(table + (size_t)pos * size); }  // Track::index, offset 0
}  // namespace

// Before the game sorts its track table: the order the host's qsort gives it, with the game's own compare. Called for
// a set that is not sorted with n = 0: forgets the map of a table that is no longer loaded.
void port_eve_order_begin(void* table, int n, int size, int (*cmp)(const void*, const void*)) {
    if (g_haveMap && n == 0) fprintf(stderr, "[versus-order] a set that is not sorted is loaded: the map of the last table is dropped\n");
    g_haveMap = false;
    g_retail = false;
    g_oldAt.clear();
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
    g_retail = (n == 13);
    std::string m;
    for (int p = 0; p < n; p++) {
        m += std::to_string(p) + ">" + std::to_string(g_oldToNew[p]) + (p + 1 < n ? " " : "");
        if (g_oldToNew[p] != (p ? p - 1 : n - 1)) g_retail = false;
    }
    fprintf(stderr, "[versus-order] track table of %d: old place > new place: %s%s\n", n, m.c_str(),
            g_retail ? "" : " (not the retail shape: saved courses are left as they are)");
}

// Where the game has just read the saved Versus course into *track (-1 or another unset value when there is none).
// Returns 1 when *track was changed (the game saves it with its next save).
int port_versus_order(int* track) {
    const int t = *track;
    if (!g_haveMap || !g_retail || t < 0 || t >= (int)g_oldToNew.size()) return 0;
    if ((t & 1) || t == (int)g_oldToNew.size() - 1) return 0;  // the Wii's order (see the top)
    *track = g_oldToNew[t];
    fprintf(stderr, "[versus-order] saved Versus course %d is from the older order -> %d\n", t, *track);
    return 1;
}
