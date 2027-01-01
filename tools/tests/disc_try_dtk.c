// A stand-in for the disc reader (tools\dtk\dtk.exe) in tools/tests/disc_try.py: no disc data anywhere.
//
// The "disc image" it reads is a few lines of text: the game id (REXE01), what to do (ok; failsys or failfiles: stop
// partway through that copy with exit 1; fullfiles: the same, after writing 5 into the file NICECRASH_TEST_FREE names,
// so the launcher sees a full drive; lockstamp: ok, with a folder named try.txt left beside DATA.try, so the launcher
// can't write the try's stamp), and a tag that goes into the unpacked files (tag.txt), so a test can tell whose
// copy a folder holds. Every call is added to the file DISC_TRY_CALLS as "<what> <tag>".
//
// The launcher's calls (tasks.cpp PrepareImage): vfs cp --no-decompress -q "<image>:<sys/boot.bin|sys|files>" "<dest>"
//
// Copied as import.exe, it stands in for the importer too: "import.exe <unpacked disc>" writes dump.ini (the file
// DISC_TRY_INI names) pointing at <unpacked disc>\files, as tools/import does, and prints its summary line.
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put(const char* dir, const char* name, const char* text) {
    char p[1024];
    snprintf(p, sizeof p, "%s\\%s", dir, name);
    FILE* f = fopen(p, "wb");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

int main(int argc, char** argv) {
    if (argc == 2 && getenv("DISC_TRY_INI")) {
        FILE* o = fopen(getenv("DISC_TRY_INI"), "wb");
        if (!o) return 6;
        fprintf(o, "disc=%s\\files\r\nverified=1\r\n", argv[1]);
        fclose(o);
        printf("sets:       1 ok, 0 failed, 1 resources\n");
        return 0;
    }
    if (argc != 7 || strcmp(argv[1], "vfs") || strcmp(argv[2], "cp")) return 2;
    char img[1024], what[64];
    snprintf(img, sizeof img, "%s", argv[5]);
    char* colon = strrchr(img, ':');  // the last one: "C:\...\x.iso:sys"
    if (!colon || colon - img < 3) return 2;
    *colon = 0;
    snprintf(what, sizeof what, "%s", colon + 1);
    char id[16] = "", mode[32] = "", tag[64] = "";
    FILE* f = fopen(img, "rb");
    if (!f) return 3;
    if (fscanf(f, "%15s %31s %63s", id, mode, tag) != 3) {
        fclose(f);
        return 4;
    }
    fclose(f);
    if (getenv("DISC_TRY_CALLS")) {
        FILE* c = fopen(getenv("DISC_TRY_CALLS"), "ab");
        if (c) {
            fprintf(c, "%s %s\n", what, tag);
            fclose(c);
        }
    }
    const char* dest = argv[6];
    if (!strcmp(what, "sys/boot.bin")) {
        FILE* o = fopen(dest, "wb");
        if (!o) return 5;
        char h[0x440] = {0};
        memcpy(h, id, strlen(id) < 6 ? strlen(id) : 6);
        fwrite(h, 1, sizeof h, o);
        fclose(o);
        return 0;
    }
    _mkdir(dest);
    if (!strcmp(what, "sys")) {
        put(dest, "main.dol", tag);
        return !strcmp(mode, "failsys");
    }
    if (!strcmp(what, "files")) {
        put(dest, "tocres.res", tag);
        if (!strcmp(mode, "failfiles")) return 1;
        if (!strcmp(mode, "lockstamp")) {
            char p[1024];
            snprintf(p, sizeof p, "%s", dest);
            for (int k = 0; k < 2; k++) {  // <cache>\DATA.try\files -> <cache>
                char* s = strrchr(p, '\\');
                if (s) *s = 0;
            }
            strncat(p, "\\try.txt", sizeof p - strlen(p) - 1);
            _mkdir(p);
        }
        if (!strcmp(mode, "fullfiles")) {
            const char* t = getenv("NICECRASH_TEST_FREE");
            FILE* o = t ? fopen(t, "wb") : NULL;
            if (o) {
                fputs("5", o);
                fclose(o);
            }
            return 1;
        }
        put(dest, "tag.txt", tag);
        return 0;
    }
    return 2;
}
