# Port progress log

## 2026-11-15
- Created `port/` (own git repo, nothing pushed). `.gitignore` keeps game data and screenshots of game assets out.
- Host toolchain: zig 0.17.1 (`zig c++ -target x86_64-windows-gnu`), Win32 + OpenGL 1.1 from the system
  `opengl32.dll`. No downloads needed.
- Ported from the decomp, as host-side code (no struct overlays on file data, 64-bit clean):
  - `lib/crc.cpp`: CRC-32 (crc.cpp fn_80132E7C); table generated from the polynomial.
  - `lib/res.cpp`: RST0 sets, the tocres.res TOC library, resident load, on-demand extraction,
    ResourceGet (res.cpp fn_8012AFE0, fn_8012AA60, fn_8012ACA0, fn_8012A470, fn_8012B534, fn_8012B6FC,
    fn_8012B85C, fn_8012C370). CRCs are checked like the game does.
  - `lib/texture.cpp`: tt_texture v15 header (texture.cpp fn_802CA658, fn_802CA57C, fn_802CA3F4) and
    drtex.cpp's format dispatch (drCreateTexture): CMPR, CMPR+I4 alpha, C4/C8 with RGB565/IA8 TLUTs, I4, I8,
    IA4, IA8, RGB565, RGB5A3, RGBA8.
- MGI_logo: `.tex` = 128x128 format 0x42 (CMPR via fn_802D8A84), 5 LODs; `.tm0` = 256x256 mip-0 stream
  (6 LODs). File sizes match 0x80 + the CMPR mip chain exactly.
- Coordinator/user additions (2026-11-15): the launcher is milestone 2.5 (ROUTE.md); the project name lives only in
  `PROJECT_NAME` (lib/project.h); the **dump importer** comes first in phase 0.
- Layout: `lib/` (shared: loader, decoder, CRC, dump check, config), `tools/import/` (importer CLI),
  `host/src/` (window). `sh build.sh` builds `build/import.exe` and `build/et_host.exe`.
- **Dump importer done** (`build/import.exe <extracted disc folder>`): finds DATA\files / files\ / the files folder,
  SHA-1 of main.dol vs build.sha1 (Windows bcrypt), rejects unknown builds and disc images (.iso/.rvz: planned;
  needs a Wii disc reader), mounts every set through the ported loader with all CRCs checked, writes
  `%LOCALAPPDATA%\ProjectPlaceholder\dump.ini` + `sets.tsv`. On the user's dump: verified, 114 sets, 8,138
  resources (same count as resunpack.py), 0 failures. Tested rejections: wrong DOL hash (exit 3), .iso (exit 2),
  folder without tocres.res (exit 2).
- **Milestone 1 done.** `build/et_host.exe` reads the importer's config, re-verifies the dump, mounts tocres.res +
  race.res, extracts MGI_logo.tm0 (non-resident) and shows it with MGI_logo.tex on an NVIDIA GL context.
  Screenshot: `docs/screenshots/milestone1_mgi_logo.png` (git-ignored: it shows a game asset).
- `et_host --scan`: all 2,733 TEX resources on the disc decode (0x40 C4 20, 0x41 C8 25, 0x42 CMPR 1053,
  0x43 CMPR 75, 0x44 CMPR+I4 alpha 1091, 0x46 RGB5A3 169, 0x48 I4 230, 0x49 I8 7, 0x4A IA4 7, 0x4B IA8 56).
  Visual spot checks of C4, C8, RGB5A3, IA8, I4 and CMPR+alpha look right.

## 2026-11-15 (later): route A confirmed (user, via the coordinator)
- docs/BOOT_GAPS.md for the matching queue: 32 boot-path functions below 100% in 17 units, plus 36 NonMatching units.
- **Compile trial** (`python tools/gametrial/trial.py --obj`): every src/game unit compiled for 32-bit x86 Windows
  with zig. **310 of 361 compile as they are.**
  - Port-side shims, no decomp edits: `shim/include/types.h` (the decomp's compat.h blanks `__attribute__`/`asm`
    for clang editors and broke the system headers); u32/s32 as `int` (same size, matches x86 size_t: 310 clean vs
    305 with `long`); `port_prefix.h` (NONMATCHING, `__declspec(section)`, `__fabs`/`__fabsf`/`__abs`/`__cntlzw`);
    `tools/gametrial/prep.py` copies src + include into build/gamesrc with mechanical rewrites only
    (`operator new(unsigned long` -> size_t, 15 sites).
  - The other 51 units need real source changes: docs/SOURCE_NOTES.md lists each by cause and file:line
    (templates inside extern "C" 18 files, extern "C"/C++ linkage mismatches 16, rvalue-to-reference calls 19,
    switch jumps over initialised locals 4, conflicting prototypes 5, Bink/unk_8020F3B4 C files ...). 21 of them are
    on the boot path.
  - Tooling note: run zig with a working directory outside %LOCALAPPDATA%'s parent. From C:\Users\<you>\AppData it
    writes relative cache paths ("Local\zig\...") and fails with "failed to rename ... FileNotFound" (30 s/unit);
    from port/ a unit takes 0.1-0.5 s.

## 2026-11-15: named **Nice Crash** (user)
- PROJECT_NAME = "Nice Crash", PROJECT_DIRNAME = "NiceCrash" (lib/project.h). Host exe is now build/NiceCrash.exe,
  its optional ini NiceCrash.ini; the importer config moved to %LOCALAPPDATA%\NiceCrash (re-imported, old
  ProjectPlaceholder folder removed).

## 2026-11-15: first link and first run of the game's own code
- `python tools/gametrial/link.py` compiles every game unit (-O1, no UBSan/exceptions), links the 310 that compile
  with the port runtime and host SDK into build/NiceCrashGame.exe (32-bit, /LARGEADDRESSAWARE, /DYNAMICBASE:NO).
  - Two-pass link: pass 1 without stubs asks lld which symbols nothing defines; build/stubs.s then defines exactly
    those (972 functions -> `port_unimpl("name (unit, address)")`, 73 asm-only data labels -> zeroed storage of
    their symbols.txt size). `/force:multiple` because the decomp spells MWCC's weak inline copies as plain
    duplicate definitions (lld-link run directly with zig's own CRT libs, learned from a `--verbose-link` probe).
- runtime/: port_main (calls the game's `main`, renamed GameMain), unimpl (NICECRASH_UNIMPL=continue returns 0 and
  lists each stub once), crash (symbolised x86 stack via Windows dbghelp + the PDB), **wiimem: MEM1 mapped at
  0x80000000 and MEM2 at 0x90000000**, the real Wii addresses (a 32-bit LAA process owns the top 2 GB on 64-bit
  Windows), with the OS globals the game reads (bus clock at 0x800000F8 ...).
- sdk/: first host SDK pieces: OS (init, arenas into the mapped MEM1/MEM2, OSReport/OSPanic, OSGetTime from the
  performance counter, caches/interrupts as no-ops), SC (US console defaults), NAND/VI/DVD init, WPAD/PAD/KPAD
  (stack "set up", no remotes).
- **Run:** static constructors run; the game's main runs kernel init through OS/VI/DVD/arenas/SC/NAND, the game's own
  heaps (mem.cpp) work in the mapped arenas, "filecd: started DVD services" prints, input init, VF (virtual FS)
  attach, then stops at OSCreateThread (sdmp3's decoder thread; a failed create is fatal by design).
- Lessons: the game's global operator new/new[] replace the host's (runtime code must not allocate with C++
  new before the game heap exists); unk_802E4D84.cpp (file layer on the boot path) still needs its compile fixes.
- Next: OSThread/OSMutex/OSMessageQueue on Windows threads (Wii scheduling: priority, run until block), then the
  DVD layer on lib/res, then VI/GX.

## 2026-11-15: threads, DVD, GX FIFO; the game's own resource system runs
- sdk/thread.cpp: OSThread/OSMutex on Windows threads with one "CPU" lock (Wii single-core semantics; a thread
  yields only where a Wii thread blocks). The MP3 decoder thread starts.
- sdk/dvd.cpp: DVDOpen/Read/ReadAsync/Close from the imported disc folder (dump.ini).
- GX FIFO: prep.py rewrites game code's `(*(volatile WGPipe*)0xCC008000)` to a host object (shim/include/
  port_fifo.h) that appends big-endian bytes to sdk/gxfifo.cpp's buffer. Plan for milestone 2: compile the decomp's
  matched SDK GX source for the host too, so all GX calls produce the real FIFO stream, and write a FIFO
  interpreter (BP/CP/XF + draws -> OpenGL), the way Dolphin's backends work.
- Port patches (bg.cpp vtable patch dropped 2026-11-15: fixed in the decomp ef19dbe4d) (patches/*.patch.txt, exact-text, must match once): res.cpp evaluation order (fixed in the decomp at 3ba5ef67c, patch removed; MWCC evaluates call
  arguments before the object pointer), debug log printing (port-only), allocator boundary (port-only: untagged
  host `new` -> malloc, delete of non-MEM1/MEM2 pointers -> free).
- **Endianness:** the 9 little-endian byte-swap helpers (36 definitions) are emptied in the port copy: the disc's
  LE data is already native on x86. Byte-level reads of swapped words (e.g. drtex palette unions) still need
  case-by-case fixes as they are found.
- **Run now:** kernel init, heaps ("stackmem: base == 0x80004000 ..."), mp3 thread, "gx: NTSC 480i ... did flip",
  `res: loading tocres.res`, the 9 startup sets queued, a chunk read, "texture: loaded lightmap" (the game's own
  texture.cpp), sound mixer; stops in model.cpp (debug-draw model setup in AppInit).

## 2026-11-15: AppInit done; the boot reaches the memory-card dialog (first interactive screen)
- model.cpp: mrModelFixup decided "already fixed up" when the counts looked small (true for unswapped LE data on
  the BE Wii); on an LE host they always look small. Port patch: test whether `elems` is still an offset.
- **Arity bugs** (new class): mrender.cpp declared `fn_802CAD74(void)` and relied on r3 still holding the texture
  id (PPC register ABI); on x86 the callee read garbage. Port patch passes it. tools/gametrial/arity.py finds every
  address-named function declared with fewer parameters than its definition: **107 call sites, 83 functions**
  (docs/ARITY.md, for the decomp sessions). The 240 sites declaring extra parameters are harmless with cdecl.
- **Run now:** AppInit completes (options, stats, achievements, chunks), AppMain -> menu main -> MemCardSystemLoad:
  no save data, "rmemcard: new user, missing either banner or memcard", then the memory-card dialog loop
  (MemCardDialogBg::RunChoices) waits for input. Nothing is drawn yet (milestone 2) and gtext.cpp (fonts, on the
  boot path, does not compile yet) is stubbed.
- Next: milestone 2 (GX: compile the decomp's SDK GX for the host + FIFO interpreter + window), input (KPADRead from
  keyboard), VI retrace pacing.

## 2026-11-15: milestone 2 groundwork: real SDK GX on the host, FIFO interpreter, 60 fps frame loop
- **The decomp's own SDK GX library runs on the host** (tools/gametrial/sdkbuild.py: all 15 libs/msc RVL_SDK/gx
  files). Prep rewrites every `WGPIPE.x = v` to the port FIFO, replaces the 7 paired-single asm helpers
  (GXTransform matrix/projection writers, GXLight WriteLightObj) with C that emits the same words, PPC intrinsics
  (__rlwimi/__rlwinm/__cntlzw) in a prefix, -fgnu89-inline for MWCC-style `inline`, host overrides for the
  interrupt-driven sync (GXDrawDone/Flush/sync callbacks/breakpoints/FIFO pointers).
- **Wii address space:** MEM1/MEM2 mapped twice (cached 0x8/0x9 and uncached 0xC/0xD views of one section),
  hardware register pages 0xCC000000/0xCD000000 and the locked cache 0xE0000000 as plain memory.
- **DOL data at real addresses:** runtime/dolload.cpp loads main.dol's data sections into MEM1 at their addresses;
  the asm-only data labels become absolute symbols there (scalars byte-swapped once from a generated table), so
  string pools indexed past their label work. The MEM1 arena now starts above the DOL image (0x80570000).
- **GX FIFO interpreter (sdk/gxinterp.cpp):** CP/XF/BP state, vertex sizes from VCD/VAT, display lists, draws,
  copies; fires the draw-sync/draw-done callbacks at the token/finish BP registers, writes the PE token register,
  and **honours GP breakpoints** (the game keeps the GPU a frame behind with GXEnableBreakPt; without it the
  flip waited forever). tools/gametrial/fifoparse.py replays NICECRASH_FIFODUMP captures offline.
- **VI:** window + the retrace as a polled "interrupt" (from OSGetTime, which every game wait calls): present,
  window messages, AX tick, pre/post retrace callbacks every 1/59.94 s. Silent AX (sdk/ax.cpp) with real voice
  objects. MWCC runtime names (__nw__FUlPCc ...) in runtime/mwcc_rt.cpp.
- Compile: prep now normalises 32-bit `long` -> `int` and gives column-0 templates explicit C++ linkage:
  **334 of 361 game units compile** (was 310). gtext (fonts), race, rmemcard, drsurf, homebtn, the file/sound
  layer unk_802E4D84 (port patches: asm GQR setup, Bink lwbrx, fn-pointer casts) now build.
- Tools: NICECRASH_STACKDUMP=<s> prints the main thread's stack after s seconds (find spins).
- **Run now:** boot -> AppInit -> memory-card dialog ("new user"), which runs at 60 fps: ~550 draws, ~3,300
  vertices, ~3.3 EFB copies per frame, 0 unknown FIFO opcodes. Nothing is rasterised yet; input not mapped.
- Next: rasterise (vertex decode -> GL, textures via lib/texture decoders, TEV approximation, EFB copy -> XFB
  texture -> window), then keyboard -> WPAD/KPAD to press A.

## 2026-11-15: MILESTONE 2 first frame: the game's memory-card dialog rendered through its own code
- sdk/gxrender.cpp: fixed-function GL rasteriser fed by the FIFO interpreter: vertex decode (direct + indexed
  arrays, fixed-point fractions, all colour formats), XF position matrix/projection/viewport on the CPU, texgen
  with texture matrices, textures from BP image registers (lib/texture.cpp GX decoders + C4/C8/C14X2 with TLUTs
  loaded into a host TMEM), blend/depth/alpha-test/scissor from BP, TEV approximated as colour x texture,
  EFB clears on copy, display copy = present. Screenshot: docs/screenshots/milestone2_first_frame_memcard_dialog.png
  (git-ignored). Tools: NICECRASH_SHOT=<frame>:<bmp>, NICECRASH_DRAWLOG=<frame>, NICECRASH_TEXDUMP=1.
- sdk/mtx.cpp: the SDK's paired-single MTX/VEC functions in C (Concat, InvXpose, Scale, Trans, Ortho, Perspective,
  vector ops).
- **MWCC-name bridges** (link.py): units that call a C++ function by its MWCC-mangled or plain C name
  (Mat3Mul__FP4Mat3PC4Mat3PC4Mat3, used by gx.cpp) get a jump to the host definition: 26 bridges.
- More LE byte-swap helpers neutralised after a body scan (SwapUV in gtext scrambled the glyph UVs, PSwap16/32,
  SwapN, GSwap32, Swap2, SwapName): 16 helper names in total; value swaps (Swap, SwapItems) untouched.
- The decomp adopted the ARITY fixes (2bf8689a7, 21a31da6b): the port's mrender patch is gone.
- Visible issues: dialog lines overlap (line advance too small; to check), NAND is stubbed so the save reads as
  "corrupted", TEV/lighting approximate, no input yet.

## 2026-11-15: input, the dialogs answered, "demo mode", and three new bug classes
- **Input (sdk/input.cpp):** remote 0 is a connected core remote. Keyboard: Enter = 2 (confirm/accelerate: the
  remote is held sideways), Backspace = 1, A/B, +/-/Home, arrows = D-pad (rotated). NICECRASH_INPUT scripts
  presses by frame. With "200:2,420:2" the boot answers both memory-card dialogs ("cannot be used ... corrupted",
  "You will not be able to save ... Is this okay? Yes") and reaches **"mmain: demo mode!"** (the title-screen
  path) when MenuDoDemo/popwarn was still stubbed.
- **The decomp's batch-1 portability fixes** (8c7a664af) + port **linkage fixes** (tools/gametrial/linkagefix.py:
  the later C++-scope declaration of a name an extern "C" block declared gets `extern "C"`, 106 sites):
  **359 of 361 game units compile**. Obsolete port patches removed (homebtn asm, unk_802E4D84 casts, arity).
  Response-file link (command line > 32K).
- **New bug class: __thiscall stubs.** i386 MinGW member functions are thiscall (callee pops its stack args); the
  generated stubs now `ret N` with N parsed from the Itanium mangled parameters (link.py thiscall_pop). A stubbed
  UITable::Set had left 16 bytes on the stack and the caller returned into the heap.
- **New bug class: vtable destructor slots.** MWCC: a virtual destructor is one slot; Itanium: two. bg.cpp declared
  BgObject {vf08, Update}, other units {~BgObject, Update}: the background-task Update() ran ~SoundManager. Port
  patch for bg.cpp; tools/gametrial/vslots.py lists 14 more candidate classes -> docs/VTABLE_NOTES.md.
- Intrinsics __mulhwu/__mulhw/__frsqrte/__fres; crash handler walks EBP / scans the stack when EIP is wild;
  game units built with frame pointers.
- **Run now:** AppInit completes (music tracks load), the memory-card dialog now runs through the real UI system
  (MemCardDialogMgr -> uiapi -> window.cpp) and crashes in uiapi fn_80215AA4 reading a string as a pointer. Next.
- Open: dialog line spacing (20-unit step vs 42-unit glyphs; same in Show() which matches 99%: needs a retail
  reference image).
- **All 361 of 361 game units compile** (2026-11-15): the decomp's SOURCE_NOTES batches (8c7a664af, ac52fb77c) plus
  port items the coordinator handed back: unk_8020F3B4.c compiled as C++ (it uses `#pragma cplusplus on`),
  trailer.cpp TMtx() {} (patch), loading.cpp fn_80011280 arity with retail h = 140/160 (patch), and boostman.cpp
  explicit specialisations declared before first use (patch). 376 objects link, 42 MWCC-name bridges.

## 2026-11-15: cdecl methods (Cygwin triple), retail vtables and DOL pointers translated, first layout dialog runs
- **Calling convention:** game and SDK code now compile with clang's i686 *Cygwin* triple (MinGW headers/libs kept,
  `_WIN32`/`__MINGW32__` re-defined): C++ methods are cdecl (MinGW's default is thiscall), so `this` is the first
  stack argument as it is the first register argument on PowerPC. That keeps hand-written vtables of free functions
  and per-unit virtual declarations with differing parameter lists working. Bonus: GCC-style bitfield packing (as
  MWCC), not MS-style. Thiscall stubs (`ret N`) switched off. `#pragma clang attribute cdecl` is not supported.
- **Hand-written vtables (uiapi.cpp, 7):** prep rewrites them to Itanium layout (two destructor thunks, vptr at
  slot 0). Placeholder dispatch classes VfObj/Vf4Obj/Callback get a destructor in slot 0 (port patch).
- **Retail vtables in asm-only data (75):** link.py reads them from the player's DOL and builds host tables: each
  entry resolved to the host function by name (C names, or MWCC `Method__<n>ClassF` -> Itanium), destructor -> D1/D0
  thunks; the label points at the host table. All 75 resolved.
- **DOL data pointers:** words in asm-only data that point into retail code become the host function (52), data
  pointers are byte-swapped (4) (runtime/dolload.cpp, port_dolptr_table). The memcard MenuDesc's poll callback was
  the case found.
- The Microsoft Store Python cannot see %LOCALAPPDATA%\NiceCrash (filesystem virtualisation):
  tools/gametrial/link.sh passes the DOL path in NICECRASH_DOL.
- **Run now:** the layout-driven dialog mc_dialog.lyt runs its loop through the real UI (UIDoMappedDialog); the
  scripted press chose "delete" (rmemcard: deleting foo.bar / banner.bin); the next dialog crashes in a virtual
  call where HitTest lands in a Bounds function (widgets.cpp fn_80229AE4 -> fn_80222AFC): a class whose
  declarations disagree about the destructor slot. widgets.cpp has ~115 hand-written dispatch helpers: next step is
  a systematic slot audit (extend vslots.py to dispatch structs and translated tables) rather than crash-by-crash.

## 2026-11-15: MILESTONE 3 (first pass): the title screen, through the game's own boot code
- Hand-written MWCC vtables are rewritten to Itanium layout in every unit (11: uiapi 7, widgets 3, collisionsound
  1). The decomp took the uiapi VfObj/Vf4Obj/Callback destructor fix (9ad9bdea8): that port patch is gone.
- uiapi fn_80215828's local `Obj` and fn_8021583C's `Local` declared their destructor slot as a placeholder:
  infinite recursion on the PC (port patch). docs/SLOT0_PLACEHOLDERS.md lists all 98 classes whose first virtual
  is a positional placeholder, for a retail-checked pass by the decomp (known non-destructor slot 0: PathSet, sol
  Phob, CollVolume).
- Crash handler reserves stack (SetThreadStackGuarantee) so stack overflows are reported.
- **Run (scripted presses 200/420/640: 2):** both memory-card dialogs (layout-driven), "demo profile", then the
  **title screen**: "Press [2] to Start" banner and "(c)2006 Nintendo/Developed by Monster Games", rendered by the
  game. Screenshot docs/screenshots/milestone3_title_screen.png (git-ignored).
- Missing on it: the background video (Bink: video/uisingle.bik; DVDFastOpen is a stub), the button icon in the
  banner, black boxes behind some text (TEV approximation), audio.

## 2026-11-15 (later): the title's Bink video plays; TEV and indirect texturing as shaders
- **DVD:** DVDConvertPathToEntrynum/DVDFastOpen/DVDCancel; open files are tagged inside DVDFileInfo so copies of
  the struct (Bink reads through one) still find their file.
- **Bink decode (unk_80116BD4.c), four port-only defects, all reported to the decomp:**
  - PowerPC `srw` gives 0 for a shift count of 32; x86 keeps the value. `0xFFFFFFFF >> (32 - n)` masks with n == 0
    (one-symbol Huffman trees) -> prep rule ppc-srw-mask (port_srw, 34 sites).
  - Huffman lookup table 0 (lbl_802F65C0) is bytes written as big-endian u32 words (patch).
  - The pattern-mask macros address lbl_802F65C0 + 0x3E0.. (past a 16-byte label; retail .rodata order only):
    they are lbl_802F6990 + 0x10.. (patch).
  - The dequantisation tables lbl_802F6A40/lbl_802F7A40 are u8 initialisers read as s32 (prep WORD_TABLES).
- **DOL label swaps typed by the source:** link.py reads each extern declaration's element type; a label is
  swapped per element (u8 tables no longer reversed as if they were f64, big u32/f32 tables now swapped).
- **Past-label string pools:** `lbl_X + N` past a source-defined byte array (inputbind's 56 LocStrings) is
  redirected to the retail address, where the DOL's data is loaded (prep rule past-label-retail;
  tools/gametrial/pastlabel.py lists all candidates).
- **TEV as GLSL (sdk/gxtev.cpp):** colour/alpha combiners incl. compare modes, konst, swap tables, alpha compare,
  both colour channels, every texture map on its own unit; indirect texturing (stages, matrices + scale, wrap,
  add-previous, dynamic S/T). NICECRASH_TEVLOG=1/2 (programs / per-draw use), NICECRASH_TEVDBG=<stage>,
  NICECRASH_NOTEV (fixed-function fallback). The black boxes behind text are gone.
- **Big-endian GX data built by the CPU:** drtex's font palettes (u16 stores, patch gx-stores) and the SDK's
  `*(u32*)&GXColor` / GXColorS10 type-puns (sdkbuild.py colour_puns) -> konst/material/TEV colours now right.
- Crash reporter: registers + code bytes at EIP; port_watch(addr) / port_watch_value / port_watch_range hardware
  write watches (DR0) for "who overwrote this" bugs.
- **Run:** the memcard dialogs and the title screen with the uisingle.bik video in colour
  (docs/screenshots/m3_title_bink.png).
- `gArtGet(extruck.art)` / `blinker*.img` "not found": no resource archive on the disc has them (searched the
  unpacked RST0 archives); retail logs the same miss. Not a port bug.
- Still open on the title: the [2] button icon in the banner, a one-pixel dashed seam across the video (indirect
  coordinate rounding), audio.

## 2026-11-15 (afternoon): the full title screen (logo, sparkle, [2] icon)
- **Int/float parameter order (tools/gametrial/regorder.py, docs/REGORDER.md):** on PowerPC ints and floats go
  in separate register files, so `f(int, u32, float...)` and `f(int, float..., u32)` are the same call; on x86
  the callee reads the wrong stack slots. 52 declarations of 34 functions differ from their C definitions
  (fn_802354A0, the art drawer, in 12 units: widgets' colour -1 landed in x as NaN, so all gart art vanished).
  prep turns each into a static inline adapter that forwards to the definition's symbol in its order (49).
- **Weak inline helpers:** units that declare `Dot`/`Max`/... without the body called MWCC's out-of-line weak
  copy; clang only emits inline functions where it does not inline them, so the call was stubbed (a float stub
  returns NaN: the logo sparkle's matrix). prep rule inline-emit adds `__attribute__((used))` (680 sites).
- **Itanium bridges:** C++ declarations whose types differ from the definition (mcsys fn_802E6BD8 as
  achieve/ident declare it) have another mangled name; link.py now binds them to the single definition of that
  name and scope (stubs 399 -> 309).
- **fn_802C8E00 (mrender) forwards its caller's vertex** to tristrip fn_801E4F3C by leaving the registers alone
  (patch arity-forwarders): the [2] icon in "Press [2] to Start" and every immediate-mode quad.
- The game's stack-overrun check budgets 29K (patch host-stack: 256K on the PC).
- FIFO: the GP breakpoint moves with the data when the buffer restarts at 0.
- NICECRASH_SHOT / NICECRASH_DRAWLOG count retrace frames now (menus present many copies per retrace).
- Boot flow seen: NAND "corrupted" dialog (NAND is stubbed), save-file dialog, **Choose a Profile** (over its
  background movie), then the title with logo, sparkle, the [2] icon and the uisingle.bik video
  (docs/screenshots/m3_title_full.png, retrace 1300 with presses 200:2, 420:2, 640:2, 900:1).
- Open: a 4-row band of the video (screen rows 204-207) takes the wrong indirect ramp offset (cosmetic); a faint
  rectangle behind the logo; NAND saves; audio.

## 2026-11-15 (evening): pinned decomp, NAND saves, framework transition
- **Pinned decomp:** tools/gametrial/decomp_ref.txt + pin.sh; tools read a `git archive` snapshot in build/decomp/<commit>
  (read-only on the matching repo), so other sessions' work in progress no longer breaks the port mid-day.
  Pinned at 25ff62004 (UI framework step 1 included). 9 regorder adapters left (the decomp fixed the rest).
- **Framework transition (real UIWidget classes):** link.py binds MWCC-named member calls from C code to the
  Itanium definitions (overloads by parameter encoding), binds old fn_<addr> names to whatever symbols.txt now
  calls that address, and gives ctor/dtor bridges a thunk that returns `this` (MWCC ctors return it).
  `-fno-strict-return`: UICustom::Slot68 falls off the end of an int function (PPC returns r3).
- **NAND saves (sdk/nand.cpp):** the game's NAND home = %LOCALAPPDATA%\NiceCrash\nand. First boot: new user,
  banner.bin + foo.bar written; next boot: "banner is ok", straight to the title.
- **Faint box behind the logo:** the logo's alpha palette gives its transparent pixels alpha 15 (~6%), built
  from the game's own palette bytes as on the Wii; not changed (no hardware reference to compare).
- **Video seam (open):** a dashed 4-row band in the uisingle.bik picture near screen row 204. Ruled out: the
  decoded frame (clean), bilinear filtering (still there with nearest), sampler rounding of the ramp lookups (now
  fixed point as the hardware). The final luma coordinates follow the same ramp phase as the good rows; next: dump
  the Y plane of the exact frame shown and compare texel by texel.
- Debug aids: NICECRASH_TEVDBG=[c|b|i]<stage> (final/base texel coords, indirect values), NICECRASH_NEAREST,
  NICECRASH_NANTRAP=<n> (stack of NaN floats sent to the GPU), crash reports dump memory + vptr symbol for
  registers pointing into Wii memory.

## 2026-11-15 (night): audio
- **Host AX mixer (sdk/ax.cpp):** PCM16 / PCM8 / DSP-ADPCM voices read from the Wii memory image, linear SRC,
  volume envelope and main L/R mix at 32 kHz; voice state in the real VPB fields (Excite Truck's older AX: PB at
  VPB+0x138, current address at VPB+0x1BC as the game reads it); one AX frame callback per 96 samples, paced by the
  retrace; waveOut (winmm, part of Windows) through a 2 s ring buffer. Not yet: aux/reverb sends, surround, LPF,
  the Wii Remote speaker.
- **DSP-ADPCM headers are big-endian** inside the little-endian SFX0 resources (Nintendo tool output embedded in
  Monster Games' format): swapped once on load and for streamed samples (patch dsp-adpcm-header). Before that the
  loop/end addresses were garbage and the title played noise.
- PCM16 is read in host order (the port does not run the game's byte swaps; the MP3 player's PCM is CPU-built);
  NICECRASH_PCMBE flips it if a big-endian source turns up.
- Verified from a capture (NICECRASH_WAV): title music, an ADPCM stereo loop; sample autocorrelation 0.93, L/R
  correlation 0.93, peaks ~17k. NICECRASH_AXLOG lists voice setups. Listened to on speakers 2026-11-15: sounds right (user).

## 2026-11-15 (late): compared with Dolphin; colours, 16:9, flicker, icon
- **Palette byte order:** image palettes are little-endian on disc and the Wii loader swaps them; the port now
  reverses each word in drtex fn_802D78D4 (logo orange/yellow/silver instead of pink; the profile star's blue box
  and the faint box behind the logo were the alpha read from red).
- **16:9:** SCGetAspectRatio reports widescreen (NICECRASH_ASPECT=4:3), window 854x480, the 448-line picture
  centred with bars above and below as on a TV (and in Dolphin).
- **__float_epsilon was a stub function:** classify.py stripped every leading underscore from C names, so MSL's
  __float_epsilon/__float_max/_current_locale were stubbed as code; NearZero compared against code bytes. With the
  data back, the widescreen camera widens its field of view and the UI matches Dolphin's 16:9 layout.
- **Display = Wii VI:** EFB in an FBO, display copies into per-address XFB textures (sdk/xfb.cpp), one present per
  retrace of the XFB the game selected; frame pacing (the first GXFlush after a display copy waits for the retrace;
  deferring the FIFO instead deadlocks on the game's draw-sync busy-wait); empty copies are not shown. 0 black
  frames in 1800 (was ~1 in 5 around the title).
- **Video strip:** Dolphin shows it too unless "manual texture sampling" is on; the port now samples indirect
  stages manually (1/128 texel coordinates, 1/16 bilinear weights, texel-centre fetches): gone.
- **Keys like Dolphin:** 1/2 = remote 1/2, Enter = HOME. Pressing 2 on the title opens Choose a Profile.
- **Icon:** the user's X artwork -> assets/icon (transparent PNG + .ico via tools/makeicon.py), embedded in both
  exes, used for the window/taskbar.
- Open: HOME menu (HBM library is stubbed), controller (XInput), profile slots on Choose a Profile (compare with
  Dolphin).
- Launcher (milestone 2.5) requirement from the user, via the coordinator: Settings must offer an ASPECT RATIO
  option with at least 4:3 (retail), 16:9 (the Wii's widescreen mode) and the window's native aspect, applied to
  the 3D view and the UI layout. Spec: ../handoff/port_refs/LAUNCHER_SPEC_2026-11-15.md. Today: NICECRASH_ASPECT
  (4:3 / 16:9) drives SCGetAspectRatio and the window shape; "native" needs the projection and VI stretch to
  follow the window's own ratio.
- Format-argument mismatches (coordinator, ../handoff/FMTARGS_2026-11-15.tsv): five warning calls print more
  %s/%x than they pass, faithful to retail. On x86 a missing %s argument can crash the log call, not just print
  garbage. Patch port-side if any is hit: animstream:238 (pass r->name, ver, 2), fabric:351, mcdialog:407,
  popwarn:636 (retail passes nothing), gmat:443 (dead stub).

## HOME menu (2026-11-15): Nintendo's real HOME Menu
- tools/gametrial/hbmbuild.py builds all 91 HOME button library units from the pinned decomp (libs/revolution
  homebuttonLib + libs/msc RVL_SDK/hbm); sdkbuild adds the SDK's MEM heaps; sdk/arc.cpp is a complete host ARC
  library; sdk/hbmres.cpp swaps the menu's RLYT/RLAN/RFNT/TPL files and home.csv to host byte order on first use.
- Enter or the pad's Back opens it; the mouse is the Wii Remote pointer, left click = A. Verified by the user
  (open, Close with the mouse). NICECRASH_NOHBM=1 switches it off.
- Sound effects: sdk/hbmsnd.cpp converts HomeButtonSe.brsar (RSAR info/symbols, RSEQ, RBNK + ADPCM wave infos) in
  place; the library's own sequence player plays them through the AX mixer (OS message queues added in
  sdk/thread.cpp). Heard by the user. NICECRASH_NOHBMSOUND=1 silences them.
- Open: pad pointer (right stick), "Wii Menu" = quit to desktop on PC, remote speaker sounds (SpeakerSe.arc).

## Next pin bump (noted 2026-11-15; DONE 2026-11-16 at 835b0f847, see "Pin 835b0f847" below)
- Decomp data tables now `#include "dumpdata/<label>.inc"` (crc.cpp, collisionsound.cpp, unk_80116BD4.c, OSUtf.c,
  OSFont.c; handoff/DUMPDATA_2026-11-15.md): run the decomp's tools/datagen.py on the player's main.dol into a port
  include dir before compiling (values are already native, no swap). Fits the approved "game data only from the
  player's dump" build plan.
- Coordinator 2026-11-16: drop alias `__ZN8AIDriverC1Ev -> ___ct__8AIDriverFv` (real member, 1ef2a5d75); keep/add
  `___ct__12LineFollowerFv -> __ZN12LineFollowerC1Ev`; aicar LineFollower dtors resolve by name (d2da99142);
  collvol.h is the single CollVolume declaration (08ce66df3); BINK_BORROW takes the C branch (no __MWERKS__).
  Read handoff/PORT_ALIASES_2026-11-16.md: drop aliases for everything converted at source, keep the listed ones.
- Drop patches/arity-loading: fn_80011280 has its 6-argument prototype in the decomp (5e98b372c), art handles are
  `gArtSet*` (include/game/gart.h, dashhelper.h). Verify loading / DashHelper / overlay layout build and draw.
- Narrow returns: the decomp fixed most from the definition side (retwidth now lists ~18); keep the prep pass.
- Drop patches/data-pools (uistyle) and the UICustom::Slot64 arity patch: fixed in the decomp (1c6951de4, e5e14139c).
- Expect renames (widget/collision vtables, Bink RAD names, CarSound): bridges are re-derived from symbols.txt.
- ARC: the decomp's matched SDK arc.c (libs/msc/src/RVL_SDK/arc) is complete (the partial copies are an unlinked
  duplicate in the Bink file). Could replace sdk/arc.cpp via sdkbuild if ARCInitHandle's header/table swap moves to
  a small pre-step.

## Tutorial race bring-up (2026-11-15, decomp pin dc71f8797)
- Reaches the first Tutorial instruction screen ("Drive: 2 Gas, 1 Brake/Reverse",
  docs/screenshots/tutorial_first_screen.png); the track behind it is still black.
- 85eb6e7 (pin 7712ddb18): the race runs: countdown, HUD, timer, "Try Again", restart, no crash in 400 s
  (docs/screenshots/tutorial_countdown.png, tutorial_race_hud.png, tutorial_try_again.png). The NaN physics was
  `f64 sqrt(f32)` (x86 passes float and double differently). The 3D scene renders wrong (stretched wood
  textures): next.
- New bug classes, each handled by a prep pass so the whole source is covered: libm prototypes with float
  parameters (libm-double-params), bitfield order (msb-bitfields: MWCC packs from the MSB), structs passed by value
  to pointer parameters (byvalref.py), inline members other units call (runtime/weak_inlines.cpp).
- NICECRASH_FPTRAP=<retrace>: logs each instruction that produces a NaN, with its stack (log and continue).
- Fix classes met so far (all in patches/ or tools/gametrial/aliases.txt; reported to the decomp):
  vtable views missing the destructor slot (two host slots), same-function-different-name aliases, struct-return
  ABI (callee pops a hidden pointer on i386), int/float parameter order incl. variadic (regorder), decomp structs
  smaller than retail (Racer, TrackSample, lbl_804DB468), hand-written LE->BE swaps, renamed data labels.
- To do: XInputGetState on absent pads enumerates devices every poll (slow): cache absent pads and re-probe every
  few seconds. DirectInput pads (user request 2026-11-15): add via Windows raw input/DirectInput, no downloads.

## 3D track rendering (2026-11-16, commits 139e9f3, 6259c94)
- **Run now:** the Tutorial race draws the 3D scene: textured terrain lit by the real lightmap, the truck (Boulder)
  whole, trees and grass, HUD and minimap, at 60 fps (1000 retraces in 16 s; was 111 s before batching).
  docs/screenshots/tutorial_3d_truck.png (git-ignored, local).
- **Vertex array byte order:** model files (.mod) carry GX-ready big-endian arrays (their CPU header fields are
  little-endian and swapped by the Wii); arrays the game builds on the CPU (heightfield terrain, water, glare)
  are host order. sdk/gxrender.cpp decides per draw from the float positions (plausible in one order only),
  cached per array; host-order RGBA8 colours are word-reversed. NICECRASH_ARRAYBE/ARRAYLE force one.
- **CPU-read model vertices** (patches/model-cpu-vertices): skinned, morphing and bone-delta surfaces (drsurf
  Skin2, morph loops, wind sway) read the big-endian model floats natively; converted to host order at load.
- **Narrow returns** (tools/gametrial/retwidth.py, 128 declarations): `s32 f()` declared for a `u8 f()`
  definition reads garbage above AL on x86 (MWCC leaves the value extended in r3). texture.cpp's u8 priority
  getters declared s32 in model.cpp made priorities 0xFF32, which overran the model draw bins and wiped the
  draw queue (no models drawn at all).
- **Display lists:** GXBeginDisplayList/GXEndDisplayList capture into the list memory; GXFlush writes the
  pending (dirty) state first, as the Wii's does (GXEndDisplayList -> GXGetCPUFifo -> GXFlush), so the
  vertex-format lists drsurf builds at load set the vertex descriptor.
- **FIFO interpreter:** draw-done/token callbacks no longer re-enter the flush; parse a stable copy; keep a
  command cut off at the end; overflow-safe display list bounds; indexed XF loads (0x20-0x38).
- **EFB -> texture copies:** host texture at window resolution plus the GX-tiled RAM copy (drtex blends some on
  the CPU); clears cover the copied rectangle only. Sky env map, lightmap (swlmap), reflection and shadow mask.
  SDK getters GXGetTexObjData / GXGetTlutObjNumEntries / GXInitTexObjFilter were stubs (copies went to 0).
- **Batching:** draws with unchanged BP state share one vertex-array draw; textures checksummed once per frame;
  TEV programs found by a numeric hash.
- Debug switches: NICECRASH_COPYLOG / COPYDUMP / NOCOPYRAM / NOCOPYTEX / NOEFBCOPY, SKIPTEX=<addr,...>,
  DRAWMAX=<n>, DLLOG=<n>, BIGLOG=<n>, IDXLOG=<n>.
- **Fixed 2026-11-16 (e7e8749):** the stretched surfaces were triangles reaching behind the camera (the
  renderer took |w|; vertices now go to GL as homogeneous EFB coordinates with the signed w, so GL clips them).
  The sky was there all along behind the smear. Blending gained PE_CMODE1 constant destination alpha, subtract,
  logic ops and formats without alpha (dst alpha = 1, copied alpha = 0xFF): the truck paint and foliage colours
  come back, and the black vignette and the mirrored font sheet are gone. NICECRASH_BLENDAB=1/2/4 switches
  dst alpha off / alpha always on / logic ops off for A/B checks.
- Left: a jagged oval iris on the "Try Again" transition (probably the real wipe at nearest sampling; check
  against Dolphin), and one black frame at the race restart (a transition).

## Renderer design notes (enhancement plan, coordinator 2026-11-15; handoff/port_refs/ENHANCE_MY_GAME_2026-11-15.md)
- Keep room in the GX-to-host renderer (sdk/gxrender.cpp) for: internal resolution scale above 480p (EFB as an
  offscreen target sized by a scale factor; EFB copies/peeks must scale coordinates), MSAA 2x/4x/8x (multisampled
  EFB target resolved on display/texture copies), FXAA/SMAA post pass, anisotropic filtering (per-sampler setting).
- 2D menus/HUD/fonts and truck paint/decals/tires: texture replace-by-hash (Dolphin custom-texture format) plus the
  replacement-video hook for the intro; settings keys shared with the launcher (enhanced_assets, upscale_model,
  upscale_scale).

## DirectInput controllers (2026-11-16)

- `sdk/input.cpp`: pads come from XInput and DirectInput (`dinput8.dll`, loaded at run time; GUIDs and the joystick
  data format are spelled out, so no extra import libraries). Slots 0-3 = connected XInput pads first, then
  DirectInput game controllers that are not XInput devices (device path without `IG_`). Each slot drives remote
  n+1 with the existing pad mapping (a DirectInput pad is read as an XInput one: POV hat = D-pad, X/Y = left stick,
  Z/Rz = right stick).
- Default DirectInput buttons (0-based) for A B X Y LB RB LT RT Back Start: `1,2,0,3,4,5,6,7,8,9` (Logitech
  D mode, DualShock 4, most generic pads). `NICECRASH_DIBUTTONS="..."` remaps; `NICECRASH_NODINPUT=1` turns it off.
- Pad discovery takes 300-770 ms on this PC (enumeration and absent-pad XInput probes), so a pad thread rescans
  about once a second and polls every ~2 ms; the game thread only copies cached states (this also covers the
  old "cache absent XInput pads" item). Rumble: XInput pads only.
- Not tested with a real DirectInput pad (none attached here); keyboard and scripted input checked.

## Pin 835b0f847 (2026-11-16, a6ef08d)
- 396 decomp commits newer; all 362 units compile; stubs 323 -> 111 functions. Title, Tutorial and race run.
- Dropped patches (fixed in the decomp): arity-loading, trailer-tmtx, arc-host. AIDriver alias dropped.
- New port-side fixes: prep rule hw-regs-extern (OSHardware/ipcHardware arrays reach C++ units through
  revolution/OS.h); patches gx-wgpipe-header (the SDK's WGPIPE = host FIFO in C++: kernel.cpp now uses the SDK's
  GX inlines), sdk-header-exit, world-anon-extern, xlobj-vec3-typedef; trial.py adds the BTE header folders
  (-idirafter, as MWCC's -ir) and configure.py's per-unit -D flags (rjoy, sysconfig); C units allow implicit
  declarations. linkagefix.py also fixes the earlier declaration when the later one is already extern "C"
  (rebuild linkage_fix.txt from empty after a pin bump: its entries are line numbers).
- runtime/weak_inlines.cpp: Spot::From, GameUI vf58-vf68/vfF8/vfFC, zone Sound::Active/Play (checked against
  retail bytes). Priority list for the decomp sent to the coordinator (collision-shape dtors, GameUI/Spot shared
  headers, 119 data labels the port still reads from the DOL).
- Left: sdk_mp3 (TMCCMP3*, MP3_Delete: SD-card music) is not in the port's SDK build yet.

## Race flicker and speed (2026-11-16, 6014084, a05d131, 94982af)
- **Flicker fixed:** every third race frame was black: the retrace presented while the game's TEV program and
  logic op were still bound. Present() now ends the batch and turns logic op off first.
- **Speed: 20 -> 30 fps steady in the race** (title and menus 60). EFB->texture copies run on the GPU (conversion
  shader; RAM image read back through a PBO one frame later; depth copies and NICECRASH_CPUCOPY=1 stay on the
  CPU); indexed batches with packed vertices; array byte order judged once per frame; renderer getenv calls
  cached (sdk/env.h); port runtime/sdk at -O2; unchanged pictures not presented again. The jagged oval on the
  Tutorial instruction screen came from the CPU copy path and is gone.
- **Where it stands:** a race frame is ~26k GX draws, ~2.2k GL batches, ~160k vertices: 15.5-17 ms of work, and
  even 16 ms frames take two retraces, so 60 fps needs roughly 12-13 ms. The game's own code is ~1 ms; the rest
  is the CPU vertex decode/transform/texgen (gxr_draw) and the driver. Next step for 60: vertex transform and
  texgen in the vertex shader (upload decoded positions + matrix indices, XF matrices as uniforms) and a
  specialised vertex decoder per vertex format.
- Tools: NICECRASH_FRAMETIME=1 (work per display frame vs the 16.7/33.3 ms budgets, draws/state applies/GL
  batches per frame; =2 one line per frame), NICECRASH_PROF=<start s>:<seconds> (sampling profiler, per thread;
  NICECRASH_PROFLINES=<function> by source line), NICECRASH_NOVSYNC, NICECRASH_PRESENTALL, NICECRASH_FLUSHDIRTY.
  Do not measure fps with NICECRASH_LUMLOG on: it reads the whole frame back at every presentation.

## 60 fps (2026-11-16)
- **Every screen now runs at 60 fps** (title, menus, Tutorial screens, race: 300 frames per 300 retraces; the race
  timer counts real seconds). The race had been held at 30 by the port's own pacing, not by work: the first
  GXFlush after a display copy waited for the retrace, which could land in the middle of the next frame.
  Pacing now sits in GXCopyDisp (sdk/vi.cpp, an SDK host override): a second display copy in one retrace waits
  for the next; a frame that already waited is not held back. NICECRASH_FLUSHPACE=1 = the old pacing,
  NICECRASH_NOPACE=1 = none (title/menus then run ~100 frames a retrace).
- GPU copies' RAM images are written at draw done (PE finish, GXDrawDone/GXWaitDrawDone) as on the Wii: at 60 fps
  the game read a copy back with the CPU before the one-frame-late write, and the truck lost its paint.
- Re-pinned to 3d609449a (64eabca): shape vtables and Spot from source, world/xlobj patches dropped; data labels
  read from the DOL 119 -> 44.
- To do (port side, coordinator 2026-11-16): MSL's __float_max/__float_epsilon (libs/msc/src/MSL/float.c) and
  _current_locale (locale.c, 0x48 bytes at 0x802FE850) still come from the DOL: compile those two MSL files into
  the runtime or define host equivalents (MSL __Locale layout). The next pin should also drop carbody's 20,
  chalpath's 7 and physcam's 7 DOL labels (7d065634a, afb4d5d32, ee8171f80).
## Launcher and settings core (2026-11-15, UI handoff steps 1 and 7)
- `lib/settings.{h,cpp}`: one `%LOCALAPPDATA%\NiceCrash\settings.ini` (sections display, graphics, audio, controls,
  game, launcher; every key and default from NICE_CRASH_UI_DESIGN.md section 5). Only changed values are stored, so a
  moved default reaches everyone who never touched it. Comments and unknown keys survive rewrites; writes are atomic
  (temp + MoveFileEx) and debounced 300 ms; per-prefix change callbacks; `Settings_NeedsRestart`.
  `NICECRASH_<SECTION>_<KEY>` env vars override (plus `NICECRASH_ASPECT`, `NICECRASH_ERROR_LOG`). Builds 32- and
  64-bit. The game doesn't read it yet (sdk/ is another session's): the launcher passes `NICECRASH_ASPECT`.
- `launcher.error_log` defaults to on until `NICECRASH_KNOWN_WORKING_RELEASE` (lib/project.h) flips to 1.
- `build/NiceCrash.exe` is now the launcher (host/src/launcher/, GDI+, Windows subsystem, per-monitor DPI aware);
  the phase-0 viewer moved to host/src/viewer.cpp behind `--viewer` and its old flags. Screens: Home (status rows,
  crash row, PLAY becomes the fix), disc picker (searches Downloads/Desktop/Documents, Browse, drag and drop),
  first-run checklist (drives import.exe; builds with `python -I tools/gametrial/link.py` when the game exe is
  missing or on Rebuild), Settings (Game files, Display incl. aspect 4:3 / 16:9 / native, Graphics, Audio, Controls,
  Language + game rows, Builds, Logs with "Save error logs", About). Keyboard, mouse and XInput.
- PLAY: flushes settings, starts NiceCrashGame.exe with `NICECRASH_ASPECT`, `NICECRASH_LAUNCHED=1`,
  `NICECRASH_ERROR_LOG`; with error logs on the game's stderr goes to logs\nicecrash_log.txt (rotated .1-.4). The
  launcher hides (close_on_play=1) or minimises, records the run in logs\runs.tsv, and shows a crash row next time.
- `LocateDump`/`DumpGameId` moved into lib/dumpcheck for the importer and launcher.
- Fonts: Bahnschrift / Segoe UI / Cascadia Mono (Windows) until Barlow, Barlow Condensed and JetBrains Mono (OFL) are
  in assets/fonts; the launcher loads any .ttf there first.
- Reserved for "Enhance my game" (TC/user, handoff/port_refs/ENHANCE_MY_GAME_2026-11-15.md, a later milestone):
  keys `graphics.enhanced_assets` (0), `graphics.upscale_model` (realesrgan), `graphics.upscale_scale` (2), and an
  "Enhance my game" section at the bottom of Settings > Graphics with a disabled "Enhance…" button tagged Later.
  Its scope (spec "Menus and trucks"): intro video plus menu/HUD/font and truck paint/decal/tire textures by hash;
  edge jaggies stay with the renderer settings, and the screen says so.
  Still to come: model/scale picker, checklist with Cancel, disk space, "Remove enhanced files", the game's
  replacement-video and texture-by-hash hooks. Check the Real-ESRGAN / Real-CUGAN / RIFE ncnn-vulkan licences
  before bundling anything.
- Design 9 additions in the launcher: a free-space check before a build (about 1.5 GB; a build is about 1 GB of
  objects, zig cache and exe) and, on the last first-run step, "Desktop shortcut" / "Start menu entry" checkboxes
  (both on, offered only for shortcuts that don't exist yet, made on PLAY or Home; NICECRASH_SHORTCUT_DIR for tests).
  `graphics.enhanced_assets` is a restart setting, as in the design. The game build's datagen step needs nothing
  from the launcher: trial.py runs prep.py, which reads NICECRASH_DOL (the launcher passes it).
- Wordmark: the user picked "C · Speed stack" (design section 2). ui.cpp Wordmark() draws it on Home as the
  design session specified: tilt-blue speed bars, gold NICE, then CRASH with a shadow, a 4-step blue extrusion, a dark
  outline, a white-to-gold face and a top shine, plus the gold underbar and star. The emblem is now 360 px from y 58,
  with the wordmark 350 px wide below it. Text paths use winding fill so overlapping glyph contours don't leave holes.
- Logs page: each run whose log still exists has an Open link (the newest maps to nicecrash_log.txt, older ones to
  .1-.4). "Save report" writes %LOCALAPPDATA%\NiceCrash\reports\report_<date>\ (report.txt, the logs, settings.ini,
  each with the home path and user name removed), opens it, and sends nothing (design 9 bug report). "Copy report"
  stays. Builds page: disk use of the build folder, measured once in the background. Hints switch to pad glyphs
  (LB/RB, A) after the last press came from the pad.
- Fonts bundled (user's OK, 2026-11-15): assets/fonts has Barlow Condensed (Black Italic, ExtraBold Italic, Bold),
  Barlow (Medium, SemiBold, Bold) and JetBrains Mono Regular, all SIL OFL 1.1, with their OFL texts and a README
  naming each source. The launcher loads them through a GDI+ private collection. Text now renders with plain
  antialiasing: grid fitting squeezed Barlow's spaces at small sizes. NICECRASH_FONTLOG=1 lists the bundled families.
- Home truck run (design 3.2 v11, user's go-ahead): host/src/launcher/truckrun.cpp ports the mockup's script, with its
  constants: build-up to 230 px/s at the knoll, a launch from the real speed, a backflip scaled by speed, a 30 s gap,
  then re-entry and a bounce. The far range, foothill and pines are one 55% shape (a GDI+ Region), the truck sits
  between it and the front hill and is drawn unstretched in wide windows. `display.background_animation`
  (auto = Windows' animation setting, on, off; Display page) also stops the emblem's star ring; off parks the truck at
  x≈300. NICECRASH_TRUCKRUN_T=<s> pre-runs it for --ui-shot stills.
- Launcher rendering cost, 1920x1080: about 75% of a core before (the whole window redrawn 30 times a second), now
  about 2% idle and 6% with the truck running. It redraws only on input and on screens with live progress; Home
  repaints only what moves (truck and dust at 30 fps, the star ring at 10 fps). The still backdrop and the emblem's
  still layers are cached bitmaps, text widths are cached, and drawing outside the repainted area is skipped.
  NICECRASH_FRAMETIME=<file> logs the average partial-frame time.

## Launcher linked to the game; "Enhance my game" for the intro video (2026-11-16)
- Launcher merged into master (3307a53). PLAY works without NICECRASH_UNIMPL=continue (sdk/oslite.cpp: 25 host
  definitions, f89a845); the game's stderr reaches logs/nicecrash_log.txt.
- The game reads settings.ini (fef3de0): window mode (windowed / borderless; "fullscreen" = borderless; Alt+Enter),
  size, monitor, vsync, aspect, show FPS (now on the picture, top left), master volume, mute/pause when unfocused (launched runs),
  rumble, deadzone, invert steering. Not wired yet: resolution, frame_rate, internal_scale, msaa, texture_filter,
  bloom, music/sfx volumes, remote speaker, audio device, steer source/curve/tilt sensitivity, skip_intro,
  language, screenshot key, menu_on_tab.
- Enhance my game, intro video (fcba4c4): see the commit. Without an AI upscaler the frames are scaled with
  Windows' high-quality cubic filter (smoother, not sharper); Real-ESRGAN ncnn-vulkan plugs in at
  build/tools/realesrgan/realesrgan-ncnn-vulkan.exe (enhance.exe --upscaler) once the user approves the download
  and its licence is checked. Credits (credits.bik) and textures by hash are next.
- Real-ESRGAN (user-approved download 2026-11-16: official xinntao/Real-ESRGAN v0.2.5.0 Windows build, 45,474,481
  bytes, BSD-3-Clause models + MIT realesrgan-ncnn-vulkan) in build/tools/realesrgan/ (git-ignored). Full intro with
  realesrgan-x4plus at 2x: 27 minutes on the RTX 3090, 96 MB, plays in the game (1381b2b). Copies for the user:
  Videos\Nice Crash\Excite Truck intro - original (640x448).mp4 and ... - AI upscaled Real-ESRGAN (1280x896).mp4
  (video only, no sound).

## Texture packs (2026-11-16, c680436) and next launcher step
- Texture packs: Dolphin-compatible names (XXH64, palette ranges, "_m", "_$" wildcard); replacements under
  %LOCALAPPDATA%\NiceCrash\textures\REXE01\ when enhanced files are on (any size, mipmapped; shaders keep the Wii
  size); NICECRASH_TEXPACK_DUMP=1 dumps PNGs to ...\dump\textures\REXE01\. Verified with a Real-ESRGAN 4x race
  ground. To do for real packs: background loading, BC7 compression, DDS, a launcher page, "Enhance" for textures.
- Keyboard (ba0823d, 28f0303): 2 or / = 2, 1 or . = 1, WASD/arrows = directions (A/D steer, W turbo), Space = A.
- Next: disc images in the launcher (ISO/RVZ/WIA/WBFS/CISO/GCZ via decomp-toolkit's `dtk vfs`, verify REXE01 +
  main.dol SHA-1, extract to %LOCALAPPDATA%\NiceCrash\disc\, no-op on the same image); needs the user's image to test.

## Disc images in the launcher (2026-11-16)
- Disc screen: "Disc image..." (.iso .rvz .wia .wbfs .ciso .gcz .nfs, also by drag and drop) next to "Folder...".
  tasks::InspectDump reads an image with decomp-toolkit's `dtk vfs` (nod: formats and the encrypted Wii partition;
  the launcher looks for tools\dtk\dtk.exe next to itself, else the matching repo's build\tools\dtk.exe): game ID
  from sys/boot.bin first (Europe REXP01 / Japan REXJ01 / other games rejected in <1 s with a reason, nothing
  extracted), then sys and files (--no-decompress) into %LOCALAPPDATA%\NiceCrash\disc\DATA\ (554 MB, ~2 s); the
  same image again (path, size, date in disc\image.txt) is a no-op (16 ms). The importer then reads that folder.
- Checked with the user's images: USA ISO ready (main.dol e51685814..., importer 114 sets / 8138 resources, the
  game runs from it), Europe and Japan RVZ "not supported" with the region named.
- dtk quirk: the three vc.cfg files (5, 6 and 6 bytes on the disc, checked with `dtk vfs ls`; nothing reads them) come
  out empty from `vfs cp`, alone as well as in a whole folder (dtk 1.8.3). Every empty file after an extraction is
  written to the launcher log ("is empty here..." for these three, "is empty after unpacking" for any other), never
  shown to the player; not reported upstream.
- For a player release: ship dtk.exe (MIT OR Apache-2.0) with its licence under tools\dtk\.
- `NiceCrash.exe --judge <folder or image>` prints the launcher's verdict (tests).

## 2026-11-17: port fixes moved into the decomp (pin 86f7f4d39)
- The decomp now carries PC-only branches (`#ifndef __MWERKS__`, or byteswap.h's `__MWERKS__ ||
  GAME_FILE_DATA_NEEDS_SWAP`) for what these port patches did; the patch files are gone: host-stack, gx-stores,
  dsp-adpcm-header, model-cpu-vertices, asm, sdk-header-exit. swap-detect keeps only the deity robustness hunk
  (the model, faninfo, idealres, uiwidget Slot8C, gndtex, playcar and cammgr/xlobj struct-return hunks are upstream).
  The notes above that name those patches describe history.
- Still port-side by design: debug-log, gx-wgpipe-header (needs port_fifo.h), hbm-msc-asm, hbm-portability,
  homebtn-gate, host-allocator, movie-hook, pad-stick-menus, swap-detect (deity).
- 363/363 units, link OK, stubs 85 functions / 3 data; title, race, Tutorial Exit, Options and the sound mix checked.
