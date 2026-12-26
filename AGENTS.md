# AGENTS.md

Instructions for anyone, human or agent, changing this core. Read the
section that covers the code you touch before touching it.

## MSVC C89, gradually

The core is rewritten into C89 that MSVC compiles, a piece at a time, as
code is touched. No big-bang rewrite: each change leaves the code it
touches closer, and never adds C++ that was not there.

- **New files are C89.** `.c` files, test harnesses and tools included:
  declarations at the top of a block, `/* */` comments, no designated
  initializers, compound literals, VLAs or `//`.
- **Code touched in C++ files is written C89-shaped.** A struct and
  functions in place of a class, a switch on a kind in place of a
  virtual call, an explicit init and free in place of a constructor and
  destructor, no exceptions and no RTTI. Its codegen is checked to be
  faster than the C++ form, or at worst neutral.
- **A class that loses its virtual functions can move inside the
  object.** Once a base has no vtable, the compiler may place another,
  still polymorphic base first, so the base no longer starts at the
  object's address (`JitBase` sits 0x178 bytes into `Jit64`). A pointer
  baked into emitted code, or passed through `void*` or `u64`, is cast to
  the base type first (`static_cast<JitBase*>(this)`); a raw `this` there
  makes the callee read the wrong bytes.
- **The STL goes, all of it.** Not only in code a change touches: it
  is taken out subsystem by subsystem, the code that runs during play
  first. `std::vector`, `std::function`, `std::array`, `std::string`,
  the maps and sets and the rest give way to their C89 forms: fixed
  arrays where a bound is known, a
  pointer, count and capacity grown by doubling and kept where it is
  not, a function pointer and context in place of a callable, and a
  tagged record in place of a captured lambda. A list that is cleared
  keeps its storage, so play stops allocating once it has grown.
- **Formatting is printf.** Logs (`ERROR_LOG` and the rest), alerts
  (`PanicAlert`, `PanicYesNo`, ...) and assertions (`ASSERT_MSG`) take
  printf formats that the compiler checks; 64-bit values go through
  `PRIu64`/`PRIx64` with a `(u64)` cast, since `long` differs between
  platforms. Text is built into a stack buffer with `snprintf`, or with
  `StringFromFormat` where an API wants a `std::string`. fmt is gone and
  does not come back.
- **Frames stay small.** A function's stack frame is 4 KiB at most.
- **A file with no C++ left becomes a `.c` file.** Its header keeps
  `extern "C"` guards while C++ still includes it.
  In `Makefile.common` it moves to a `SOURCES_C` list, in the same
  platform's block.
- **A `std::string` that becomes a `const char*` loses `==`.** Every
  `==` and `!=` on the variable, and on whatever it is passed to, turns
  into a `strcmp`; a comparison left behind compiles and compares
  addresses, never matching. Grep the variable's name through the whole
  function after converting it.
- **Warnings are read, not only errors.** After a build, the logs of all
  three platforms are searched for warnings in the files the change
  touched; `-Waddress`, `-Wstring-compare` and `-Wformat-truncation`
  are bugs, and the build that shows them is not gated.

## Threads, waits and pacing

The model is parallel-ps2's: the frontend owns the pace, threads hand
work over through atomics and eventcounts, and nothing waits on a clock.

- **The frontend owns pacing.** One field per `retro_run`, run on the
  input polled in it. No wall clock decides emulated progress, how long
  a thread works, or when it stops: no time slices, no deadlines, no
  frame budgets. Background work that used to run every so many
  milliseconds counts frames (`Common/FrameClock.h`) instead.
- **One field per `retro_run`, through the frame gate.** The CPU thread
  parks at the end of each field until `retro_run` grants the next
  (`core_run_field`), so between two runs it runs nothing; a field still
  running is never granted twice. A request that stops the CPU thread
  (pause, savestate, shutdown, a CPU-thread job) kicks it out of the gate
  (`FrameGateKick`), where it stops as a break at the field's end would,
  and owes the gate a wait before it runs on. Fields before the CPU
  thread reaches its run loop are boot work and are not gated. No
  per-frame pause and resume of the CPU thread.
- **No timed waits.** A thread waits for work, a field or a request on
  an eventcount, with no timeout. The one bound is the wedge guard: the
  frontend's thread waits at most `FIELD_WEDGE_US` (one second) with
  nothing at all arriving, so a wedged CPU or GPU thread degrades to
  repeated frames and not to a frozen frontend. A disc read, a compile
  or a slow field never reaches it, and it is never a pace.
- **Events where there is work.** An emulated-time event fires where
  something happens, not on every tick, line or half-line to count it:
  the VI event runs only on half-lines with work (a field's edges, the
  SI poll, an interrupt's line) and counts the ones between when it
  fires. Whatever reads or changes that state between events (a register
  read or write, a savestate) catches it up first, so it sees what an
  event per half-line would have left; a savestate leaves the event as
  the old layout had it, so states load in either build.
- **Stop by request, not by polling.** A thread is parked, interrupted
  or quit by setting a flag and notifying it (`InterruptGpuLoop`,
  `GpuThreadPark`), never by a loop that comes up for air every few
  milliseconds to look.
- **Park, never spin.** An idle thread parks on its eventcount with the
  two-check protocol: check, prepare the wait, check again, then commit
  or cancel. Busy-spinning a thread, or an emulated-time event whose job
  is to let a thread sleep, is a defect. Finite polling before parking
  is a latency policy, and needs numbers that show it pays.
- **No locks.** Work is handed over through atomics, SPSC rings and
  eventcounts. A mutex added to fix a race is the wrong fix: give the
  state one owner.
- **The CPU thread owns the machine.** No other thread pauses it and
  stands in for it. Work for it goes in as a job (`core_run_on_cpu_thread`,
  an mpsc stack), a function and context in a node its owner keeps until
  the job is taken, so nothing is allocated: in dual core the CPU thread leaves the run loop at the
  slice's end, or the frame gate, for it (`CPU::State::RunJobs`); in
  single core it takes the jobs as its next frame starts. A caller that
  needs the result waits on an eventcount, and never from a thread the
  CPU thread waits for. Jobs left at shutdown are dropped and their
  waiters let go.
- **The CP fetches ahead.** In dual core the GPU thread takes a FIFO
  block only as it runs it, while the console's CP has read it in long
  before. Before the CPU reads the read pointer or the distance with a
  last block or less left, it waits on an eventcount until the GPU has
  taken it or cannot (`WaitForGpuToTakeFifo`), whether or not the GPU
  loop is running yet: a game that saves its FIFO there and puts it
  back later would otherwise have that block run twice.
- **The GPU loop is `GpuLoop.c`.** It runs a step when signalled and
  parks on an eventcount when a step after the last signal found
  nothing. It takes what is in the FIFO in one piece, short of where a
  block at a time would have stopped or changed what the CP reports
  (the breakpoint, a watermark crossed). The CPU thread does not wake
  it for every gather pipe block: a block signals once a kilobyte is
  waiting, and anything that waits for the GPU or asks it something
  signals what is left first, as does every sixteenth slice of the CPU's
  time. A new path that waits for the GPU signals before it waits.

## No allocations mid-game

After boot, nothing the core does in play touches the heap, on any
thread: not `retro_run`, not the CPU or GPU thread, not the compile
workers. The gate's allocation pass holds this at 0 on the main thread
and 0 on the workers (`Tools/stutter/baseline.txt`), and a single new
allocation fails it.

- **Make it at boot.** Storage play needs is made before the first
  frame: sized for the worst case where the bound is known, or grown
  during boot. A thread that starts at boot makes what it will use
  then (`shader_arena_prepare`), not on its first piece of work.
- **Keep what is freed.** Objects made and destroyed in play come from
  a pool (`Common/ObjectPool.h`); shader text and blobs from the
  thread's stash (`VideoCommon/ShaderArena.c`); a list that is cleared
  keeps its storage.
- **Queues are `retro_deque`s or lists through their links.** A FIFO
  is a `RETRO_DEQUE_DEFINE` from libretro-common, made with its owner
  and kept for its life; `Common/RetroDeque.h` has the shared u32 and
  u8 queues and `DO_RETRO_DEQUE`, which writes a queue's state exactly
  as a `std::deque`'s was. Nodes that already carry an `mpsc_stack`
  link are appended in order through it, not copied into a container.
  The macro splits its arguments on commas, so an element type such as
  `std::array<u8, 32>` is given a typedef first. A queue of owning
  pointers frees what is left in its owner's destructor.
- **Fixed bounds where the hardware gives one.** A per-frame list with a
  natural bound is a fixed array; past it, the frame stops recording
  rather than allocating (the CPU-access and command-buffer-kick
  lists).
- **Large tables are untouched pages.** Memory that is mostly zero and
  written sparsely comes from `Common::AllocateMemoryPages`, which the
  system zeroes lazily, not `calloc` or a value-initialized vector.
- **No hidden allocators.** `std::string`, `StringFromFormat`, iostream
  parsing, `std::function` captures and growing containers allocate.
  None of them run per frame, per draw or per field; a setting read in
  play is read where config changes, not with `Config::Get` per call.
- **Find it with the tracer.** `Tools/stutter/allocs.c` names each site
  after boot; deepen its stack to find the owner. A site that is
  "one-time" is still a stall at the moment it happens, so it goes too.

## The JIT keeps what it compiled

Code a game pages out and back in is not compiled again. A guest
invalidation (icbi, dcb*) only suspends the blocks it hits: out of the
lookups and the lists by physical address, their code kept, listed by
effective address with a hash of the code they were made from. On Jit64
a suspended block's entry is closed (a jump to the dispatcher) and its
links stay: taking it back writes one jump, not every link, and only
walks the exits to it when one was left unlinked. Before Jit compiles
an address it takes back a suspended block whose code is in RAM again,
placed in the page the address is in now. The code is checked when it
runs, not when it is invalidated, since a game may invalidate before it
loads. Forced invalidations destroy, suspended blocks whose code was
there included. The suspended blocks are bounded (a few
versions per address, a fixed number in all) and their map is made at
boot and never grows.

**A page gets its host mapping when fastmem first faults on it.** The
pages a game maps with its page table are not mapped on the host when
the page table changes or when R is set: `MMU::MapPageForFastmemFault`
maps one from the JIT's fault handler, the access then run again as it
is, not backpatched. A game that swaps pages in and out pays the host a
mapping only for those its code reads or writes through fastmem; each
one is two or more system calls, and far more on Windows than on Linux.
On Windows a single page unmapped keeps its placeholder split
(`MemArenaWin.c`): mapping there again is one call, unmapping one, and
the placeholders are joined only when something larger is mapped over
them or the region is released.

## Zero-copy and borrowed lends

Every change looks for copies to remove in the code it touches, and
every delivery says what it found and removed. A copy that stays has a
reason a reader can see.

- **One owner, the rest borrow.** Data is owned once. Everything else
  takes a pointer and a length for a bounded time, and the borrow ends
  before the owner frees or reuses the memory: a borrowed slice outlives
  every consumer, including the driver call it is passed to.
- **Producers write where the data ends up.** A decoder writes into the
  memory the backend lends for the upload (`AbstractTexture::LendLoad`),
  a driver into the store it will be written to disk from
  (`LinearDiskCache::SingleValue`), a generator into the buffer the
  driver reads. No intermediate buffer, no `std::vector` returned by
  value only to be copied somewhere else.
- **No slurps.** Files are mapped, or read in place through
  libretro-common's filestream/VFS. A file read whole into a fresh
  allocation, to be parsed or compared, is a bug when it could be
  mapped or streamed (`filestream_matches_buf` compares without one).
- **Copies that must stay say why.** Some copies are what keeps the
  emulation correct, and stay, with a comment naming the reason:
  - guest memory the GPU reads later is snapshotted when the GPU thread
    takes it, as the emulated CPU goes on writing it (a texture, a
    vertex buffer, a palette);
  - data a driver or an API hands over only for the length of a call.
- **Measure it.** Bytes copied and allocations made are work results:
  count them where they happen, and say what changed. They are not
  frame-time results until timing shows it.

## Savestates and libretro-common

- **A state an older build saved loads the same.** A value a state
  keeps that a change now computes differently (a texture cache hash,
  say) is taken in its old form too, on its first use after loading,
  and replaced with the new one; the old function stays for that.
  Check it with a state the parent saved, loaded by the candidate.
- **libretro-common comes from upstream as it is.** A file it lacks is
  copied in unchanged from libretro/libretro-common; its files are not
  edited here.
- **No submodules.** Every dependency is in the tree. libusb
  (`Externals/libusb/libusb`, 1.0.29) and hidapi
  (`Externals/hidapi/hidapi-src`) are copies of their upstream commits,
  file for file; an update replaces the whole tree from upstream.
- **JSON is read with libretro-common's rjson.** Files are pulled through
  `rjson_open_user` from a VFS `filestream`, parsed as they stream, with
  no document tree and no wrapper library between rjson and its caller.
- **The Gecko code handler is built in** (`Core/GeckoCodeHandler.c`),
  not read from the system folder. A change to `docs/codehandler.s`
  regenerates the array from the binary `docs/codehandler.ld` links.

## Game Boy content

- **A handheld ROM loaded on its own** (`.gba`, `.gbc`, `.gb`) boots the
  Game Boy Player from its startup disc,
  `system/parallel-gx1/GBPlayer.<disc image>`, the ROM in it. Without the
  disc it runs on mGBA alone (`DolphinLibretro/GBPlayerHLE.c`): no
  GameCube, no hardware context, each `retro_run` one handheld frame in
  XRGB8888 at mGBA's own rate, the game told a Game Boy Player is there
  (rumble). Every libretro entry point checks `gbp_hle_active()` first.
- **One save for the three ways in:** `<save directory>/<ROM name>.srm`,
  as the Game Boy Player and the frontend's mGBA core keep it.

## Contexts come and go mid-game

The frontend may take the graphics context away and give a new one
back at any point of a game: after losing its device
(`VK_ERROR_DEVICE_LOST`), or switching video drivers.

- **Only what is the backend's goes with the context.** Textures,
  pipelines, shaders, native vertex formats and the like are freed in
  `ShutdownShared` and made again on the new context. What is the
  CPU's or the emulated machine's (vertex loaders and their decoders,
  the command processor, FIFO, BP, XF and TMEM state) is set up once,
  when the game starts, and stays until it is unloaded.
- **A pointer into what went is forgotten with it.** A cache or a
  "current" pointer to a backend object is cleared, or marked dirty to
  be looked up again, in the same teardown that frees the object.
- **Check it with a reset.** A change to setup or teardown is run with
  the context taken away and given back on a new device mid-game. Freed
  memory often still reads as it was, so a run that survives proves
  little: look for every pointer the teardown leaves behind.

## The deko3d renderer

`VideoBackends/Deko3D`, built with `HAVE_DEKO3D=1` (`platform=libnx` and
`platform=libounce`, the Switch 2, set it), draws on the Nintendo Switch
through deko3d. It is C: `DKContext.c`
is the queue, the command lists and memory, `DKObjects.c` textures,
shaders and pipelines, `DKGfx.c` the state, draws and pictures, and
`Maxwell*.c` the compiler.

- **Shaders are Vulkan's.** The generators build them for Vulkan's
  bindings and clip space, rslc makes SPIR-V, and the compiler makes that
  a DKSH module. A SPIR-V instruction the generators start to use has to
  be added to `MaxwellFront.c`; a stage it does not know is refused with
  a message, never compiled wrong.
- **No instruction goes in unchecked.** An encoding comes from envytools'
  tables, is read back by the interpreter's own (`Tools/deko3d/gm20b.c`),
  and is run against uam's code by `Tools/deko3d/maxwell_test.sh`.
- **The queue keeps its state.** What one command list bound is bound in
  the next, so only what changes is recorded. Constants go up again after
  a submission, as the ring they are in moves on.
- **Barriers go by stamps.** A texture notes the count of barriers when it
  is drawn into, sampled or copied; one is recorded only if none was since.
  Uploads go in a list of their own ahead of the draws, unless the
  texture was used in the list being recorded.
- **The Switch 2 has another compiler.** Its GPU runs other code, which
  uam2's runtime library makes of the same SPIR-V (`spv_drako3d.c`).
- **Its code cache is published.** There the loader may own the mapping
  code runs in. `common_arm64_flush_icache` hands over what was written, so
  code that is written and not flushed never gets there
  (`Tools/switch2jit/switch2jit_test.sh`).
- **The library is the frontend's.** A function of deko3d's that is called
  anew goes in `DKLibrary.h`'s list, weak: without all of them there no
  deko3d context is asked for. The device's origin is the upper left, and
  the viewport is turned over for the shaders' y down.
- **The CPU's cache is by hand.** What the CPU reads back is cached:
  `dkMemBlockFlushCpuCache` comes after the GPU's write and before the
  read, and as the memory is given out.
- **A picture is the frontend's until its sync index comes round.** What
  was handed on is given back only then (`deko_free`'s `held`).
- **It is tested without a console.** `Tools/deko3d/pictures.sh` compares
  pictures with the Vulkan renderer's and `renderer_test.sh` drives what
  pictures do not show, on a stand-in for deko3d (`mock.h`) that draws in
  software, as late as a GPU might, and reports each missing barrier,
  alignment and overrun. A change here passes both; what they cannot show
  is speed, and whether the console agrees.

## Quantization outside emulation

What the console computes is emulated as it computes it: TEV math, EFB
copy formats, the DSP's arithmetic and the like keep their hardware
rounding, and that is accuracy, not this rule. Everything the host adds
around it - mixing and resampling audio, color correction, scaling and
presenting, texture format conversion, custom textures, the GBA screens
- loses no precision the console did not lose. Look for it in the code
you touch, and fix it when you find it.

- **Round, don't floor.** A value cut to fewer bits rounds to the nearest
  step: `(v + 128) >> 8`, not `v >> 8`. A shift floors, which is a DC
  offset in audio and a darker picture in video.
- **Round once, at the end.** A chain of steps (volume, then
  interpolation, then output) keeps its fraction bits until the last one.
- **Widen by replicating bits.** 5 bits become 8 as `(v << 3) | (v >> 2)`,
  so the top level is 255, not 248.
- **Dither when going back to 8 bits after a change.** Color correction,
  gamma or a matrix on an 8-bit picture, written to an 8-bit target,
  bands without it; an unchanged round trip needs none.
- **Intermediates hold at least the inputs' precision.** Linear-light
  math does not pass through an RGBA8 target; audio sums in 32 bits and
  clamps to 16 only where it stores.

## Shader generators build by calls

- **A generator builds its stage through rslc's builder**
  (`VideoCommon/ShaderBuild.h`, `AbstractGfx::CreateShaderFromBuild`), not
  by writing GLSL for a backend to parse. The backend asks rslc for its own
  destination: SPIR-V for Vulkan, DXBC for D3D11, DXIL for D3D12, GLSL for
  OpenGL, MSL for Metal. Resource layouts come from the `sb_*` helpers,
  not from header macros.
- **A stage moved to the builder compiles to the same words.** Before its
  text generator is deleted, the built stage and the old text are compiled
  side by side for Vulkan and D3D and must match word for word.
- **What the device can do goes in the builder's flags**
  (`SHADER_BUILD_SUBGROUP` and the driver-bug flags), set by the backend
  as its text header used to define them.

## Shader compilation and stutter

The target is the console's own behaviour: a game never waits for a
shader. Starting a game for the first time, with no shader cache, must
play the same as a run with a full one. Nobody should be able to see a
shader stutter or a pause. Shader compilation gets better with every
commit, and never worse.

The plan this section enforces, phase by phase, is
`docs/ShaderStutterPlan.md`.

### Invariants

1. **Nothing compiles on the draw path.** After boot, in the default
   compilation mode, no shader, pipeline or program is created on the
   GPU thread, the CPU thread or inside `retro_run`, and nothing there
   waits for a compile. This covers GX pipelines, ubershader pipelines,
   EFB copy, texture reinterpretation, palette conversion and texture
   decoding pipelines, and the shared pipelines. A code path that adds
   one is a bug, even when it only runs the first time a state is seen.
2. **Every draw has a correct pipeline ready.** A draw with no
   specialized pipeline yet uses a pipeline that renders the same
   result: the ubershader, or a utility pipeline built from uniforms. It
   never uses a skipped draw, a placeholder or a guessed approximation.
   Before a key loses a field to a uniform or to dynamic state, show
   that the dynamic version renders the same.
3. **Workers never hold up a draw.** Compile queues are bounded. A full
   queue defers speculative work, and the draw goes ahead with its ready
   pipeline. Finished work is adopted on the thread that owns the cache.
   Shutdown stops the producers, cancels queued work, finishes active
   work and drains results before any device object is destroyed. Parking
   a worker on an eventcount is fine. Busy-spinning one, or waiting on the
   draw path for a free slot, is not.
4. **Shader cache off by default.** The cache is an option for
   low-end machines. It is never what removes a stutter. Invariants 1
   and 2 hold with it off. When it is on:
   - nothing reads or writes the disk on the GPU or CPU thread, or in
     `retro_run`;
   - recorded uids, shader binaries and pipeline driver data collect
     in memory and are written by a worker at shutdown or on pause;
   - cache files live in the frontend's system directory.
5. **Zero-copy in the shader path.** Each shader's words are owned
   once and handed to the driver without a copy.
   - Cache files are memory-mapped, or read in place through
     libretro-common's filestream/VFS. Validated slices go straight to the
     driver (`vkCreatePipelineCache` initial data, program binaries).
   - No slurps, no byte-by-byte copies, no intermediate buffers.
   - A borrowed slice must outlive every consumer, including the driver
     call it is passed to.
   - Shader text and IR are built in fixed or reused storage, with no
     formatted temporaries and no heap allocation during play.
6. **Stable identity.** Keys are uids compared byte for byte:
   - zero the padding before hashing;
   - clear the bits a shader does not read (`ClearUnused*`);
   - include the backend, the target (SPIR-V version, DXBC/DXIL, GLSL
     dialect) and the host config.
   Never key on a pointer or an address. Changing what a key means, even
   when its size stays the same, bumps the cache version in the same
   commit. A corrupt or mismatched cache file is a recoverable miss.

### The gate: every commit, measured

Any commit that touches `Source/Core/VideoCommon`,
`Source/Core/VideoBackends`, the shader generators, rslc, or the cache
and file I/O behind them runs the stutter harness (`Tools/stutter/`) by
hand before delivery. It is not wired into CI. Report the results in the
delivery summary, not in the commit message.

- **Corpus.** Synthetic FIFO logs (`.dff`) generated by the harness to
  cover the pipeline state space: TEV stages, blending and logic ops,
  depth, culling, vertex formats, texgens, EFB copy formats, texture
  formats and palettes. No game names and no disc images, in files,
  comments or messages.
- **Runs.** Each backend that builds on the machine (Vulkan, GL, D3D11,
  D3D12), in four cache states, kept apart deliberately:
  1. cold: no cache at all;
  2. uid recipes only;
  3. everything warm;
  4. loading a savestate into a fresh process.
- **Hard gates.** These don't depend on the machine, so they must not
  get worse:
  - draw-path compiles after boot: must stay 0 in the default mode, by
    kind;
  - draw-path compile waits: must stay 0;
  - distinct pipelines and shaders built per corpus;
  - total emitted shader words and instructions per backend target;
  - heap allocations during play attributed to the core (allocation
    tracer);
  - pictures identical to the reference, with no validation errors.
- **Timed gates.** These compare the commit with its parent on the same
  machine:
  - boot-to-first-frame time;
  - ubershader precompile time;
  - median and maximum per-shader generate+emit time;
  - worker pipeline creation time;
  - `retro_run` p50/p99/max and the count of runs over the frame budget.

  A regression beyond the run-to-run spread blocks the commit.
- **Cold must match warm.** The cold run's p99 and max `retro_run` stay
  within the measured spread of the warm run's. A gap is a stutter to
  fix.
- **Ratchet.** `Tools/stutter/baseline.txt` holds the current numbers.
  A commit that improves a number lowers it in the same commit. Nothing
  ever raises it. A deliberate, justified exception needs its own commit
  and the user's approval.
- **Regression programs.** What a FIFO log can't reach gets a generated
  GameCube program: the FIFO player points the video interface at each
  XFB copy, so a picture the video interface shows from several copies
  needs a program that sets the video interface itself.
  `Tools/stutter/xfbsplit.sh <core>` builds `xfbsplit.c`'s program (a
  picture copied to the XFB in two halves, top red, bottom blue), runs it
  and reads both colours back (`--probe`); it must print PASS. Run it with
  the gate for any change to XFB copies, the texture cache or the
  presenter.
  `Tools/stutter/fpurc.sh <core>` builds `fpurc.c`'s program (floating
  point and paired single instructions with the record bit set, each the
  last use of its result in its block, then fctiw and fctiwz of NaNs and
  ordinary values from doubles and singles, a store of a denormal after a
  change of the floating point mode, and a compare of each result with the
  FPSCR it leaves), runs it on the recompiler
  and on the interpreter and compares the CR, FPRs and conversions each
  saved (`--ram`); it must print PASS. Run it for any change to a
  recompiler's register cache, its interpreter fallback, the analyzer, its
  float to integer conversions or the AArch64 emitter's vector immediates,
  on each recompiler: an AArch64 core runs under an emulator with `CC` and `RUN`
  set as the script says.
  `Tools/stutter/memcard.sh <core>` runs `memcard.c`'s program, which
  reads and writes the memory card in slot A, over several sessions with
  states saved and loaded between and while the slot is empty, and checks
  the card's serial number, its contents and its file; it must print PASS.
  Run it for any change to the memory cards, the EXI channels' savestates
  or where the core keeps its files.
  `Tools/stutter/gbadev.sh <core> [reference core]` runs `gbadev.c`'s two
  programs, a GameCube's and a GBA's, over the link cable and through the
  GB Player, with states in between and one loaded while the player is
  off, and sends a controller every command; it must print PASS. Run it
  for any change to the serial interface, the high speed port or the
  emulated GBA.
  `Tools/stutter/glpictures.sh <core> [reference core]` runs the corpus
  on the OpenGL renderer (`stutter --backend gl`, built with `-DHAVE_EGL`
  on a context of EGL's with no window, Mesa's in software where there
  is no GPU), at two GL versions and on OpenGL ES, with the options that
  reach the rest of the renderer, fails on any error GL keeps of the
  core's calls and compares the pictures with a reference core's. It also
  changes the resolution while the game runs, alone and with another
  option. It must print PASS. Run it for any change to the OpenGL renderer, with the
  parent's core as the reference.
  `Tools/stutter/d3dpictures.sh <core.dll> [reference core.dll]` does
  the same for the Direct3D renderers (`stutter --backend d3d11` and
  `d3d12`, built for Windows with MinGW, `-DHAVE_D3D11` and
  `-DHAVE_D3D12`, run under Wine on its software devices): Direct3D 11 as
  a frontend of each version of the interface hands the device over and
  as one that clears the context after each picture, Direct3D 12 on each
  version of its interface; it must print PASS. Run it for any change to
  either Direct3D renderer or to the code both compile shaders with, with
  the parent's core as the reference.
  `Tools/stutter/hwregs.sh <core> [reference core]` runs `hwregs.c`'s
  random accesses of the processor and audio interfaces, the gather pipe,
  the GPU's FIFO and the video interface on one core and two, the DSP
  interface with ARAM, and the IPC with IOS, and times the decrementer; it must print PASS. Run it for any
  change to those, to the command processor or to the timing, and for the
  FIFO and the video interface the `fifo-dual` and `vi-dual` modes on a
  core built with `-fsanitize=thread` too.
  `Tools/stutter/memmap.sh` changes the BATs and the page table at random
  in `Core/HW/Memmap.c` on its own, and looks at what the host has mapped,
  with its pages and as with larger ones; it must print PASS. Run it for
  any change to that file or to `Common/MemArena*.c`.
  `Tools/stutter/mmu.sh` changes the BATs, the segments and the page table
  at random in `Core/PowerPC/MMU.c` on its own, and checks accesses,
  exceptions, the page table's entries and the host's mappings against a
  translation of its own; it must print PASS. Run it for any change to that
  file.
  `Tools/stutter/jitcache.sh` makes, runs, invalidates and suspends made-up
  blocks at random in `Core/PowerPC/JitCommon/JitCache.c` on its own, and
  checks what is looked up and where the exits go; it must print PASS. Run
  it for any change to that file.
  `Tools/stutter/jit64.sh` compiles made-up blocks of every instruction with
  Jit64, or with JitArm64 for ARM64, for CPUs with and without each feature and
  with each setting, and checks that nothing complains, that no register is left
  locked, that a block compiled again is the same code, and on ARM64 that a
  fault patches the access it is at; it must print PASS. Run it for any change
  to `Core/PowerPC/Jit64`, `Jit64Common` or `JitArm64`: Jit64 on x86-64,
  JitArm64 on ARM64 or with qemu, `CC` and `RUN` set as the script says.
  `Tools/stutter/dspjit.sh` runs made-up programs on the DSP by its recompiler
  and by its interpreter, a block or some thousand cycles at a time, and checks
  that both come to the same registers, stacks, memory, hardware registers and
  exceptions; it must print PASS. Run it for any change to `Core/DSP`, on
  x86-64, where that recompiler is.
  `Tools/stutter/vertexloader.sh` decodes made-up vertices of made-up layouts
  by the generated vertex loader and by the one of C functions, and checks that
  both come to the same; it must print PASS. Run it for any change to
  `VideoCommon`'s `VertexLoader` files, on x86-64 and on ARM64 or with qemu,
  `CC` and `RUN` set as the script says.
  `Tools/stutter/hleucode.sh` runs the DSP HLE's microcodes on made-up
  programs, and checks that each makes the samples and mails it did, that a
  state of it goes on the same, and that programs with anything wrong in them
  end; it must print PASS. Run it for any change to `Core/HW/DSPHLE`, once
  more with the `CFLAGS` for sanitizers that the script gives. Where a change
  is meant to make other samples, `stutter-out/hleucode 1 1 print` prints the
  table of digests for `hleucode.c`.
  `Tools/stutter/discdrive.sh` gives the disc interface and the thread that
  reads the disc made-up commands with made-up discs, and checks that they do
  what they did and when, and that a state of them goes on the same; it must
  print PASS. Run it for any change to `Core/HW/DVD` but `AMMediaboard.c`,
  once more with the `CFLAGS` for each sanitizer that the script gives. Its
  digests are printed by `stutter-out/discdrive 60 1 print`.
  `Tools/stutter/discimage.sh` makes discs up, writes them in every image
  format, as a directory's files and as WADs, and checks that they are read
  back as they were, also through the cache in memory, and that damaged ones
  are read no further than they go; it must print PASS. Run it for any change
  to `DiscIO`, once more with the `CFLAGS` for each sanitizer that the script
  gives. `DIGEST=1 Tools/stutter/discimage.sh 12 1` prints its digest.
  `Tools/stutter/wfs.sh` makes the requests of a title that installs to a USB
  drive, with made-up files, archives and patches, and checks what comes of
  them on the host and in RAM, also of archives with errors in them; it must
  print PASS. Run it for any change to `Core/IOS/WFS`, once more with the
  `CFLAGS` for sanitizers that the script gives. `DIGEST=1
  Tools/stutter/wfs.sh 6 1` prints its digest.
  `Tools/stutter/fifolog.sh <core>` has the core play FIFO logs that are made
  up, in single and in dual core: whole ones, and ones that end within a
  command, have no data or no frames, or write outside the RAM. It must print
  PASS. Run it for any change to `Core/FifoPlayer`, or to `Core/Core.c`.
  `Tools/stutter/interp.sh` runs the interpreter's instructions on made-up
  registers, and checks that a DSI leaves them as they were, the quantized
  loads and stores, the sums with their flags, and that the recompilers'
  constant propagation and division constants give the same; it must print
  PASS. Run it for any change to `Core/PowerPC/Interpreter` or to
  `ConstantPropagation.c` and `DivUtils.c` in `Core/PowerPC/JitCommon`.
  `Tools/stutter/realwm.sh` runs `Core/HW/WiimoteReal` with HID devices
  that are made up: what goes through a real Wii Remote, the slots and the
  pool, and the core going while remotes are found, do not answer or do
  not open; it must print PASS. Run it for any change to that folder or to
  `Core/HW/WiimoteCommon`.
  `Tools/stutter/emuwm.sh` sends the emulated Wii Remote reports as a title
  does, and checks its EEPROM, bus, camera, speaker, extensions and
  savestates; it must print PASS. Run it for any change to
  `Core/HW/WiimoteEmu`, `Core/HW/WiimoteCommon` or
  `InputCommon/ControllerEmu`.
  `Tools/stutter/inputmap.sh` sets ports and controller options as a
  frontend does, in one game and the next, and checks what the core maps,
  offers and reads; it must print PASS. Run it for any change to
  `DolphinLibretro/Input.c` or `InputCommon`, with the core from before it
  as a second argument when the mappings are to stay as they are.
  `Tools/stutter/hlefunc.sh` calls the functions the core emulates, with
  every CPU core: what a game prints, the cheat code handler's and the exit
  to the loader; it must print PASS. Run it for any change to `Core/HLE` or
  to how the CPU cores call it.
  `Tools/stutter/cheats.sh` turns the codes of an INI file on and off as a
  frontend does, with every CPU core: what each Action Replay and Gecko
  code and patch writes, that nothing else does, and the cheat file; it
  must print PASS. Run it for any change to `Core/ActionReplay.c`,
  `Core/ARDecrypt.c`, `Core/CheatCodes.c`, `Core/GeckoCode.c`,
  `Core/PatchEngine.c` or `DolphinLibretro/Cheats.c`.
  `Tools/stutter/frontend.sh <core> [reference core]` does what a frontend
  may do around a game: loads nothing or half of what the Game Boy Player
  takes, a second game after a larger one, changes the discs, saves and
  loads states, and gives the options values by chance, changing them while
  the game runs. With a reference core, the settings they come to and the
  sizes the frontend is told have to be that one's. It must print PASS. Run
  it for any change to `DolphinLibretro/Main.c`, `Boot.c`, `Disks.c`,
  `Settings.c` or `Video.c`.
  `Tools/stutter/races.sh <core>` plays the corpus and a FIFO log in dual
  core with a core built with the thread sanitizer (`make
  SANITIZER=thread TARGET=stutter-out/tsan.so`, which rebuilds everything),
  on the software renderer and Vulkan, changing settings while it runs, and
  fails on any data race in the core's code. Run it for any change to what
  two threads share.

### Measuring honestly

- **Clean runs.** Time on an idle machine, with nothing else building,
  and alternate parent and candidate (ABBA). Timing runs take no
  screenshots, picture hashes, readbacks or GPU query polling; picture
  checks are separate runs. Report medians, p99 and max with frame
  numbers, never a single run.
- **Explain hitches with counters.** Don't diagnose a hitch by how it
  looks. A long frame is a compile only when the compile counters put
  one at that frame. Readbacks, guest CPU work and I/O look the same.
- **Counters cost nothing in release builds.** They exist only in the
  stats build (`make STATS=1`). Each is one atomic add where the event
  happens, read by the harness. No logging, no wall clocks, no extra work.
  Cycle counts use `cpu_features_get_perf_counter()`.
- **Count useful work.** Count new pictures and emulated progress too.
  A run that repeats frames or skips guest work only looks faster.
- **Keep work and time apart.** Fewer compiles, fewer bytes copied and
  fewer allocations are work results. They are not frame-time results
  until timing shows it.

### Rendering cost of what rslc emits

glslang and SPIRV-Cross are gone; rslc emits SPIR-V, DXBC and DXIL
directly. A report that a shader got slower on the GPU is a top-priority
regression. To fix it:

1. Reproduce it in the corpus.
2. Compare the emitted code with what the old toolchain produced.
3. Bring the missing optimization into rslc.
4. Keep a test that pins the result.

Static metrics (words, instructions, branches, samples) are tracked per
corpus. They show the work was removed, not the GPU time.
