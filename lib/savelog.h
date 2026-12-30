// The beginnings of the game's save lines that the launcher reads back from the log (host/src/launcher/tasks.cpp,
// SaveStopInLog) to say why a run closed with exit code 1. sdk/nand.cpp prints them; change them only together.
#pragma once

// RetrySave: foo.bar or banner.bin is held by another program. Always "[nand] <file> " then this, before the box or,
// where no box can be shown (hidden or kiosk runs), before the game closes.
#define NC_LOG_SAVE_BUSY "is in use by another program"
// RetryRepair: banner.bin couldn't be repaired. The line begins with exactly this, then the reason.
#define NC_LOG_BANNER_REPAIR "[nand] banner repair couldn't finish: "
// The player pressed Retry in either box: the reason before it no longer holds.
#define NC_LOG_RETRY "[nand] retry"
