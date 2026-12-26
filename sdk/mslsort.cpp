// The Wii library's qsort, for the game's own calls.
//
// The game's `qsort` is renamed to port_msl_qsort by shim/include/port_prefix.h. On the Wii that call ran MSL's qsort
// (libs/msc/src/MSL/qsort.c in the decomp, retail code at 0x80027620): a heap sort. The host's own qsort is a different
// algorithm, and wherever two elements compare equal, or the compare function does not give the same answer both ways,
// the two leave them in a different order. The Wii's order is the retail one, so the game's sorts use it here.
// (An array of equal elements is not left alone by the Wii's sort: each call rotates it by one place.)
//
// What shows: Canada draws its translucent texture groups through one such sort (xlobj.cpp SortArray over
// CompareTexEntryPrio, equal priorities), so with the host's order the dirt road blends its layers differently from the
// Wii. The same sort order also decides ties in the AI's skill slots and obstacle table, the track table order (which
// the saved "last Versus course" index points into) and the menu entry order.
//
// This is the same loop as qsort.c, step for step, on one-based table positions. It does not call the host's qsort.
// Nothing outside the game's own units is changed: the launcher, the SDK and the runtime keep the host's.
#include <stddef.h>

typedef int (*CmpFn)(const void*, const void*);

static void msl_swap(char* dst, char* src, size_t cnt) {
    for (size_t k = 0; k < cnt; k++) {
        char t = dst[k];
        dst[k] = src[k];
        src[k] = t;
    }
}

extern "C" void port_msl_qsort(void* table_base, size_t num_members, size_t member_size, CmpFn compare_members) {
    size_t l, r, j;
    char *lp, *rp, *ip, *jp, *kp;
#define TABLE_PTR(i) (((char*)table_base) + (member_size * ((i) - 1)))
    if (num_members < 2) {
        return;
    }
    r = num_members;
    l = (r / 2) + 1;
    lp = TABLE_PTR(l);
    rp = TABLE_PTR(r);
    for (;;) {
        if (l > 1) {
            l--;
            lp -= member_size;
        } else {
            msl_swap(lp, rp, member_size);
            if (--r == 1) {
                return;
            }
            rp -= member_size;
        }
        j = l;
        jp = TABLE_PTR(j);
        while (j * 2 <= r) {
            j *= 2;
            ip = jp;
            jp = TABLE_PTR(j);
            if (j < r) {
                kp = jp + member_size;
                if (compare_members(jp, kp) < 0) {
                    j++;
                    jp = kp;
                }
            }
            if (compare_members(ip, jp) < 0) {
                msl_swap(ip, jp, member_size);
            } else {
                break;
            }
        }
    }
#undef TABLE_PTR
}
