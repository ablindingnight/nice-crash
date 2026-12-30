// Driven by persistence.py. Synthetic files only. Never launch a game or claim its real mutex.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <ctime>
#include "settings.h"
#include "portconfig.h"
static std::string op;
static bool Is(const char* tail) {return op.find(tail)!=std::string::npos;}
static BOOL WINAPI TestFlush(HANDLE h) {
    if(Is("full")||Is("unsupported")) { SetLastError(Is("full")?ERROR_DISK_FULL:ERROR_INVALID_FUNCTION); return FALSE; }
    return FlushFileBuffers(h);
}
static size_t TestWrite(const void* p,size_t s,size_t n,FILE* f) {
    if(Is("short")) {size_t z=fwrite(p,s,n/2,f); errno=ENOSPC; return z;}
    return fwrite(p,s,n,f);
}
static int TestClose(FILE* f) {
    char path[1024]={};
    GetFinalPathNameByHandleA((HANDLE)_get_osfhandle(_fileno(f)),path,sizeof path,0);
    bool staged=strstr(path,".tmp")!=nullptr;
    int r=fclose(f);
    if(Is("close") && (!Is("writeclose") || staged)) {errno=EIO;return EOF;}
    return r;
}
static int TestFFlush(FILE* f) {
    if(Is("buffer")) {errno=ENOSPC;return EOF;}
    return fflush(f);
}
static BOOL WINAPI TestMove(const char* a,const char* b) {
    if(Is("rename")) {SetLastError(ERROR_ACCESS_DENIED);return FALSE;}
    return MoveFileA(a,b);
}
static int TestSeek(FILE* f,long offset,int origin) {
    if(Is("length") && origin==SEEK_END) {errno=EIO;return -1;}
    return fseek(f,offset,origin);
}
// The portable copy asks the player after its own retries (lib/portconfig.cpp). Not shown here: counted, the held
// file is let go, and the answer is Retry.
static HANDLE g_held=INVALID_HANDLE_VALUE;
static int g_dialogs;
static int WINAPI TestAsk(HWND,LPCWSTR,LPCWSTR,UINT) {
    g_dialogs++;
    if(g_held!=INVALID_HANDLE_VALUE) CloseHandle(g_held);
    g_held=INVALID_HANDLE_VALUE;
    return IDRETRY;
}
#define MessageBoxW TestAsk
#define fseek TestSeek
#define FlushFileBuffers TestFlush
#define fwrite TestWrite
#define fclose TestClose
#define fflush TestFFlush
#define MoveFileA TestMove
#include "nand.cpp"
#include "settings.cpp"
#include "portconfig.cpp"
#undef MessageBoxW
#undef MoveFileA
#undef fflush
#undef fclose
#undef fwrite
#undef FlushFileBuffers
#undef fseek
#include "sdklog.inc"
#include "launcherlog.inc"
static HANDLE Hold(const char* p,DWORD sharing=0) {
    HANDLE h=CreateFileA(p,GENERIC_READ,sharing,nullptr,OPEN_EXISTING,0,nullptr);
    if(h==INVALID_HANDLE_VALUE) ExitProcess(87);
    return h;
}
int main(int argc,char**argv) {
    if(argc!=2 || !getenv("NICECRASH_NAND") || strcmp(getenv("NICECRASH_NAND"),"private_nand") ||
       !getenv("NICECRASH_SETTINGS_FILE") || strcmp(getenv("NICECRASH_SETTINGS_FILE"),"private.ini") ||
       GetFileAttributesA("scratch.only")==INVALID_FILE_ATTRIBUTES) return 90;
    op=argv[1];
    if(Is("launcher")) persist::sink=[](const char* line){tasks::LogLine("%s",line);};
    const char* save="private_nand\\private.sav";
    const char* ini="private.ini";
    if(Is("current-")) {
        savebackup::Files out;
        std::string when;
        if(Is("locked")) Hold(save);
        bool reported=false;
        for(int j=0;j<2;j++) {
            bool ok=savebackup::LoadCurrent(out,when,reported);
            printf("poll=%d ",ok);
        }
    } else if(Is("heal-")) {
        Hold(save);
        std::string from;
        printf("heal=%d",savebackup::Heal(&from));
    } else if(Is("message-")) {
        std::string name;
        if(Is("locked")) Hold("private.ini.notice");
        if(Is("readerr")) {
            HANDLE h=Hold("private.ini.notice",FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE);
            if(!LockFile(h,0,0,1,0))return 83;
        }
        printf("notice=%d",Settings_TakeDamagedNotice(name));
    } else if(Is("ini-")) {
        HANDLE h=nullptr;
        if(Is("cached")) printf("prior=%d ",Settings_GetInt("audio.master"));
        if(Is("locked")) h=Hold(ini);
        if(Is("setaside")) h=Hold(ini,FILE_SHARE_READ|FILE_SHARE_WRITE);
        if(Is("notice")) CreateDirectoryA("private.ini.notice",nullptr);
        if(Is("readerr")) {
            h=Hold(ini,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE);
            if(!LockFile(h,0,0,1,0))return 86;
        }
        if(Is("load")) {
            printf("value=%d ",Settings_GetInt("audio.master"));
            Settings_Reload();
            printf("reload=%d ",Settings_GetInt("audio.master"));
            if(h && !Is("setaside")) {CloseHandle(h);Settings_Reload();printf("recover=%d",Settings_GetInt("audio.master"));}
            if(Is("again")) {h=Hold(ini);Settings_Reload();Settings_Reload();CloseHandle(h);}
        } else {
            if(h) {CloseHandle(h);h=nullptr;}
            Settings_GetInt("audio.master");
            if(Is("locked")) h=Hold(ini);
            if(Is("temp")) {
                std::string tmp=std::string(ini)+"."+std::to_string(GetCurrentProcessId())+".tmp";
                CreateDirectoryA(tmp.c_str(),nullptr);
            }
            if(Is("limit")) Settings_Set("audio.device","x\x1a");
            else Settings_SetInt("audio.master",10);
            if(Is("busy")) {
                FileMutex fm(ini);
                if(!fm.h) return 84;
                Sleep(1650);
            } else {Settings_Flush(); Settings_Flush();}
            printf("unsaved=%d",int(Settings_Unsaved()));
            if(h){CloseHandle(h);Settings_Flush();printf(" recovered=%d",!Settings_Unsaved());}
        }
    } else if(Is("nand-")) {
        NANDFileInfo i{};
        if(Is("locked")) Hold(save);
        if(Is("home")) {sdk_claim_save();printf("home");}
        else if(Is("fdlimit")) {
            NANDFileInfo all[16]={};
            for(auto& file:all) if(NANDOpen("private.sav",&file,1))return 88;
            printf("limit=%d",NANDOpen("private.sav",&i,Is("load")?1:3));
        }
        else if(Is("create")) printf("create=%d",NANDCreate("absent/private.sav",0,0));
        else if(Is("delete")) printf("delete=%d",NANDDelete("private.sav"));
        else {
            int r=NANDOpen("private.sav",&i,Is("load")?1:3);
            printf("open=%d",r);
            if(!r) {
                if(Is("load")) {
                    // Today's NANDGetLength keeps the SDK's result after a failed seek (audit row 19, for later):
                    // read one byte first, so the read after it shows whether the position came back.
                    if(Is("length")) {
                        char first=0;
                        printf(" pre=%d",NANDRead(&i,&first,1));
                        u32 length=0xDEADBEEF;
                        printf(" lengthrc=%d length=%u",NANDGetLength(&i,&length),length);
                    }
                    if(Is("seek")) {printf(" seek=%d",NANDSeek(&i,-1,0));}
                    if(Is("readerr")) {HANDLE h=Hold(save,FILE_SHARE_READ|FILE_SHARE_WRITE);if(!LockFile(h,0,0,1,0))return 85;}
                    char b[32]={}; int n=NANDRead(&i,b,sizeof b);
                    printf(" read=%d",n);
                    if(Is("length")) printf(" rest=%.*s",n>0?n:0,b);
                    if(Is("readerr")) printf(" retry=%d",NANDRead(&i,b,sizeof b));
                } else {
                    if(Is("replace")) Hold(save,FILE_SHARE_READ|FILE_SHARE_WRITE);
                    int n=NANDWrite(&i,"new",3);
                    if(n<0) NANDWrite(&i,"new",3);
                    printf(" write=%d",n);
                }
                printf(" close=%d",NANDClose(&i));
            }
        }
    } else if(Is("recovery-")) {
        if(!MoveFileA("private_nand","private_nand_replaced")) return 89;
        printf("recovery=%d",savebackup::RecoverInterrupted());
    } else if(Is("put-")) printf("put=%d",savebackup::Put(save,"new"));
    else if(Is("backup-")) {
        if(Is("locked"))Hold(save);
        printf("backup=%d",savebackup::BackUp());
    } else if(Is("portable-")) {
        g_held=Hold(Is("tree")?"profile\\NiceCrash\\nand\\private.sav":"profile\\NiceCrash\\settings.ini");
        portcfg::Dir();portcfg::Dir();
        printf("dialogs=%d",g_dialogs);
    } else if(Is("restore-")) {
        std::string err;
        if(Is("locked")) Hold("private_nand_backups\\2026-10-01_00-00-00\\private.sav");
        printf("restore=%d",savebackup::Restore("2026-10-01_00-00-00",err));
    } else return 91;
    fflush(stdout);
    ExitProcess(0);
}
