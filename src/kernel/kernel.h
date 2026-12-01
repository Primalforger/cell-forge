#pragma once

#include "../debug/trace.h"
#include "../ppu/state.h"
#include "../rsx/draw_pipeline.h"
#include "gcm_frame.h"
#include "vfs.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cellforge::memory {
class MemorySpace;
}

namespace cellforge::spu {
struct SpuState;
class SpuControlRegisters;
}

namespace cellforge::kernel {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s32 = std::int32_t;
using s64 = std::int64_t;

// LV2 syscall numbers surfaced by this milestone (kernel library scaffold).
// Numbers follow the LV2 kernel table (see PS3HEN `lv2/include/lv2/syscall.h`).
enum SyscallId : u32
{
	kSysProcessGetpid             = 1,
	kSysProcessWaitForChild       = 2,
	kSysProcessExit               = 3,
	kSysProcessGetStatus          = 4,
	kSysProcessDetachChild        = 5,  // rpcs3 stub: CELL_OK no-op (DBG)
	kSysProcessGetNumberOfObject  = 12,
	kSysProcessGetId              = 13,
	kSysProcessIsSpuLockLineReservationAddress = 14, // lock-line legal address check
	kSysProcessGetppid            = 18,
	kSysProcessKill               = 19, // rpcs3 stub: CELL_OK no-op (todo)
	kSysProcessSpawn              = 21, // _sys_process_spawn (child from set_spawn_image)
	kSysProcessExitLegacy         = 22, // _sys_process_exit (status, arg2, arg3): alias of 3
	kSysProcessWaitForChild2      = 23, // rpcs3 stub: CELL_OK no-op (DBG)
	kSysProcessGetSdkVersion      = 25,
	kSysProcessExit2              = 26, // _sys_process_exit2: exitspawn host syscall
	kSysProcessGetParamsfo        = 30, // _sys_process_get_paramsfo (title snapshot)
	kSysProcessGetPpuGuid         = 31, // sys_process_get_ppu_guid (identity: the pid)
	kSysPpuThreadCreate           = 41,
	kSysPpuThreadExit             = 42,
	kSysPpuThreadYield            = 43,
	kSysPpuThreadJoin             = 44,
	kSysPpuThreadDetach           = 45,
	kSysPpuThreadGetJoinState     = 46,
	kSysPpuThreadSetPriority      = 47,
	kSysPpuThreadGetPriority      = 48,
	kSysPpuThreadGetStackInformation = 49,
	kSysPpuThreadStop             = 50, // ROOT stub in rpcs3 (existence check)
	kSysPpuThreadRestart          = 51, // ROOT stub in rpcs3 (returns OK)
	kSysPpuThreadCreateDebug      = 52, // DBG: raw create, thread starts stopped
	kSysPpuThreadStart            = 53, // runs a thread created via 52
	kSysPpuThreadAtexitSpawn      = 54, // register a spawn-style atexit hook
	kSysPpuThreadAtexitRegister   = 55, // register an inline atexit hook
	kSysPpuThreadRename           = 56,
	kSysPpuThreadRecoverPageFault = 57,
	kSysPpuThreadGetPageFaultContext = 58,
	kSysPpuThreadAtexitUnregister = 59, // drop hooks matching func+flags
	kSysPpuThreadInitializeTls    = 60, // old-SDK: allocate TLS for the current thread
	kSysPpuThreadDestroyTls       = 61, // old-SDK: free the current thread's TLS
	kSysTraceStop               = 62, // DECR/DEX only: stub (ENOSYS)
	kSysTraceUpdateTopIndex     = 63, // DECR/DEX only: stub (ENOSYS)
	kSysTraceDestroy            = 64, // DECR/DEX only: stub (ENOSYS)
	kSysTraceDrain              = 65, // DECR/DEX only: stub (ENOSYS)
	kSysTraceAttachProcess      = 66, // DECR/DEX only: stub (ENOSYS)
	kSysTraceAllocateBuffer     = 67, // DECR/DEX only: stub (ENOSYS)
	kSysTraceFreeBuffer         = 68, // DECR/DEX only: stub (ENOSYS)
	kSysTraceCreate2            = 69, // DECR/DEX only: stub (ENOSYS)
	kSysDbgPpuExceptionHandler  = 988, // debug PPU exception handler (stub: CELL_OK)
	kSysTimerCreate               = 70,
	kSysTimerDestroy              = 71,
	kSysTimerGetInformation       = 72,
	kSysTimerStart                = 73,
	kSysTimerStop                 = 74,
	kSysTimerConnectEventQueue    = 75,
	kSysTimerDisconnectEventQueue = 76,
	kSysInterruptTagCreate        = 80,
	kSysInterruptTagDestroy       = 81,
	kSysInterruptThreadEstablish  = 84,
	kSysInterruptThreadEoi        = 88,
	kSysInterruptThreadDisestablish = 89,
	kSysLwmutexCreate             = 95,
	kSysLwmutexDestroy            = 96,
	kSysLwmutexLock               = 97,
	kSysLwmutexUnlock             = 98,
	kSysLwmutexTrylock            = 99,
	kSysEventFlagCreate           = 82,
	kSysEventFlagDestroy          = 83,
	kSysEventFlagWait             = 85,
	kSysEventFlagTrywait          = 86,
	kSysEventFlagSet              = 87,
	kSysSemaphoreCreate           = 90,
	kSysSemaphoreDestroy          = 91,
	kSysSemaphoreWait             = 92,
	kSysSemaphoreTrywait          = 93,
	kSysSemaphorePost             = 94,
	kSysSemaphoreGetValue         = 114,
	kSysLwmutexUnlock2            = 117,
	kSysMutexCreate               = 100,
	kSysMutexDestroy              = 101,
	kSysMutexLock                 = 102,
	kSysMutexTrylock              = 103,
	kSysMutexUnlock               = 104,
	kSysCondCreate                = 105,
	kSysCondDestroy               = 106,
	kSysCondWait                  = 107,
	kSysCondSignal                = 108,
	kSysCondSignalAll             = 109,
	kSysCondSignalTo             = 110,
	kSysLwcondCreate             = 111,
	kSysLwcondDestroy            = 112,
	kSysLwcondQueueWait          = 113,
	kSysLwcondSignal             = 115,
	kSysLwcondSignalAll          = 116,
	kSysEventFlagClear           = 118,
	kSysRwlockCreate              = 120,
	kSysRwlockDestroy             = 121,
	kSysRwlockRlock               = 122,
	kSysRwlockTryrlock            = 123,
	kSysRwlockRunlock             = 124,
	kSysRwlockWlock               = 125,
	kSysRwlockTrywlock            = 126,
	kSysRwlockWunlock            = 127,
	kSysEventQueueCreate          = 128,
	kSysEventQueueDestroy         = 129,
	kSysEventQueueReceive         = 130,
	kSysEventQueueTryreceive      = 131,
	kSysEventFlagCancel           = 132,
	kSysEventQueueDrain           = 133,
	kSysEventPortCreate           = 134,
	kSysEventPortDestroy          = 135,
	kSysEventPortConnectLocal     = 136,
	kSysEventPortDisconnect       = 137,
	kSysEventPortSend             = 138,
	kSysEventFlagGet              = 139,
	kSysTimerUsleep               = 141,
	kSysTimerSleep                = 142,
	kSysTimeGetCurrentTime        = 145,
	kSysTimeGetTimebaseFrequency  = 147,
	kSysRawSpuCreateInterruptTag  = 150,
	kSysRawSpuSetIntMask          = 151,
	kSysRawSpuGetIntMask          = 152,
	kSysRawSpuSetIntStat          = 153,
	kSysRawSpuGetIntStat          = 154,
	kSysRawSpuCreate              = 160,
	kSysRawSpuDestroy             = 161,
	kSysRawSpuReadPuintMb         = 163,
	kSysSpuThreadSetArgument      = 166,
	kSysSpuThreadGroupStartOnExit = 167,
	kSysSpu168                    = 168,
	kSysSpuInitialize             = 169,
	kSysRawSpuSetSpuCfg           = 196,
	kSysRawSpuGetSpuCfg           = 197,
	kSysIsolatedSpuCreateInterruptTag = 233,
	kSysIsolatedSpuSetIntMask     = 234,
	kSysIsolatedSpuGetIntMask     = 235,
	kSysIsolatedSpuSetIntStat     = 236,
	kSysIsolatedSpuGetIntStat     = 237,
	kSysIsolatedSpuReadPuintMb    = 240,
	kSysVmMemoryMap               = 300,
	kSysVmUnmap                   = 301,
	kSysVmAppendMemory            = 302,
	kSysVmReturnMemory            = 303,
	kSysVmLock                    = 304,
	kSysVmUnlock                  = 305,
	kSysVmTouch                   = 306,
	kSysVmFlush                   = 307,
	kSysVmInvalidate              = 308,
	kSysVmStore                   = 309,
	kSysVmSync                    = 310,
	kSysVmTest                    = 311,
	kSysVmGetStatistics           = 312,
	kSysVmMemoryMapDifferent      = 313,
kSysMemoryContainerCreate        = 324,
	kSysMemoryContainerDestroy      = 325,
	kSysMmapperAllocateFixedAddress = 326,
	kSysMmapperEnablePageFaultNotification = 327,
	kSysMmapperAllocateSharedMemoryFromContainerExt = 328,
	kSysMmapperFreeSharedMemory     = 329,
	kSysMmapperAllocateAddress      = 330,
	kSysMmapperFreeAddress          = 331,
	kSysMmapperAllocateSharedMemory = 332,
	kSysMmapperSetSharedMemoryFlag  = 333,
	kSysMmapperMapSharedMemory      = 334,
	kSysMmapperUnmapSharedMemory    = 335,
	kSysMmapperChangeAddressAccessRight = 336,
	kSysMmapperSearchAndMap         = 337,
	kSysMmapperGetSharedMemoryAttribute = 338,
	kSysMmapperAllocateSharedMemoryExt = 339,
	kSysMemoryContainerCreate2      = 341, // DBG duplicate of 324
	kSysMemoryContainerDestroy2     = 342, // DBG duplicate of 325
	kSysMemoryContainerGetSize      = 343,
	kSysMemoryBudgetSet             = 344, // NULL_FUNC
	kSysMemoryContainerDestroyParentWithChilds = 345,
	kSysMemoryAllocate              = 348,
	kSysMemoryFree                  = 349,
	kSysMemoryAllocateFromContainer = 350,
	kSysMemoryGetPageAttribute      = 351,
	kSysMemoryGetUserMemorySize     = 352,
	kSysMemoryGetUserMemoryStat     = 353,
	kSysMemoryAllocateColored       = 356, // NULL_FUNC
	kSysMemoryAllocateFromContainerColored = 361, // NULL_FUNC
	kSysMmapperAllocateSharedMemoryFromContainer = 362,
	kSysPrxGetModuleIdByAddress   = 461,
	kSysPrxLoadModuleByFd         = 463,
	kSysPrxLoadModuleOnMemcontainerByFd = 464,
	kSysPrxLoadModuleList         = 465,
	kSysPrxLoadModuleListOnMemcontainer = 466,
	kSysPrxGetPpuGuid             = 467,
	kSysPrxLoadModule             = 480,
	kSysPrxStartModule            = 481,
	kSysPrxStopModule             = 482,
	kSysPrxUnloadModule           = 483,
	kSysPrxGetModuleList          = 494,
	kSysPrxGetModuleInfo          = 495,
	kSysPrxGetModuleIdByName      = 496,
	kSysPrxLoadModuleOnMemcontainer = 497,
	kSysPrxStart                  = 498,
	kSysPrxStop                   = 499,
	kSysConsoleWrite              = 398,
	kSysTtyRead                   = 402,
	kSysTtyWrite                  = 403,
	kSysGameWatchdogStart         = 372, // _sys_game_watchdog_start (system watchdog arm)
	kSysGameWatchdogStop          = 373,
	kSysGameWatchdogClear         = 374,
	kSysGameSetSystemSwVersion    = 375, // ROOT-gated (CELL_ENOSYS without root)
	kSysGameGetSystemSwVersion    = 376,
	kSysGameGetTemperature        = 383, // RPCS3 NULL_FUNC: CELL_OK no-op
	kSysGameBoardStorageRead      = 410, // 16-byte board-storage flash window (read)
	kSysGameBoardStorageWrite     = 411, // 16-byte board-storage flash window (write)
	kSysGameGetRtcStatus          = 412, // writes 0 to the rtc status out-param
	kSysFsTest                    = 800,
	kSysFsOpen                    = 801,
	kSysFsRead                    = 802,
	kSysFsWrite                   = 803,
	kSysFsClose                   = 804,
	kSysFsOpendir                 = 805,
	kSysFsReaddir                 = 806,
	kSysFsClosedir                = 807,
	kSysFsStat                    = 808,
	kSysFsFstat                   = 809,
	kSysFsLink                    = 810,
	kSysFsMkdir                   = 811,
	kSysFsRename                  = 812,
	kSysFsRmdir                   = 813,
	kSysFsUnlink                  = 814,
	kSysFsUtime                   = 815,
	kSysFsAccess                  = 816,
	kSysFsFcntl                   = 817,
	kSysFsLseek                   = 818,
	kSysFsFdatasync               = 819,
	kSysFsFsync                   = 820,
	kSysFsFgetBlockSize           = 821,
	kSysFsGetBlockSize            = 822,
	kSysFsTruncate                = 831,
	kSysFsFtruncate               = 832,
};

// Cell PPE timebase frequency (79.8 MHz), constant on all PS3 hardware.
constexpr u64 kTimebaseFrequency = 79'800'000ull;

// LV2 error codes (RPCS3 `Emu/Cell/ErrorCodes.h`, CellError enum).
constexpr u32 kCellOk       = 0x00000000;
constexpr u32 kCellEagain   = 0x80010001; // resource temporarily unavailable
constexpr u32 kCellEinval   = 0x80010002; // invalid argument
constexpr u32 kCellEnosys   = 0x80010003; // feature not implemented
constexpr u32 kCellEnomem   = 0x80010004; // out of memory / stack space
constexpr u32 kCellEsrch    = 0x80010005; // no such thread/object
constexpr u32 kCellEnoent   = 0x80010006; // file does not exist
constexpr u32 kCellGcmErrorFailure = 0x802100ff; // cellGcmSys generic failure
constexpr u32 kCellGcmErrorInvalidEnum = 0x80210002;
constexpr u32 kCellGcmErrorInvalidValue = 0x80210003;
constexpr u32 kCellGcmErrorInvalidAlignment = 0x80210004;
constexpr u32 kCellEdeadlk  = 0x80010008; // resource (join/lock) would deadlock
constexpr u32 kCellEperm    = 0x80010009; // operation not permitted
constexpr u32 kCellEbusy    = 0x8001000a; // resource is busy
constexpr u32 kCellEtimedout = 0x8001000b; // operation timed out
constexpr u32 kCellEabort    = 0x8001000c; // operation aborted (e.g. watchdog re-arm)
constexpr u32 kCellEfault   = 0x8001000d; // invalid memory access
constexpr u32 kCellEstat    = 0x8001000f; // invalid target state
constexpr u32 kCellEalign   = 0x80010010; // alignment is invalid
constexpr u32 kCellEkresource = 0x80010011; // shortage of kernel resources
constexpr u32 kCellEisdir   = 0x80010012; // target is a directory
constexpr u32 kCellEcanceled = 0x80010013; // operation canceled
constexpr u32 kCellEexist   = 0x80010014; // entry already exists
constexpr u32 kCellEisconn  = 0x80010015; // event port already connected
constexpr u32 kCellEnotconn = 0x80010016; // event port not connected
constexpr u32 kCellErofs    = 0x80010026; // read-only filesystem
constexpr u32 kCellEbadf    = 0x8001002a; // invalid file descriptor
constexpr u32 kCellEmfile   = 0x8001002c; // too many files open
constexpr u32 kCellEnotdir  = 0x8001002e; // not a directory
constexpr u32 kCellEnotempty = 0x80010036; // directory not empty

// sys_prx_* error codes (RPCS3 `CellPrxError` enum, `sys_prx.h`).
constexpr u32 kCellPrxErrorError           = 0x80011001; // generic prx error/misuse
constexpr u32 kCellPrxErrorUnknownModule   = 0x8001112e; // specified prx not found
constexpr u32 kCellPrxErrorAlreadyStarted  = 0x80011133; // prx already started
constexpr u32 kCellPrxErrorNotStarted      = 0x80011134; // prx not started
constexpr u32 kCellPrxErrorAlreadyStopped  = 0x80011135; // prx already stopped
constexpr u32 kCellPrxErrorCanNotStop      = 0x80011136; // prx must not be stopped
constexpr u32 kCellPrxErrorNotRemovable    = 0x80011138; // prx must not be deleted
constexpr u32 kCellPrxErrorAlreadyStopping = 0x8001113f; // prx is stopping

// sys_mutex_attribute_t field values (RPCS3 `sys_sync.h` / guest layout).
constexpr u32 kSyncProtocolFifo          = 1;
constexpr u32 kSyncProtocolPriority      = 2;
constexpr u32 kSyncProtocolPriorityInherit = 3;
constexpr u32 kSyncProtocolRetry         = 4; // SYS_SYNC_RETRY (accepted by _sys_lwmutex_create)
constexpr u32 kSyncRecursive             = 0x10; // SYS_SYNC_RECURSIVE
constexpr u32 kSyncNotRecursive          = 0x20; // SYS_SYNC_NOT_RECURSIVE
constexpr s32 kLwmutexNoOwner            = -1; // sys_lwmutex_t free marker (guest fast path)

// sys_event_queue_attribute_t field values (RPCS3 `sys_event.h`).
constexpr u32 kEventQueuePpu           = 1; // SYS_PPU_QUEUE
constexpr u32 kEventQueueSpu           = 2; // SYS_SPU_QUEUE
constexpr s32 kEventQueueDestroyForce  = 1; // SYS_EVENT_QUEUE_DESTROY_FORCE
constexpr s32 kEventPortLocal          = 1; // SYS_EVENT_PORT_LOCAL
constexpr s32 kEventPortIpc            = 3; // SYS_EVENT_PORT_IPC

// sys_event_flag_attribute_t / wait mode values (RPCS3 `sys_event_flag.h`).
constexpr u32 kSyncWaiterSingle      = 0x10000; // SYS_SYNC_WAITER_SINGLE
constexpr u32 kSyncWaiterMultiple    = 0x20000; // SYS_SYNC_WAITER_MULTIPLE
constexpr u32 kEventFlagWaitAnd      = 0x01;    // SYS_EVENT_FLAG_WAIT_AND
constexpr u32 kEventFlagWaitOr       = 0x02;    // SYS_EVENT_FLAG_WAIT_OR
constexpr u32 kEventFlagWaitClear    = 0x10;    // SYS_EVENT_FLAG_WAIT_CLEAR
constexpr u32 kEventFlagWaitClearAll = 0x20;    // SYS_EVENT_FLAG_WAIT_CLEAR_ALL

// sys_timer_information_t / timer state values (RPCS3 `sys_timer.h`).
constexpr u32 kSysTimerStateStop = 0;
constexpr u32 kSysTimerStateRun  = 1;
constexpr u64 kTimerMinPeriodNs  = 100; // periodic timers below this are EINVAL

// Raw/isolated SPU subsystem limits (RPCS3 `sys_spu.cpp` spu_limits_t): there
// are six SPUs on the Cell, up to five of which may be raw; sys_spu_initialize
// caps max_raw at 5 and hardcodes max_usable at 6.
constexpr u32 kSpuMaxRawLimit = 5; // sys_spu_initialize max_raw ceiling
constexpr u32 kRawSpuSlotCount = 5; // raw spu slots 0..4 (g_raw_spu_ctr cap)
constexpr u32 kSpuIntClass0 = 0;   // valid raw/isolated interrupt class ids
constexpr u32 kSpuIntClass2 = 2;

// sys_ppu_thread_create parameters (PS3HEN `lv2/include/lv2/sys_ppu_thread.h`).
constexpr u32 kThreadJoinable        = 0x10000000; // flag: created thread is joinable
constexpr u32 kThreadPriorityMin     = 0;
constexpr u32 kThreadPriorityMax     = 3071;
constexpr u32 kDefaultThreadPriority = 100;
constexpr u32 kMinStackSize          = 0x1000; // 4 KiB guest stack minimum
constexpr u32 kPrimaryStackSize      = 0x10000; // primary thread stack (no SELF to read)
constexpr u32 kSyncNoThread          = 0xffffffff; // lwcond signal FIFO-head selector

// _sys_ppu_thread_create (52) flag bits (rpcs3 `lv2/sys_ppu_thread.h`):
// joinable and interrupt-only are mutually exclusive ((flags & 3) == 3 -> EPERM).
constexpr u32 kThreadCreateJoinable     = 0x1; // SYS_PPU_THREAD_CREATE_JOINABLE
constexpr u32 kThreadCreateInterrupt    = 0x2; // SYS_PPU_THREAD_CREATE_INTERRUPT

// Thread atexit hooks (sys 54/55/59, rpcs3 `ppu_thread::atexit_*`). The per-
// thread table is a fixed small ring of hooks (rpcs3 uses a fixed array too);
// once full, a further register/spawn returns CELL_EAGAIN. Inline hooks run on
// the exiting thread LIFO; spawn hooks launch a fresh thread that inherits the
// parent's priority and a fixed (16 KiB) guard stack.
constexpr u32 kMaxAtexitHandlers    = 8;
constexpr u32 kAtexitSpawnStackSize = 0x4000;

// Per-thread TLS (sys 60/61). These two syscalls only existed in the old SDK
// (removed from later firmware, the same surface that left atexit 54/55/59),
// where every thread initialized its TLS area at start and freed it at exit.
// The loader registers the process TLS image (PT_TLS file/mem sizes) before
// user code runs; sys 60 carves a per-thread block from the user heap with a
// zeroed 0x30-byte system area followed by a copy of the image and zeroed BSS,
// points r13 at the image (block + 0x30), and stores the block base in the
// caller's tls_addr out-param (the handle sys 61 later frees).
constexpr u32 kTlsSysAreaSize = 0x30; // per-thread system area before the image
// PPC64 static TLS is addressed at negative offsets from r13, with a fixed
// 0x7000-byte window in front of the thread pointer (RPCS3
// sys_ppu_thread_.cpp:87 and sys_net_.cpp:296 both use r13 - 0x7030 + field).
constexpr u32 kTlsStaticWindow = 0x7000;
constexpr u32 kTlsThreadPointerOffset = kTlsStaticWindow + kTlsSysAreaSize;

// SYS_*_OBJECT type ids (RPCS3 `Emu/Cell/lv2/sys_process.h`), consumed by
// sys_process_get_number_of_object (12) and sys_process_get_id (13).
constexpr u32 kSysMemObject               = 0x08; // mem container
constexpr u32 kSysIntrTagObject           = 0x0A; // interrupt tag
constexpr u32 kSysIntrServiceHandleObject = 0x0B; // interrupt service handler
constexpr u32 kSysEventPortObject         = 0x0E; // event port
constexpr u32 kSysTimerObject             = 0x11; // timer
constexpr u32 kSysTraceObject             = 0x21; // trace (RPCS3 throws on get_id)
constexpr u32 kSysSpuImageObject          = 0x22; // spe image
constexpr u32 kSysPrxObject               = 0x23; // ppu module
constexpr u32 kSysSpuPortObject           = 0x24; // spu port (get_id rejects)
constexpr u32 kSysOverlayObject           = 0x25; // overlay
constexpr u32 kSysFsFdObject              = 0x73; // file descriptor
constexpr u32 kSysMutexObject             = 0x85; // mutex
constexpr u32 kSysCondObject              = 0x86; // cond
constexpr u32 kSysRwlockObject            = 0x88; // rwlock
constexpr u32 kSysEventQueueObject        = 0x8D; // event queue
constexpr u32 kSysLwmutexObject           = 0x95; // lwmutex
constexpr u32 kSysSemaObject              = 0x96; // semaphore
constexpr u32 kSysLwcondObject            = 0x97; // lwcond
constexpr u32 kSysEventFlagObject         = 0x98; // event flag

// Guest stack region: a dedicated 16 MiB window at the top of main RAM,
// allocated downward (high addresses first) by sys_ppu_thread_create so
// user code below it is never clobbered.
constexpr u32 kStackRegionStart = 0x0F000000u;
constexpr u32 kStackRegionEnd   = 0x10000000u; // == main RAM size

// User-memory subsystem (slice L, RPCS3 `sys_memory.cpp`): the default memory
// container spans all of main RAM (RPCS3 inits it with `mem_size`); single
// allocations are carved, `align`-aligned, out of a window below the stacks.
constexpr u64 kDefaultUserMemorySize = kStackRegionEnd; // default container total
constexpr u32 kMemContainerIdBase  = 0x3F000000u; // first user container id
constexpr u32 kMemContainerMax     = 16;          // container table capacity
constexpr u64 kSysMemPageSize64K   = 0x200ull;    // sys_memory_allocate flags
constexpr u64 kSysMemPageSize1M    = 0x400ull;
constexpr u32 kUserAllocStart      = 0x00200000u; // first allocatable address
constexpr u32 kUserAllocEnd        = kStackRegionStart; // heap ceiling

// RSX/GCM address model. Local memory is the RSX's 256 MiB aperture; CellForge
// keeps it as bookkeeping and maps offsets arithmetically.
constexpr u32 kGcmLocalAddress     = 0xC0000000u;
constexpr u32 kGcmLocalSize        = 0x0F900000u;
constexpr u32 kGcmDefaultCommandSize = 0x400u;
constexpr u32 kGcmDefaultSegmentSize = 0x100u;
constexpr u32 kGcmCommandBufferReserve = 0x1000u;
constexpr u32 kGcmLabelAreaSize = 0x4000u; // RsxReports::semaphore[1024]

// cellSysutil / cellVideoOut (RPCS3 `Emu/Cell/Modules/cellVideoOut.h`).
constexpr u32 kCellSysutilErrorValue = 0x8002b102;
constexpr u32 kCellSysutilErrorBusy = 0x8002b105;
constexpr u64 kCellSysutilRequestExitGame = 0x0101;
constexpr u64 kCellSysutilDrawingBegin = 0x0121;
constexpr u64 kCellSysutilDrawingEnd = 0x0122;
constexpr u64 kCellSysutilSystemMenuOpen = 0x0131;
constexpr u64 kCellSysutilSystemMenuClose = 0x0132;
constexpr u32 kCellVideoOutErrorIllegalConfiguration = 0x8002b221;
constexpr u32 kCellVideoOutErrorIllegalParameter     = 0x8002b222;
constexpr u32 kCellVideoOutErrorParameterOutOfRange  = 0x8002b223;
constexpr u32 kCellVideoOutErrorDeviceNotFound       = 0x8002b224;
constexpr u32 kCellVideoOutErrorUnsupportedVideoOut  = 0x8002b225;
constexpr u32 kCellVideoOutErrorUnsupportedDisplayMode = 0x8002b226;
constexpr u32 kCellVideoOutOutputStateEnabled = 0;
constexpr u32 kCellVideoOutOutputStateDisabled = 1;
constexpr u32 kCellVideoOutColorSpaceRgb = 1;
constexpr u32 kCellVideoOutScanModeProgressive = 1;
constexpr u32 kCellVideoOutAspectAuto = 0;
constexpr u32 kCellVideoOutAspect4x3 = 1;
constexpr u32 kCellVideoOutAspect16x9 = 2;
constexpr u32 kCellVideoOutRefreshRate5994Hz = 1;
constexpr u32 kCellVideoOutResolution1080 = 1;
constexpr u32 kCellVideoOutResolution720 = 2;
constexpr u32 kCellVideoOutResolution480 = 4;
constexpr u32 kCellVideoOutResolution576 = 5;
constexpr u32 kCellVideoOutResolution1600x1080 = 0x0a;
constexpr u32 kCellVideoOutResolution1440x1080 = 0x0b;
constexpr u32 kCellVideoOutResolution1280x1080 = 0x0c;
constexpr u32 kCellVideoOutResolution960x1080 = 0x0d;

// cellGame / cellSaveData (RPCS3 `cellGame.h`, `cellSaveData.h`,
// `cellSysutil.h`). Save data is kept under the title's virtual HDD home so a
// boot's writes can be carried into the next boot through `StorageSeed`.
constexpr u32 kCellGameErrorParam       = 0x8002cb07;
constexpr u32 kCellGameErrorFailure     = 0x8002cb22;
constexpr u32 kCellGameErrorInvalidId   = 0x8002cb25;
constexpr u32 kCellGameTypeDisc         = 1;
constexpr u32 kCellGameTypeHdd          = 2;
constexpr u32 kCellGameTypeGameData     = 3;
constexpr u32 kCellGameRetNone          = 2;
constexpr u32 kCellGamePathMax          = 128;
constexpr u32 kCellGameDirNameSize      = 32;
constexpr u32 kCellGameSizeKbNotCalc    = 0xffffffff; // -1
constexpr u32 kCellGameParamParental    = 102;
constexpr u32 kCellGameParamResolution  = 103;
constexpr u32 kCellGameParamSoundFormat = 104;
constexpr u32 kCellGameParamTitle       = 0;
constexpr u32 kCellGameParamTitleId     = 100;
constexpr u32 kCellGameParamVersion     = 101;
constexpr u32 kCellSaveDataErrorCbResult     = 0x8002b401;
constexpr u32 kCellSaveDataErrorAccess       = 0x8002b402;
constexpr u32 kCellSaveDataErrorInternal     = 0x8002b403;
constexpr u32 kCellSaveDataErrorParam        = 0x8002b404;
constexpr u32 kCellSaveDataErrorNoSpace      = 0x8002b405;
constexpr u32 kCellSaveDataErrorBroken       = 0x8002b406;
constexpr u32 kCellSaveDataErrorFailure      = 0x8002b407;
constexpr u32 kCellSaveDataErrorNoUser       = 0x8002b409;
constexpr u32 kCellSaveDataErrorSizeOver     = 0x8002b40a;
constexpr u32 kCellSaveDataErrorNoData       = 0x8002b40b;
constexpr u32 kCellSaveDataErrorNotSupported = 0x8002b40c;
constexpr u32 kCellSaveDataDirNameMax        = 32;
constexpr u32 kCellSaveDataFileNameMax       = 13;


// sys_memory_get_page_attribute output constants (RPCS3 `sys_memory.h`): the
// page attribute is the SYS_MEMORY_PROT_* protection and access_right is one
// of SYS_MEMORY_ACCESS_RIGHT_* (a bitmask of permitted accessors).
constexpr u64 kSysMemProtReadWrite = 0x40000ull; // SYS_MEMORY_PROT_READ_WRITE
constexpr u64 kSysMemAccessRightAny    = 0xF;    // any accessor permitted
constexpr u64 kSysMemAccessRightSpuThr = 0x4;    // SPU threads (lock-line reservation)
constexpr u64 kSysMemAccessRightRawSpu = 0x2;    // RawSPU (lock-line reservation)
constexpr u64 kSysMemAccessRightPpuThr = 0x8;    // PPU threads only
constexpr u32 kSysPageAttrSize         = 32;     // sys_page_attr_t (8+8+4+4 BE)

// Only this slice of the 0xF0000000 region is the real private SPU MMIO
// window; a lock-line reservation outside it belongs to no mapped region, so
// it is rejected like the unmapped top-nibbles rather than accepted.
constexpr u32 kSpuPrivateMmioBase   = 0xF0000000u;
constexpr u32 kSpuPrivateMmioWindow = 0x01000000u; // 16 MiB

// exitspawn family constants (RPCS3 `Emu/Cell/lv2/sys_game.cpp` and
// `lv2/sys_process.h`). `kSysExit2ParamSize` is sizeof(sys_exit2_param); the
// argv/envp tables are capped (rpcs3 reads them unboundedly -- a runaway guest
// pointer must not wedge the cooperative kernel).
constexpr u32 kSysExit2ParamSize          = 0x30;  // sizeof(sys_exit2_param)
constexpr u32 kExit2MaxArgs               = 16;    // argv+envp pointer cap
constexpr u32 kExit2DataCap               = 0x1000; // trailing data rpcs3 copies (ignored here)
constexpr u64 kGameWatchdogTimeoutScale   = 1'000'000ull; // rpcs3: timeout ms -> ns
constexpr u64 kGameWatchdogAlignmentMask  = ~63ull;       // rpcs3: timeout &= -64
constexpr u32 kGameBoardStorageSize       = 16;    // v128 board-storage flash window

// Memory-mapper subsystem (slice Z, RPCS3 `sys_mmapper.cpp`): shared memory
// lives in a synthetic address-space window (RPCS3 `vm::any`) that CellForge
// has no real pages for, so areas and blocks are pure bookkeeping (like the
// sys_vm window). Shared-memory objects are charged to a container.
constexpr u32 kMmapperAnyStart     = 0x20000000u; // start of the mapper window
constexpr u32 kMmapperAnyEnd       = 0xC0000000u; // end (exclusive) of the window
constexpr u32 kMmapperFixedAddr    = 0xB0000000u; // allocate_fixed_address base
constexpr u32 kMmapperFixedSize    = 0x10000000u; // fixed-address window length
constexpr u64 kMmapperNoShmKey     = 0xffff000000000000ull; // free-address flag
constexpr u64 kPageFaultEventKey   = 0xfffe000000000000ull; // notification port key
constexpr u32 kMmapShmIdBase       = 0x08000000u; // RPCS3 lv2_memory::id_base
constexpr u64 kSysMemPageSizeMask     = 0xf00ull; // SYS_MEMORY_PAGE_SIZE_MASK
constexpr u64 kSysMemGranularityMask  = 0xf00ull; // SYS_MEMORY_GRANULARITY_MASK

// File subsystem (slice N, RPCS3 `sys_fs.cpp`/`sys_fs.h`). CELL_FS_O_* are
// octal flags; the hex below is the exact value. The model keeps files in a
// deterministic in-kernel map (no host disk), with a per-fd byte offset.
constexpr s32 kFsORdonly  = 0x00;    // 0000000
constexpr s32 kFsOWronly  = 0x01;    // 0000001
constexpr s32 kFsORdwr    = 0x02;    // 0000002
constexpr s32 kFsOAccmode = 0x03;    // 0000003
constexpr s32 kFsOCreat   = 0x40;    // 0000100
constexpr s32 kFsOExcl    = 0x80;    // 0000200
constexpr s32 kFsOTrunc   = 0x200;   // 0001000
constexpr s32 kFsOAppend  = 0x400;   // 0002000
constexpr s32 kFsOUnk     = 0x40000; // 01000000 (RPCS3 accepts/ignores)
constexpr u32 kFsMaxOpenFds = 64;    // open fd table capacity -> EMFILE
constexpr u32 kFsPathMax    = 0x1000; // guest path (incl. NUL) search cap

// Directory enumeration (slice O, RPCS3 `sys_fs.h`). CellFsDirent is a packed
// 258-byte guest struct: d_type (u8), d_namlen (u8), d_name[256].
constexpr u32 kFsMaxFileName = 255;  // CELL_FS_MAX_FS_FILE_NAME_LENGTH
constexpr u32 kFsDirentSize  = 258;  // sizeof(CellFsDirent)
constexpr u8 kFsTypeUnknown   = 0;   // CELL_FS_TYPE_UNKNOWN
constexpr u8 kFsTypeDirectory = 1;   // CELL_FS_TYPE_DIRECTORY
constexpr u8 kFsTypeRegular   = 2;   // CELL_FS_TYPE_REGULAR

// File metadata / seeking (slice P, RPCS3 `sys_fs.cpp` / `sys_fs.h`).
constexpr u64 kFsBlockSize   = 512;       // mount block size (all RPCS3 mounts)
constexpr u64 kFsSectorSize  = 512;       // mount sector size (slice R)
constexpr u32 kFsUtimbufSize = 16;        // sizeof(CellFsUtimbuf)
// sys_fs_fcntl (slice S, RPCS3 `sys_fs.cpp`). Only the mount-independent ops
// the synthetic VFS can honour are modelled; unhandled ops mirror RPCS3's
// fallback (trace + CELL_OK).
constexpr u32 kFsFCntlQuery04       = 0x80000004; // writes *arg = 0 (size <= 4)
constexpr u32 kFsFCntlAllocInit     = 0x80000006; // cellFsAllocateFileAreaByFdWithInitialData
constexpr u32 kFsFCntlAllocNoZero   = 0x80000007; // cellFsAllocateFileAreaByFdWithoutZeroFill
constexpr u32 kFsFCntlChangeSize    = 0x80000008; // cellFsChangeFileSizeByFdWithoutAllocation
constexpr u32 kFsFCntlReadWithOff   = 0x8000000a; // cellFsReadWithOffset
constexpr u32 kFsFCntlWriteWithOff  = 0x8000000b; // cellFsWriteWithOffset
constexpr u32 kFsFCntlGetFreeSize   = 0xc0000002; // cellFsGetFreeSize (dev_hdd0)
constexpr u32 kFsFCntlSetFakeSize   = 0xc0000003; // cellFsUtilitySetFakeSize
constexpr u32 kFsFCntlGetFakeSize   = 0xc0000004; // cellFsUtilityGetFakeSize
constexpr u32 kFsFCntlRwOpSize      = 0x38;       // sizeof(lv2_file_op_rw)
constexpr u32 kFsFCntlFreeSizeSize  = 0x28;       // sizeof(lv2_file_c0000002)
constexpr u32 kFsFCntlRwOffsetOff   = 0x18;       // lv2_file_op_rw::offset
constexpr u32 kFsFCntlRwSizeOff     = 0x20;       // lv2_file_op_rw::size
constexpr u32 kFsFCntlRwBufOff      = 0x14;       // lv2_file_op_rw::buf
constexpr u32 kFsFCntlRwOutCodeOff  = 0x28;       // lv2_file_op_rw::out_code
constexpr u32 kFsFCntlRwOutSizeOff  = 0x30;       // lv2_file_op_rw::out_size
constexpr u64 kFsHddCapacity        = 40ull * 1024 * 1024 * 1024; // cellFsGetFreeSize
constexpr u64 kFsMaxFileSize = 0x4000000; // 64 MiB in-memory growth cap -> EINVAL
constexpr u32 kFsStatSize    = 52;        // sizeof(CellFsStat)
constexpr s32 kFsSIfreg      = 0100000;   // CELL_FS_S_IFREG
constexpr s32 kFsSIfdir      = 0040000;   // CELL_FS_S_IFDIR
constexpr s32 kFsSIrusr      = 0000400;   // CELL_FS_S_IRUSR
constexpr s32 kFsSIwusr      = 0000200;   // CELL_FS_S_IWUSR
constexpr s32 kFsSeekSet     = 0;
constexpr s32 kFsSeekCur     = 1;
constexpr s32 kFsSeekEnd     = 2;

// PRX module registry (slice T, RPCS3 `sys_prx.h` / `sys_prx.cpp`). CellForge
// has no firmware and no SPRX relocator, so every load takes RPCS3's HLE
// branch: a module record is created from the guest path and its id returned.
// Ids come from RPCS3's `lv2_prx::id_base` and count upward like its idm.
constexpr u32 kPrxModuleIdBase = 0x23000000u; // first module id
constexpr u64 kSysPrxLoadModuleFlagsFixedAddr = 0x1ull; // SYS_PRX_LOAD_MODULE_FLAGS_FIXEDADDR
constexpr u64 kSysPrxLoadModuleFlagsInvalidMask = ~kSysPrxLoadModuleFlagsFixedAddr;

// PRX module lifecycle (slice U, RPCS3 `sys_prx.h`/`sys_prx.cpp`). start/stop
// follow RPCS3's two-phase option command protocol (cmd 1 fetches the module's
// entry and enters STARTING/STOPPING; cmd 2 posts the entry result and commits
// STARTED/STOPPED). CellForge modules are HLE-registered and have no real entry
// points, so cmd 1 reports entry 0 and a resident cmd 2 simply commits the
// state. `kSysPrxLibLv2Path` is skipped in module listings like RPCS3 hides
// liblv2.sprx. `alive=false` marks an unloaded module (withdrawn from the idm
// registry in RPCS3), keeping object introspection uniform with other tables.
constexpr u32 kPrxStateInitialized = 0; // freshly loaded
constexpr u32 kPrxStateStarting    = 1; // cmd 1 seen; awaiting cmd 2
constexpr u32 kPrxStateStarted     = 2; // cmd 2 committed (start resident)
constexpr u32 kPrxStateStopping    = 3; // cmd 1 of stop; awaiting cmd 2
constexpr u32 kPrxStateStopped     = 4; // fully stopped; unloadable
constexpr u32 kPrxStateDestroyed   = 5; // withdrawn (terminal)
constexpr u64 kSysPrxResident      = 0; // SYS_PRX_RESIDENT (start entry ok)
constexpr u64 kSysPrxNoResident    = 1; // SYS_PRX_NO_RESIDENT (start failed)
constexpr u64 kSysPrxModuleNameSize = 28;    // module_info_name cap (RPCS3)
constexpr u32 kSysPrxStartStopModuleOptionSize = 0x20; // start/stop option `size` field
constexpr u32 kSysPrxModuleInfoOptionSize     = 0x10; // get_module_info option `size` field
constexpr u32 kSysPrxModuleInfoSize           = 0x48; // sys_prx_module_info_t
constexpr u32 kSysPrxModuleInfoV2Size         = 0x58; // sys_prx_module_info_v2_t
constexpr u32 kSysPrxGetModuleListOptionSize  = 0x20; // get_module_list option `size` field
inline constexpr const char* kSysPrxLibLv2Path = "/dev_flash/sys/external/liblv2.sprx";

// What happens to the calling thread after a syscall handler runs.
enum class DispatchResult
{
	Continue,    // syscall completed; thread resumes at `nia + 4`
	ThreadYield, // sys_ppu_thread_yield: resume at `nia + 4`, rotated in FIFO
	ThreadExit,  // sys_ppu_thread_exit (non-primary): thread leaves ready set
	Blocked,     // thread blocked (join/mutex/cond wait); resume later on wake
	ProcessExit,
	Reboot,
	InterruptEoi,
};

// Outcome of a single syscall dispatch.
struct DispatchOutcome
{
	bool handled = false;                       // syscall known AND implemented
	DispatchResult result = DispatchResult::Continue;
};

// Clock source; `sys_time_get_current_time` out-params (host wall clock).
using NowFn = void (*)(u64& sec, u64& nsec);

// One registered LV2 syscall (registry scaffold entry).
struct SyscallEntry
{
	u32 id;
	std::string_view name;
	u8 nargs;            // arguments consumed from r3..r10
	bool implemented;
	std::string_view note;
};

// One virtual PPU thread under the kernel scheduler. Each thread owns its own
// `ppu::PpuState` (register/control image) so the shared interpreter/JIT has an
// identical context to run; all threads share one `memory::MemorySpace`.
struct PpuVirtualThread
{
	explicit PpuVirtualThread(memory::MemorySpace& mem)
		: ctx(mem), interrupt_saved(mem)
	{
	}

	ppu::PpuState ctx;
	ppu::PpuState interrupt_saved;


	u32 id = 0;
	u32 pid = 0; // owning process record (sys_process_getpid / getppid)
	u32 priority = kDefaultThreadPriority;
	u32 ready_age = 0; // scheduling quanta waited since this thread last ran
	std::array<char, 32> name{};
	u64 stack_base = 0;
	u64 stack_size = 0;
	bool joinable = false; // created with kThreadJoinable (+ not detached)
	bool primary = false;  // root thread created by the process loader
	bool started = true;   // false while created-but-not-yet-started (sys 52/53)
	bool exited = false;
	s64 exit_value = 0;

	// Sleep state for sys_timer_usleep/sleep. While `sleeping`, the scheduler
	// leaves the thread out of `ready_` until guest_time reaches the deadline.
	bool sleeping = false;
	u64 sleep_until_ns = 0;

	// Set when a far-jump handler parked this thread with `nia` already at the
	// instruction to resume on. `wake_thread` must not advance `nia` in that
	// case (a syscall block resumes at the `sc` word and does advance).
	bool resume_no_advance = false;

	// Blocking-join state (while `join_active`): the id being waited on and the
	// guest out-pointer that receives that thread's exit value.
	bool join_active = false;
	u32 join_target = 0;
	u32 join_value_ea = 0;

	// Blocking process-wait state (while `wait_child_active`): the child process
	// pid being waited on and the guest u64 out-pointer for its exit status.
	// `complete_process_waits` clears these when the child process dies.
	bool wait_child_active = false;
	u32 wait_child_pid = 0;
	u32 wait_status_ea = 0;

	// Sync-wait state: recursion depth this thread must restore when it next
	// becomes a mutex owner after a sys_cond_wait release (0 = fresh hold).
	u32 reacquire_locks = 0;

	bool interrupt_thread = false;
	bool interrupt_created = false;
	bool interrupt_parked = false;
	bool interrupt_armed = false;
	u64 interrupt_entry = 0;
	u64 interrupt_toc = 0;
	u64 interrupt_stack_top = 0;


	// Atexit hook (sys 54/55/59): a pending cleanup function. `spawn` hooks
	// launch a dedicated thread on exit; the others run inline on the exiting
	// thread (LIFO), re-entering the kernel through a stack trampoline.
	struct AtexitEntry
	{
		u64 func = 0;   // guest entry address
		u64 arg = 0;    // passed in r3
		u32 flags = 0;  // opaque, matched by sys_ppu_thread_atexitunregister
		bool spawn = false;
	};

	std::vector<AtexitEntry> atexit_;       // registered hooks (drained on exit)
	bool atexit_running = false;            // exit+atexit drain has started
	s64 atexit_exit_value = 0;              // saved original exit value

	// Per-thread TLS (sys 60/61). `tls_ea` is the block base handed out by
	// sys_ppu_thread_initialize_tls and reclaimed by destroy_tls (0 = unset);
	// r13 (ctx) points at tls_ea + kTlsSysAreaSize while the area is live.
	// `tls_external` marks a TLS area supplied by _sys_ppu_thread_create's
	// ppu_thread_param_t.tls: the kernel presets r13 but must never free it.
	u32 tls_ea = 0;
	u32 tls_size = 0;
	bool tls_external = false;
};

// One process record under the kernel (the spawn model, slice 21/2/4/30/31).
// CellForge follows the RPCS3 shared-address-space model: processes share the
// single `MemorySpace`, the scheduler table, and the run() pass; only the
// process ids are distinct. `run` registers a root process with the kernel's
// `pid_` and parent 0; `_sys_process_spawn` later adds children. `alive` is
// false once a process's threads are gone (drives wait_for_child/get_status).
struct PpuProcess
{
	u32 pid = 0;          // process id (allocated from `next_pid_`)
	u32 parent_pid = 0;   // pid of the spawning process (root: 0)
	bool alive = true;    // running until the process's threads all finish
	s32 exit_status = 0;  // exit status when the process terminates
	std::string image;    // spawn source (root: empty)
};

// LV2 mutex object (sys_mutex_*, ids 100-104), kernel side. Waiters are
// `threads_` indices blocked in sys_mutex_lock, woken in FIFO order (the
// scheduler's priority rule applies as soon as the thread is ready again).
struct KernelMutex
{
	u32 id = 0;            // LV2 object id handed out by the kernel
	bool alive = false;    // false after sys_mutex_destroy
	bool owned = false;    // someone currently holds the lock
	u32 owner = 0;         // `threads_` index of the current owner
	u32 lock_count = 0;    // hold depth (always >= 1 while owned)
	bool recursive = false;
	u32 cond_count = 0;    // condvars bound here (sys_mutex_destroy gate)
	std::vector<u32> waiters; // blocked sys_mutex_lock callers (FIFO)
};

// LV2 counting semaphore (sys_semaphore_*, ids 90-94), kernel side. Tokens are
// tracked non-negative; blocked sys_semaphore_wait callers sit in `waiters`
// until sys_semaphore_post wakes them (each post token serving one waiter).
struct KernelSem
{
	u32 id = 0;            // LV2 object id handed out by the kernel
	bool alive = false;    // false after sys_semaphore_destroy
	s32 count = 0;         // available tokens (>= 0)
	s32 max = 0;           // max tokens (sys_semaphore_post overflow -> EBUSY)
	std::vector<u32> waiters;   // blocked sys_semaphore_wait callers (FIFO)
};

// LV2 read/write lock (sys_rwlock_*, ids 120-127), kernel side, mirroring
// rpcs3's writer-preference protocol: readers share while no writer holds or
// waits; a writer is exclusive, waits ahead of new readers, and re-locking as
// writer returns CELL_EDEADLK. Waiters queue FIFO on `rq` (readers) / `wq`
// (writers).
struct KernelRwlock
{
	u32 id = 0;            // LV2 object id handed out by the kernel
	bool alive = false;    // false after sys_rwlock_destroy
	bool wheld = false;    // a writer currently holds the lock
	u32 wowner = 0;        // guest thread id of the writer owner
	s32 readers = 0;       // number of read holders
	std::vector<u32> rq;   // blocked sys_rwlock_rlock callers (FIFO)
	std::vector<u32> wq;   // blocked sys_rwlock_wlock callers (FIFO)
};

// LV2 condition variable (sys_cond_*, ids 105-110), kernel side. It is always
// bound to a live mutex (lifting the gate on sys_mutex_destroy would EPERM).
struct KernelCond
{
	u32 id = 0;            // LV2 object id handed out by the kernel
	bool alive = false;    // false after sys_cond_destroy
	u32 mutex_id = 0;      // associated mutex, set at create
	std::vector<u32> waiters; // blocked sys_cond_wait callers (FIFO)
};

// One queued LV2 event record (`sys_event_t` payload: source + 3 data words).
struct KernelEvent
{
	u64 source = 0;
	u64 data1 = 0;
	u64 data2 = 0;
	u64 data3 = 0;
};

// LV2 event queue (sys_event_queue_*, ids 128-133), kernel side. Events queue
// FIFO up to `size` (1..127). A blocked sys_event_queue_receive caller sits in
// `waiters`; an incoming event is delivered straight to its register pair
// (r4..r7) like RPCS3, bypassing the queue. Only SYS_PPU_QUEUE is modeled
// meaningfully; SPU queues may be created and receive events, but have no wait.
struct KernelEventQueue
{
	u32 id = 0;            // LV2 object id handed out by the kernel
	bool alive = false;    // false after sys_event_queue_destroy
	u32 protocol = kSyncProtocolFifo;
	u32 type = kEventQueuePpu;
	u32 size = 0;          // capacity (events beyond this -> EBUSY on send)
	u64 name = 0;
	u64 ipc_key = 0;       // sys_event_queue_create key (0 = private queue)
	std::vector<KernelEvent> events; // pending events (FIFO)
	std::vector<u32> waiters;        // blocked sys_event_queue_receive callers
};

// LV2 event port (sys_event_port_*, ids 134-138), kernel side. A port forwards
// sys_event_port_send calls to its connected queue; `queue_id` is 0 while
// unconnected (destroying a connected port is EISCONN).
struct KernelEventPort
{
	u32 id = 0;
	bool alive = false;
	s32 type = kEventPortLocal;
	u64 name = 0;
	u32 queue_id = 0;      // connected queue id (0 = unconnected)
};

// A thread parked in sys_event_flag_wait: its thread index plus the guest
// result pointer that receives the pattern when it is woken.
struct EventFlagWaiter
{
	u32 thread = 0;        // `threads_` index
	u32 result_ea = 0;     // guest u64 receiving the pattern (0 = none)
};

// LV2 event flag (sys_event_flag_*, ids 82/83/85/86/87/118/132/139), kernel
// side. `pattern` is a 64-bit bit set; waiters test it with AND/OR and may
// consume bits (WAIT_CLEAR / CLEAR_ALL). Protocol/type validation mirrors
// RPCS3, but signalling always wakes waiters in FIFO order.
struct KernelEventFlag
{
	u32 id = 0;
	bool alive = false;
	u32 protocol = kSyncProtocolFifo;
	s32 type = static_cast<s32>(kSyncWaiterSingle);
	u64 name = 0;
	u64 pattern = 0;
	u64 pending_bits = 0;
	u32 pending_count = 0;
	std::vector<EventFlagWaiter> waiters; // blocked sys_event_flag_wait (FIFO)
};

// One blocked `_sys_lwmutex_lock` caller: thread index plus whether an
// `_sys_lwmutex_unlock2` handed it the lock (lock returns CELL_EBUSY on wake).
struct LwmutexWaiter
{
	u32 thread = 0;
	bool ebusy = false;
};

// LV2 lightweight mutex (_sys_lwmutex_*, ids 95-99 and 117), kernel side. Unlike
// sys_mutex the guest fast path owns the lock_var atomics, so the kernel only
// sees contention; RPCS3 does not check ownership on unlock and hands the lock
// to the FIFO head waiter (or marks it "signal free"). `ebusy_pending` mirrors
// the SYS_SYNC_FIFO shutdown bit RPCS3 leaves for `_sys_lwmutex_unlock2`.
struct KernelLwmutex
{
	u32 id = 0;
	bool alive = false;
	u32 protocol = kSyncProtocolFifo; // FIFO | RETRY | PRIORITY (create-validated)
	u32 recursive = kSyncNotRecursive; // SYS_SYNC_RECURSIVE flag from create
	u32 recursive_count = 0;           // recursive lock depth
	u64 name = 0;
	u32 control_ea = 0;            // guest sys_lwmutex_t (PRX-created only)
	s32 owner = kLwmutexNoOwner;   // `threads_` index of the current owner
	bool ebusy_pending = false;    // unlock2 shutdown bit; next lock returns EBUSY
	std::vector<LwmutexWaiter> waiters; // blocked _sys_lwmutex_lock callers (FIFO)
};

// LV2 lightweight cond (_sys_lwcond_*, ids 111-113, 115, 116), kernel side. The
// guest fast path (lwmutex lock_var) drives uncontended signaling; the kernel
// only sees blocked waiters (_sys_lwcond_queue_wait). Destroy is EBUSY while
// waiters are blocked. `waiters` holds `threads_` indices, popped FIFO.
struct KernelLwcond
{
	u32 id = 0;
	bool alive = false;
	u32 lwmutex_id = 0; // the lwmutex paired at create (validated at ops)
	std::vector<u32> waiters; // blocked _sys_lwcond_queue_wait callers (FIFO)
};

// LV2 timer (sys_timer_*, ids 70-76), kernel side. `expire`/`period` are in
// guest-system nanoseconds; the kernel keeps a virtual clock (`guest_time_ns_`)
// advanced by `sys_timer_usleep`/`sleep` and, optionally, one instruction at a
// time. Expiry posts an event into the connected queue (no host threads).
struct KernelTimer
{
	u32 id = 0;
	bool alive = false;
	u32 state = kSysTimerStateStop;
	u64 expire = 0;        // next expiration (ns)
	u64 period = 0;        // 0 = one-shot
	u32 queue_id = 0;      // connected event queue id (0 = unconnected)
	u64 source = 0;        // event source (name, or (pid<<32)|timer id)
	u64 data1 = 0;         // event payload
	u64 data2 = 0;         // event payload
};

// LV2 interrupt tag (sys_interrupt_tag_*, ids 80/81), kernel side. `handler` is
// the bound interrupt-service id, or 0 when free (destroy is then EBUSY).
struct KernelIntTag
{
	u32 id = 0;
	bool alive = false;
	u32 handler = 0; // bound KernelIntServ id (0 = none)
};

// LV2 interrupt service (`_sys_interrupt_thread_establish`/disestablish, ids
// 84/89), kernel side: binds a virtual PPU thread to a tag so it can be driven
// as an interrupt handler. `thread` is a `threads_` index.
struct KernelIntServ
{
	u32 id = 0;
	bool alive = false;
	u32 tag_id = 0;
	u32 thread = 0;
	u64 arg1 = 0;
	u64 arg2 = 0;
	u64 entry = 0;
	u64 toc = 0;
	u32 pending = 0;
	bool executing = false;
	bool joining = false;
	bool joiner_blocked = false;
	u32 joiner = 0;
	u32 joiner_r13_ea = 0;
};

// One raw or isolated SPU (ids 150/151/160/161, 233/234), kernel side. The slot
// index (0..kRawSpuSlotCount-1) is handed out as the spu id, and it is also the
// MMIO slot the register device is attached to, so the guest reaches this SPU at
// RAW_SPU_BASE_ADDR + RAW_SPU_OFFSET * id -- the same numbering rpcs3's
// RawSPUThread gets from its own construction.
//
// SPU instruction execution still has no scheduler; what this owns is the state
// and the register window, which is what makes the id above mean something. The
// interrupt tag/mask pair mirrors rpcs3's LV2 control flow so every syscall path
// that does not need SPU code behaves identically.
struct KernelSpu
{
	u32 id = 0;                       // slot index, used as the LV2 spu id
	bool alive = false;
	bool isolated = false;            // would come from sys_isolated_spu_create (never here)
	u32 tag[2] = {0, 0};
	u64 mask[2] = {0, 0};

	// The SPU itself, allocated by sys_raw_spu_create and released by
	// sys_raw_spu_destroy. `state` holds a 256 KiB local store inline, so these
	// are pointers rather than members -- by value a slot table would grow by
	// 257 KiB per entry.
	//
	// `regs` borrows `state`, and members are destroyed in reverse declaration
	// order, so `regs` goes first. Relying on that is deliberate but not subtle
	// enough to be safe on its own: release_spu() resets them explicitly.
	//
	// These are the only owning references in the kernel, which is why ~PpuKernel
	// is defined out of line in kernel.cpp -- the SpuControlRegisters base class is
	// not complete here.
	std::unique_ptr<spu::SpuState> state;
	std::unique_ptr<spu::SpuControlRegisters> regs;

	// Where `regs` is attached. MemorySpace::attach_mmio stores a bare pointer and
	// offers no detach, so the slot has to be cleared explicitly before these die;
	// forgetting it leaves a dangling pointer that is read by the next guest access
	// to that slot, not by the free itself. Recorded per slot rather than once on
	// the kernel because a handler only ever sees the current thread's MemorySpace.
	memory::MemorySpace* mmio_mem = nullptr;

	bool spurs_hle = false;
	u32 spurs_ea = 0;
	u32 taskset_ea = 0;
	u32 spu_num = 0;
	u32 hle_current_task = 0xff;
	u32 hle_saved_task = 0xff;
	u32 hle_return_pc = 0;
	bool hle_task_active = false;
	std::array<std::array<u8, 16>, 128> hle_saved_regs{};
	std::array<u8, 0x3d000> hle_saved_ls{};
};

// One live user-memory allocation handed out by sys_memory_allocate (or
// sys_memory_allocate_from_container, which records the charged container id).
struct KernelMemAlloc
{
	u32 addr = 0;
	u32 size = 0;                     // bytes charged to `cid`
	u32 cid = 0;                      // 0 = default container (sys_memory_allocate)
	u32 page_align = 0x100000;        // page size reported by get_page_attribute
};

// One free range in the user-memory heap (sorted ascending, coalesced).
struct KernelMemRange
{
	u32 addr = 0;
	u32 size = 0;
};

// One user memory container (ids 0x3F000000 + n, capacity kMemContainerMax).
struct KernelMemContainer
{
	u32 id = 0;
	u32 size = 0;                     // bytes reserved from the default container
	u64 used = 0;                     // bytes handed out (shared memory slices)
};

// One shared-memory object (sys_mmapper_allocate_shared_memory{,ext} and the
// from-container variants, RPCS3 `lv2_memory`). `ct` records the container it
// was charged against (0 = default container); `counter` counts active
// mappings so free_shared_memory can fail EBUSY while still mapped.
struct KernelMmapShm
{
	u32 id = 0;                       // kMmapShmIdBase + n (RPCS3 lv2_memory id_base)
	bool alive = false;
	u32 size = 0;                     // bytes charged to the container
	u32 align = 0;                    // mapping granularity (0x10000 / 0x100000)
	u64 flags = 0;                    // sys_memory page flags (0x200 / 0x400)
	u64 key = 0;                      // ipc key (0 when !pshared)
	bool pshared = false;             // SYS_SYNC_NEWLY created / !NO_SHM_KEY
	u32 ct = 0;                       // charged container id (0 = default)
	u32 counter = 0;                  // number of live mappings of this shm
};

// A block of shared memory placed inside an area ("mapped"). Kept as a small
// per-area table keyed by address so unmap/search can find the owning shm.
struct KernelMmapBlock
{
	u32 at = 0;                       // absolute guest address of the mapping
	u32 size = 0;                     // mapped length (shm size at map time)
	u32 shm = 0;                      // back-pointer KernelMmapShm::id
};

// One reserved range of the mapper window handed out by
// sys_mmapper_allocate_address (first fit) or allocate_fixed_address (fixed
// window). `blocks` holds the shared-memory mappings placed inside it.
struct KernelMmapArea
{
	u32 addr = 0;
	u32 size = 0;
	u32 page_flags = 0;               // 0x200 (64K) / 0x400 (1M) page size hint
	bool alive = false;
	std::vector<KernelMmapBlock> blocks; // sorted ascending by `at`
};

// One page-fault notification registration (slice Z, RPCS3
// `sys_event_port` machinery): a dedicated event port (key kPageFaultEventKey)
// connected to the caller's queue; torn down by free_address.
struct KernelMmapPf
{
	u32 start_addr = 0;               // area base the notification covers
	u32 queue_id = 0;                 // caller's event queue
	u32 port_id = 0;                  // local event port created for the pipe
};

// One in-memory file (slice N). Content is shared by path across opens; the
// byte offset lives on the fd so two opens have independent positions.
// `alive` is cleared by sys_fs_unlink: the entry becomes a tombstone so open
// descriptors keep reading it while the name is free for reuse.
struct KernelFsFile
{
	std::string path;
	std::vector<u8> data;
	std::string source_path; // seed path used to materialize `data`
	u64 size = 0;            // logical size, even while `data` is still lazy
	bool loaded = true;      // false for metadata-only seeded files
	bool alive = true;
};

// One open file descriptor. `file` indexes `fs_files_` (file descriptors) and
// `dir` indexes `fs_dirs_` (directory descriptors); `is_dir` selects which is
// live. `pos` is the per-fd byte offset, `flags` the original CELL_FS_O_* bits.
struct KernelFsFd
{
	u32 id = 0;
	std::size_t file = 0;
	std::size_t dir = 0;
	s32 flags = 0;
	u64 pos = 0;
	bool is_dir = false;
	bool open = false;
};

// One materialized directory entry (slice O). `directory` maps to
// CELL_FS_TYPE_DIRECTORY vs CELL_FS_TYPE_REGULAR.
struct KernelFsDirEntry
{
	std::string name;
	bool directory = false;
};

// A directory handle snapshot (slice O). The in-memory VFS is flat, so
// `entries` is captured at sys_fs_opendir time (".", "..", then children) and
// `cursor` walks it across successive sys_fs_readdir calls.
struct KernelFsDir
{
	std::string path;
	std::vector<KernelFsDirEntry> entries;
	std::size_t cursor = 0;
};

// One loaded PRX module (slice T). `name` is the basename and `path` the full
// guest path from the synthetic VFS. `state` tracks the RPCS3 two-phase
// start/stop lifecycle (slice U); unloaded modules keep their record with
// `alive=false` (like every other LV2 table), so `prx_module_count()` is the
// registry size and object introspection counts only live records.
struct KernelPrxModule
{
	u32 id = 0;
	std::string name;
	std::string path;
	u32 state = kPrxStateInitialized;
	bool alive = true;
};

struct KernelDebugOptions
{
	std::vector<u32> ppu_breakpoints;
	std::vector<u32> spu_breakpoints;
	u32 watch_ea = 0;
	u32 watch_bytes = 0;
	debug::TraceConfig trace;
};

// Summary of a kernel-driven PPU run (wraps ppu::PpuRunResult).
struct KernelRunResult
{
	bool halted = false;             // thread halted (trap, no syscall at stop)
	bool exited = false;             // process exited via process_/thread exit
	bool deadlock = false;           // no runnable thread remains (all blocked)
	bool unhandled_syscall = false;  // Halted on unknown/unimplemented syscall
	bool illegal = false;
	bool fetch_fault = false;        // `illegal` came from the fetch, not decode/dispatch
	bool memory_fault = false;
	u32 illegal_pc = 0;              // fetch address when `illegal`
	u32 illegal_word = 0;            // guest instruction word at `illegal_pc`
	u64 illegal_lr = 0;
	u64 illegal_ctr = 0;
	u64 illegal_sp = 0;
	bool step_limit = false;
	bool stopped = false;            // host frame callback requested a clean stop
	u32 syscall_id = 0;              // syscall id last attempted
	s32 exit_code = 0;               // process exit status
	u32 final_pc = 0;                 // NIA of the active thread when run() returns
	u64 steps = 0;
	bool debug_breakpoint_hit = false;
	bool debug_breakpoint_is_spu = false;
	u32 debug_breakpoint_pc = 0;
	u32 debug_breakpoint_word = 0;
	std::size_t debug_breakpoint_thread = 0;
	bool debug_watchpoint_hit = false;
	u32 debug_watchpoint_ea = 0;
	u32 debug_watchpoint_before = 0;
	u32 debug_watchpoint_after = 0;
	u32 debug_watchpoint_pc = 0;
	std::size_t debug_watchpoint_thread = 0;
};

struct KernelPerformanceCounters
{
	u64 ppu_steps = 0;
	u64 spu_steps = 0;
	u64 callback_steps = 0;
	u64 guest_time_ns = 0;
	u64 spu_dma_get_bytes = 0;
	u64 spu_dma_put_bytes = 0;
	u64 spu_dma_zero_bytes = 0;
	u64 spu_dma_transfers = 0;
	u64 spu_dma_faults = 0;
	u64 sync_blocks = 0;
	u64 sync_yields = 0;
	u64 sync_wakes = 0;
	u64 sync_sleep_wakes = 0;
	u64 ppu_slices = 0;
	u64 spu_slices = 0;
};

// Registry entries (reused by `PpuKernel::lookup`); sorted ascending by id.
// Kept in the kernel namespace so tests can validate the table itself.
const SyscallEntry* syscall_table();
std::size_t syscall_table_size();
const SyscallEntry* syscall_lookup(u32 id);

struct GcmTileInfo
{
	u32 location = 0;
	u32 offset = 0;
	u32 size = 0;
	u32 pitch = 0;
	u32 comp = 0;
	u32 base = 0;
	u32 bank = 0;
	bool bound = false;

	std::array<u32, 4> pack() const
	{
		return {
		    (location + 1u) | (bank << 4) | ((offset / 0x10000u) << 16) |
		        (location << 31),
		    (((offset + size - 1u) / 0x10000u) << 16) | (location << 31),
		    (pitch / 0x100u) << 8,
		    base | ((base + ((size - 1u) / 0x10000u)) << 13) | (comp << 26) |
		        (1u << 30),
		};
	}
};

struct GcmZcullInfo
{
	u32 offset = 0;
	u32 width = 0;
	u32 height = 0;
	u32 cull_start = 0;
	u32 z_format = 0;
	u32 aa_format = 0;
	u32 zcull_dir = 0;
	u32 zcull_format = 0;
	u32 s_func = 0;
	u32 s_ref = 0;
	u32 s_mask = 0;
	bool bound = false;

	// CellGcmZcullInfo as written by RPCS3's GcmZcullInfo::pack (GCM.h:113).
	std::array<u32, 6> pack() const
	{
		return {
		    (1u << 0) | (z_format << 4) | (aa_format << 8),
		    ((width >> 6) << 22) | ((height >> 6) << 6),
		    cull_start & ~0xfffu,
		    offset,
		    (zcull_dir << 1) | (zcull_format << 2) | ((s_func & 0xfu) << 12) |
		        (s_ref << 16) | (s_mask << 24),
		    (0x2000u << 0) | (0x20u << 16),
		};
	}
};

struct GcmMainMemoryMapping
{
	u32 ea = 0;
	u32 io_offset = 0;
	u32 size = 0;
};

// Thin LV2 service layer for the reference PPU: owns the syscall registry and
// the interpreter-driven loop that services `sc` and resumes the thread.
//
// Since slice B the run loop is a deterministic cooperative scheduler over
// virtual PPU threads: strict priority picks (lower = higher priority), FIFO
// rotation among equal priorities, bounded per-thread quanta, and blocking
// joins; slice C adds LV2 mutex/cond wait queues; slice D adds semaphores;
// slice E adds read/write locks; slice F adds event queues and ports; slice G
// adds event flags; slice H adds lightweight mutexes; slice I adds timers and
// interrupt tags; slice J adds the raw/isolated spu subsystem syscalls; slice K
// adds process & thread introspection (ppid / sdk-version / status / object
// walks / priority / stack info); slice L adds the user-memory subsystem
// (sys_memory_allocate/free, containers, user memory size); slice M adds
// sys_console_write; slice N adds the in-memory file subsystem
// (sys_fs_open/read/write/close); slice O adds in-memory directory enumeration
// (sys_fs_opendir/readdir/closedir); slice P adds file metadata and positioning
// (sys_fs_stat/fstat, lseek, truncate/ftruncate); slice Q adds path mutations
// (sys_fs_mkdir/rmdir/unlink/rename/link); slice R adds access/utime and block
// size queries (sys_fs_get_block_size/fget_block_size); slice S adds sys_fs_test
// (descriptor name) plus descriptor sync (fsync/fdatasync) and an fcntl subset;
// slice T adds sys_prx_load_module, a module-id registry fed by the same
// synthetic VFS (HLE-style registration, matching RPCS3's hle_load branch);
// slice U adds the PRX lifecycle and introspection (start/stop/unload module
// with RPCS3's two-phase protocol, module list/info/name lookup, and the
// no-arg _sys_prx_start/_sys_prx_stop no-ops).
// Slice V completes the load surface: from-fd / memcontainer / list-of-paths
// variants (all sharing one register+flag-check core) plus the address->id
// lookup and the ppu-guid TODO no-op.
// No host threads are used.
// Guest instructions between host-tick calls in PpuKernel::run. Chosen so input
// polling is frequent enough for a 60 Hz frame (roughly one call per 65k retired
// instructions) without making SDL the hot path.
inline constexpr u64 kHostTickStepInterval = 1ull << 16;

class PpuKernel
{
public:
	PpuKernel();

	// Out of line because KernelSpu holds a unique_ptr<SpuControlRegisters>, whose
	// class definition is only visible in kernel.cpp. An inline destructor would
	// instantiate unique_ptr's deleter in every translation unit that destroys a
	// PpuKernel -- which is every kernel test and boot_elf -- and each of those
	// would then need the complete type.
	~PpuKernel();

	// Registry: one `SyscallEntry` per known LV2 syscall, sorted ascending by
	// id (binary-searched). Returns nullptr for unknown ids.
	const SyscallEntry* lookup(u32 id) const;

	// Dispatches `state.syscall` (from r11 at the SC) against the registry,
	// running the handler with the syscall ABI args in r3..r10 and the return
	// value in r3. Never advances nia or touches `halted`: the caller (the run
	// loop / tests) is responsible for that.
	DispatchOutcome dispatch(ppu::PpuState& state);

	// Runs `state` like `ppu::ppu_run` but services SC and schedules virtual
	// threads. Each serviced syscall resumes a thread until the process exits,
	// the thread blocks/terminates, a thread faults, a deadlock is detected,
	// or `max_steps` instructions execute. On return `state` holds the primary
	// thread's final register context.
	KernelRunResult run(ppu::PpuState& state, u64 max_steps = 1ull << 22);

	bool post_interrupt(u32 tag_id);
	std::size_t pending_interrupt_count() const;
	void pump_interrupts();

	// Host-side work (input polling, audio pumping) that must run while the guest
	// is executing. Called once per scheduler slice, bounded to one call per
	// kHostTickStepInterval guest instructions so a fast guest cannot starve the
	// host and a slow one cannot flood it. Empty by default, so headless runs are
	// unchanged.
	using HostTick = std::function<void()>;
	void set_host_tick(HostTick tick) { host_tick_ = std::move(tick); }

	// Called for every completed GCM flip, after the commands for that flip have
	// been consumed. Returning false asks the kernel to stop the run cleanly at
	// the next scheduler boundary (the host frame cap or window close).
	using FrameCallback = std::function<bool(const GcmFrame&)>;
	void set_frame_callback(FrameCallback callback) { frame_callback_ = std::move(callback); }
	bool stop_requested() const { return stop_requested_; }

	// Thread scheduler config / introspection (tests and tools).
	void set_quantum(u64 steps);
	u64 quantum() const;
	std::size_t thread_count() const;

	// Human-readable scheduler/thread snapshot used by deadlock diagnostics.
	std::string thread_state_summary() const;
	std::string thread_dump() const;
	void set_debug_options(const KernelDebugOptions& options);
	const debug::TraceRecorder& debug_trace() const;
	std::string ppu_state_dump(std::size_t instruction_count = 8) const;
	std::string spu_state_dump(std::size_t instruction_count = 8) const;
	const PpuVirtualThread& thread_at(std::size_t i) const;

	std::size_t mutex_count() const;
	const KernelMutex& mutex_at(std::size_t i) const;
	std::size_t cond_count() const;
	const KernelCond& cond_at(std::size_t i) const;
	std::size_t sema_count() const;
	const KernelSem& sema_at(std::size_t i) const;
	std::size_t rwlock_count() const;
	const KernelRwlock& rwlock_at(std::size_t i) const;
	std::size_t event_queue_count() const;
	const KernelEventQueue& event_queue_at(std::size_t i) const;
	std::size_t event_port_count() const;
	const KernelEventPort& event_port_at(std::size_t i) const;
	std::size_t event_flag_count() const;
	const KernelEventFlag& event_flag_at(std::size_t i) const;
	bool signal_event_flag(u32 id, u64 bitptn);
	bool signal_event_flag_pending(u32 id, u64 bitptn);
	std::size_t lwmutex_count() const;
	const KernelLwmutex& lwmutex_at(std::size_t i) const;
	std::size_t lwcond_count() const;
	const KernelLwcond& lwcond_at(std::size_t i) const;
	std::size_t timer_count() const;
	const KernelTimer& timer_at(std::size_t i) const;
	std::size_t int_tag_count() const;
	const KernelIntTag& int_tag_at(std::size_t i) const;
	std::size_t int_serv_count() const;
	const KernelIntServ& int_serv_at(std::size_t i) const;
	std::size_t spu_count() const;
	const KernelSpu& spu_at(std::size_t i) const;
	bool load_and_start_spu_elf(memory::MemorySpace& mem, u32 elf_ea, u32 arg_ea,
	                            u32 spu_num);
	bool start_spurs_hle(memory::MemorySpace& mem, u32 spurs_ea, u32 spu_num);
	bool handle_spurs_hle(KernelSpu& spu, u64& steps);
	bool spu_limits_set() const;   // sys_spu_initialize has run
	u32 spu_max_raw() const;       // current max_raw limit from sys_spu_initialize
	std::size_t mem_alloc_count() const; // live sys_memory_allocate blocks
	const KernelMemAlloc& mem_alloc_at(std::size_t i) const;
	std::size_t mem_container_count() const;
	const KernelMemContainer& mem_container_at(std::size_t i) const;
	u64 mem_default_used() const;  // bytes charged to the default container

	// Host-side (HLE module) user-memory allocation. The module needs a real
	// guest address for a shared buffer it will hand to the title; charging the
	// default container keeps it inside the same heap bookkeeping as the guest.
	// Returns 0 on exhaustion, matching alloc_mem.
	u32 alloc_user_memory(u64 size, u32 align = 16);
	bool free_user_memory(u32 addr);

	// Reserve a guest address range the heap must never hand out, such as a
	// loaded PPU image's PT_LOAD segments. Call before `run`; reservations
	// survive the per-run heap reset.
	void reserve_user_memory_range(u32 addr, u64 size);

	// Host-side (HLE module) event-queue creation and posting. `create_event_queue`
	// is the programmatic form of sys_event_queue_create for modules that need a
	// queue whose key they can later hand back to the guest; it reports EEXIST
	// for a non-zero key already in use. `find_event_queue_by_key` returns the
	// LV2 queue id, or 0 when no live queue owns that key. `post_event` queues an
	// event or delivers it to a blocked receiver; it returns false when the queue
	// is gone or full.
	s32 create_event_queue(u64 ipc_key, u32 type, u32 size, u32& id);
	s32 find_event_queue_by_key(u64 ipc_key) const;
	bool post_event(u32 queue_id, const KernelEvent& e);

	std::size_t mmap_area_count() const;   // reserved mapper-window areas
	const KernelMmapArea& mmap_area_at(std::size_t i) const;
	std::size_t mmap_shm_count() const;    // live shared-memory objects
	const KernelMmapShm& mmap_shm_at(std::size_t i) const;
	std::size_t mmap_pf_count() const;     // page-fault notification entries
	const KernelMmapPf& mmap_pf_at(std::size_t i) const;
	std::size_t fs_file_count() const;    // distinct in-memory files
	std::size_t fs_open_fd_count() const; // currently open descriptors
	std::size_t fs_dir_count() const;     // currently open directory descriptors
	std::size_t fs_dir_path_count() const; // explicitly created directories
	bool mount_storage(std::string guest_root, std::string source_root, bool read_only);
	void reset_storage_mounts();
	bool configure_title_storage(std::string title_id,
	                             std::string app_home_source = {},
	                             std::string disc_root = "/dev_bdvd/PS3_GAME");
	void set_storage_seed(StorageSeed seed);
	bool seed_storage_file(std::string path, std::vector<u8> data);
	bool seed_storage_directory(std::string path);
	StorageSeed storage_snapshot();
	const VirtualStorage& storage() const { return storage_; }
	VirtualStorage& storage() { return storage_; }

	// SYS-07 save-data store. The root is
	// `/dev_hdd0/home/00000001/savedata/<TITLE_ID>`; it is empty when no title
	// storage was configured. All access goes through the virtual mount table
	// and writes are recorded in the storage seed so a later boot can reuse
	// them. Names follow RPCS3's sysutil name rules (A-Z, 0-9, '-', '_').
	std::string save_data_root() const;
	bool save_data_directory_exists(std::string_view dir_name) const;
	bool save_data_write_file(std::string_view dir_name, std::string_view file_name,
	                          std::vector<u8> data);
	bool save_data_read_file(std::string_view dir_name, std::string_view file_name,
	                         std::vector<u8>& out);
	bool save_data_delete(std::string_view dir_name);
	std::vector<std::string> save_data_directories() const;
	u32 save_data_size_kb(std::string_view dir_name);

	std::size_t prx_module_count() const; // loaded PRX modules
	const KernelPrxModule& prx_module_at(std::size_t i) const;

	// Virtual guest-system clock (nanoseconds) used by timers and usleep/sleep.
	// Defaults to 0 and is reset by `run`; `set_step_time` optionally advances
	// it once per executed guest instruction (0 = only explicit sleeps).
	u64 guest_time() const;
	void set_step_time(u64 ns);
	u64 step_time() const;
	const KernelPerformanceCounters& performance_counters() const;


	// Process state backing sys_process_getpid / sys_process_exit.
	u32 pid() const;
	void set_pid(u32 pid);
	s32 exit_code() const;
	void set_exit_code(s32 code);

	// SDK version backing sys_process_get_sdk_version. Defaults to 0 (a plain
	// ELF has no SELF to source it from); a future loader may call the setter.
	u32 process_sdk_version() const;
	void set_process_sdk_version(u32 v);

	// Clock used by sys_time_get_current_time (defaults to the host clock).
	void set_clock(NowFn fn);
	NowFn clock() const;

	// Byte sink for sys_tty_write (defaults to host stderr, like real LV2).
	void set_console(std::ostream* out);
	std::ostream* console() const;

	// Process TLS image backing sys 60/61 (PT_TLS filesz/memsz). A loader (or
	// a test) registers this before creating user threads; `mem_size` is forced
	// at least `seg_size` so callers may pass a raw ELF PT_TLS pair as-is.
	void set_process_tls(u32 seg_size, u32 mem_size);

	// sysPrxForUser's sys_initialize_tls(main_thread_id, image_addr,
	// image_size, mem_size), called after the loader hands control to the
	// guest. It allocates the calling thread's TLS block using the supplied
	// PT_TLS image, records those sizes as the process image for later
	// threads, and points r13 at the PPC64 thread pointer (block + 0x7030),
	// so static TLS variables sit at negative offsets from r13. A non-zero r13
	// means the thread is already initialized and the call is a no-op.
	u32 initialize_process_tls(ppu::PpuState& s, u32 seg_ea, u32 seg_size, u32 mem_size);

	// Guest-visible monotonic microseconds derived from the clock installed
	// with set_clock (the value sysPrxForUser's sys_time_get_system_time
	// returns).
	u64 system_time_us() const;

	// Id of the executing virtual thread, used by module-level
	// sys_ppu_thread_get_id. A bare kernel with no scheduler table reports 0.
	u32 current_thread_id() const;

	// sysPrxForUser wrapper for sys_lwmutex_create(lwmutex, attr). Validates the
	// attribute block, registers the kernel lwmutex, and fills the guest control
	// block the way the reference's PRX wrapper does.
	u32 sys_lwmutex_create_prx(ppu::PpuState& s, u32 lwmutex_ea, u32 attr_ea);
	u32 sys_lwmutex_lock_prx(ppu::PpuState& s, u32 lwmutex_ea, u64 timeout);
	u32 sys_lwmutex_trylock_prx(ppu::PpuState& s, u32 lwmutex_ea);
	u32 sys_lwmutex_unlock_prx(ppu::PpuState& s, u32 lwmutex_ea);
	u32 sys_lwmutex_destroy_prx(ppu::PpuState& s, u32 lwmutex_ea);

	// sysPrxForUser wrapper for sys_lwcond_create(lwcond, lwmutex, attr). The
	// reference pairs the LV2 lwcond with the lwmutex's sleep queue and fills
	// the guest control block; the remaining lwcond operations translate to
	// the matching _sys_lwcond_* syscalls.
	u32 sys_lwcond_create_prx(ppu::PpuState& s, u32 lwcond_ea, u32 lwmutex_ea,
	                          u32 attr_ea);
	u32 sys_lwcond_destroy_prx(ppu::PpuState& s, u32 lwcond_ea);
	u32 sys_lwcond_wait_prx(ppu::PpuState& s, u32 lwcond_ea, u64 timeout);
	u32 sys_lwcond_signal_prx(ppu::PpuState& s, u32 lwcond_ea);
	u32 sys_lwcond_signal_all_prx(ppu::PpuState& s, u32 lwcond_ea);

	// sys_fs module wrappers (RPCS3 `Emu/Cell/Modules/cellFs.cpp`). The guest
	// imports these as cellFs* but the module is named `sys_fs`; each wrapper
	// translates the PRX argument layout to the matching sys_fs_* syscall.
	u32 cell_fs_open_prx(ppu::PpuState& s, u32 path_ea, s32 flags, u32 fd_ea,
	                     u32 arg_ea, u64 size);
	u32 cell_fs_read_prx(ppu::PpuState& s, u32 fd, u32 buf_ea, u64 nbytes,
	                     u32 nread_ea);
	u32 cell_fs_write_prx(ppu::PpuState& s, u32 fd, u32 buf_ea, u64 nbytes,
	                      u32 nwrite_ea);
	u32 cell_fs_close_prx(ppu::PpuState& s, u32 fd);
	u32 cell_fs_lseek_prx(ppu::PpuState& s, u32 fd, s64 offset, u32 whence,
	                      u32 pos_ea);
	u32 cell_fs_fstat_prx(ppu::PpuState& s, u32 fd, u32 stat_ea);
	u32 cell_fs_stat_prx(ppu::PpuState& s, u32 path_ea, u32 stat_ea);
	u32 cell_fs_mkdir_prx(ppu::PpuState& s, u32 path_ea, u32 mode);
	u32 cell_fs_fsync_prx(ppu::PpuState& s, u32 fd);
	u32 cell_fs_ftruncate_prx(ppu::PpuState& s, u32 fd, u64 size);

	// sysPrxForUser process-exit hooks. Each is a one-shot global slot: the
	// reference's `_sys_process_atexitspawn`/`_sys_process_at_Exitspawn` only
	// store the first function they see.
	u32 process_atexitspawn_prx(u64 func);
	u32 process_at_exitspawn_prx(u64 func);
	u32 sys_heap_create_heap();
	u32 sys_heap_delete_heap(u32 heap);
	u32 sys_heap_malloc(u32 heap, u32 size);
	u32 sys_heap_free(u32 heap, u32 addr);
	u32 sys_strlen(ppu::PpuState& s, u32 ea);

	// cellGcmSys HLE. Guest command-buffer submissions are decoded by the RSX
	// command processor; draw calls are counted until a renderer is attached.
	u32 cell_gcm_init_body(ppu::PpuState& s, u32 context_ea, u32 cmd_size,
	                       u32 io_size, u32 io_addr);
	u32 cell_gcm_callback(ppu::PpuState& s, u32 context_ea, u32 count);
	u32 cell_gcm_address_to_offset(ppu::PpuState& s, u32 address, u32 offset_ea);
	u32 cell_gcm_get_configuration(ppu::PpuState& s, u32 config_ea);
	u32 cell_gcm_get_control_register() const;
	u32 cell_gcm_get_label_address(u32 index) const;
	u64 cell_gcm_get_time_stamp(u32 index) const;
	u32 cell_gcm_get_default_command_word_size() const;
	u32 cell_gcm_get_default_segment_word_size() const;
	u32 cell_gcm_set_default_fifo_size(u32 buffer_size, u32 segment_size);
	u32 cell_gcm_set_display_buffer(u32 id, u32 offset, u32 pitch,
	                                u32 width, u32 height);
	u32 cell_gcm_get_flip_status() const;
	u32 cell_gcm_reset_flip_status();
	u32 cell_gcm_set_flip_mode(u32 mode);
	void cell_gcm_set_vblank_handler(u32 handler_ea)
	{
		gcm_vblank_handler_ea_ = handler_ea;
		gcm_next_vblank_ns_ = handler_ea != 0 ? guest_time_ns_ + gcm_vblank_period_ns_ : 0;
	}
	void cell_gcm_set_flip_handler(u32 handler_ea) { gcm_flip_handler_ea_ = handler_ea; }
	void cell_gcm_set_user_handler(u32 handler_ea) { gcm_user_handler_ea_ = handler_ea; }
	u32 cell_gcm_vblank_handler() const { return gcm_vblank_handler_ea_; }
	u32 cell_gcm_flip_handler() const { return gcm_flip_handler_ea_; }
	u32 cell_gcm_get_tiled_pitch_size(u32 size) const;
	u32 cell_gcm_set_tile_info(u32 index, u32 location, u32 offset, u32 size,
	                           u32 pitch, u32 comp, u32 base, u32 bank);
	u32 cell_gcm_bind_tile(u32 index);
	u32 cell_gcm_unbind_tile(u32 index);
	const std::array<GcmTileInfo, 15>& cell_gcm_tiles() const { return gcm_tiles_; }
	u32 cell_gcm_bind_zcull(u32 index, u32 offset, u32 width, u32 height,
	                        u32 cull_start, u32 z_format, u32 aa_format,
	                        u32 zcull_dir, u32 zcull_format, u32 s_func,
	                        u32 s_ref, u32 s_mask);
	u32 cell_gcm_unbind_zcull(u32 index);
	const std::array<GcmZcullInfo, 8>& cell_gcm_zculls() const { return gcm_zculls_; }
	u32 cell_gcm_map_main_memory(ppu::PpuState& s, u32 ea, u32 size, u32 offset_ea);
	const std::vector<GcmMainMemoryMapping>& cell_gcm_main_mappings() const
	{
		return gcm_main_mappings_;
	}
	u32 cell_gcm_set_flip_command(ppu::PpuState& s, u32 ctx_ea, u32 id);
	u32 cell_gcm_set_flip_command_with_wait_label(ppu::PpuState& s, u32 ctx_ea, u32 id,
	                                              u32 label_index, u32 label_value);
	u32 cell_gcm_func15(u32 ctx_ea);
	u64 cell_gcm_draw_calls() const { return gcm_draw_calls_; }
	u64 cell_gcm_vertex_bytes() const { return gcm_vertex_bytes_; }
	u64 cell_gcm_index_values() const { return gcm_index_values_; }
	u64 cell_gcm_flip_count() const { return gcm_flip_count_; }
	u64 cell_gcm_run_ns() const { return gcm_frame_timing_.run_ns(); }
	u64 cell_gcm_max_frame_gap_ns() const { return gcm_frame_timing_.max_gap_ns(); }
	u64 cell_gcm_average_frame_gap_ns() const { return gcm_frame_timing_.average_gap_ns(); }
	u64 cell_gcm_command_trace_entries() const
	{
		return gcm_pipeline_ ? gcm_pipeline_->command_trace().total_entries() : 0;
	}
	u64 cell_gcm_command_trace_dropped() const
	{
		return gcm_pipeline_ ? gcm_pipeline_->command_trace().dropped_entries() : 0;
	}
	std::string cell_gcm_stats_json() const;
	std::string cell_gcm_command_trace_json() const;
	std::string cell_gcm_first_shader_capture() const
	{
		return gcm_pipeline_ && gcm_pipeline_->shader_capture().captured()
			? gcm_pipeline_->shader_capture().json() : std::string{};
	}
	std::string cell_gcm_first_cpu_frame_ppm() const
	{
		return gcm_pipeline_ ? gcm_pipeline_->shader_capture().first_cpu_frame_ppm() : std::string{};
	}

	// cellSysutil HLE. cellVideoOut* exports are registered under cellSysutil
	// (RPCS3 `cellVideoOut.cpp`); the sample only needs the primary output.
	u32 cell_video_out_get_state(ppu::PpuState& s, u32 video_out,
	                             u32 device_index, u32 state_ea);
	u32 cell_video_out_get_resolution(ppu::PpuState& s, u32 resolution_id,
	                                  u32 resolution_ea);
	u32 cell_video_out_configure(ppu::PpuState& s, u32 video_out,
	                             u32 config_ea, u32 option_ea,
	                             u32 wait_for_event);
	u32 cell_sysutil_register_callback(u32 slot, u32 func, u32 userdata);
	u32 cell_sysutil_unregister_callback(u32 slot);
	u32 sysutil_send_system_cmd(u64 status, u64 param);
	u32 sysutil_host_drawing_begin();
	u32 sysutil_host_drawing_end();
	u32 sysutil_host_open_system_menu();
	u32 sysutil_host_close_system_menu();
	u32 sysutil_host_request_exit_game();
	u32 cell_sysutil_check_callback(ppu::PpuState& s);
	u32 cell_sysutil_get_system_param_int(ppu::PpuState& s, u32 id, u32 value_ea);
	u32 cell_sysutil_get_system_param_string(ppu::PpuState& s, u32 id,
	                                         u32 buf_ea, u64 size);
	u32 cell_game_boot_check(ppu::PpuState& s, u32 type_ea, u32 attributes_ea,
	                         u32 size_ea, u32 dir_name_ea);
	u32 cell_game_data_check(ppu::PpuState& s, u32 type, u32 dir_name_ea,
	                         u32 size_ea);
	u32 cell_game_get_param_int(ppu::PpuState& s, u32 id, u32 value_ea);
	u32 cell_game_get_param_string(ppu::PpuState& s, u32 id, u32 buf_ea,
	                               u64 size);
	u32 cell_game_content_permit(ppu::PpuState& s, u32 content_info_ea,
	                             u32 usrdir_ea);
	u32 cell_save_data_get_list_item(ppu::PpuState& s, u32 user_id,
	                                 u32 dir_name_ea, u32 dir_stat_ea,
	                                 u32 sys_file_param_ea, u32 bind_ea,
	                                 u32 size_kb_ea);
	u32 cell_save_data_auto(ppu::PpuState& s, bool load, u32 version,
	                        u32 dir_name_ea, u32 err_dialog, u32 set_buf_ea,
	                        u32 func_stat, u32 func_file, u32 container,
	                        u32 userdata, u32 user_id = 0);
	u32 cell_save_data_fixed(ppu::PpuState& s, bool load, u32 version,
	                         u32 set_list_ea, u32 set_buf_ea, u32 func_fixed,
	                         u32 func_stat, u32 func_file, u32 container,
	                         u32 userdata, u32 user_id = 0);
	u32 cell_save_data_list(ppu::PpuState& s, bool load, u32 version,
	                        u32 set_list_ea, u32 set_buf_ea, u32 func_list,
	                        u32 func_stat, u32 func_file, u32 container,
	                        u32 userdata, u32 user_id = 0);
	u32 cell_save_data_list_auto(ppu::PpuState& s, bool load, u32 version,
	                             u32 err_dialog, u32 set_list_ea,
	                             u32 set_buf_ea, u32 func_fixed,
	                             u32 func_stat, u32 func_file, u32 container,
	                             u32 userdata, u32 user_id = 0);
	u32 cell_save_data_fixed_delete(ppu::PpuState& s, u32 set_list_ea,
	                                u32 set_buf_ea, u32 func_fixed,
	                                u32 func_done, u32 container,
	                                u32 userdata, u32 user_id = 0);
	u32 cell_save_data_list_delete(ppu::PpuState& s, u32 set_list_ea,
	                               u32 set_buf_ea, u32 func_list,
	                               u32 func_done, u32 container,
	                               u32 userdata, u32 user_id = 0);
	u32 cell_save_data_delete(u32 container);
	u32 video_out_resolution_id() const;
	u32 video_out_aspect() const;
	u32 video_out_pitch() const;
	u32 sysutil_callback(u32 slot) const;
	u32 sysutil_callback_userdata(u32 slot) const;
	u64 sysutil_callback_read_count() const;
	std::size_t sysutil_pending_callback_count() const;
	std::vector<u64> sysutil_pending_statuses() const;
	bool sysutil_host_drawing_active() const { return sysutil_host_drawing_active_; }
	bool sysutil_host_menu_active() const { return sysutil_host_menu_active_; }
	bool sysutil_host_exit_requested() const { return sysutil_host_exit_requested_; }


	// Process table (spawn model). `process_count`/`process_at` mirror the fs
	// introspection accessors; `current_pid` is the pid of the executing thread
	// (falling back to `pid_` when no scheduler table exists).
	std::size_t process_count() const;
	const PpuProcess& process_at(std::size_t i) const;
	u32 current_pid() const;

	// Spawn image backing _sys_process_spawn (21). The host registers the child
	// image (a big-endian PPU64 ET_EXEC) before `run`; the syscall consumes it
	// on success (one-shot). `name` labels the process record / its primary
	// thread. Empty image -> the spawn syscall reports CELL_ENOENT.
	void set_spawn_image(std::vector<u8> bytes, std::string name = {});
	bool has_spawn_image() const;
	const std::vector<u8>& spawn_image() const;
	const std::string& spawn_image_name() const;

	// Title id backing _sys_process_get_paramsfo (30). Empty (default) makes
	// the syscall report CELL_ENOENT; otherwise up to the first 9 characters
	// are copied to guest buffer+1 (rpcs3 contract).
	void set_title_id(std::string id);
	const std::string& title_id() const;

	// Root permission (_sys_game_set_system_sw_version gate). RPCS3 derives
	// it from the SELF's ps3_process_info; CellForge runs plain ELFs (no
	// root) by default and hosts may grant it for ROOT-only syscalls.
	void set_root_permission(bool root);
	bool root_permission() const;

	// sys_game services state (_sys_game_*): the watchdog timer state, the
	// console system sw version, and the 16-byte board-storage flash window.
	// Read accessors expose state for tests / hosts (no persistence).
	bool watchdog_active() const;
	u64 watchdog_timeout() const; // scaled value rpcs3 stores (timeout_ms * 1e6 & -64)
	u64 system_sw_version() const;
	const std::array<u8, kGameBoardStorageSize>& board_storage() const;

	// Marks a child process record terminated (alive=false, exit_status set),
	// which is how a non-root process's primary threads and sys_process_exit
	// signal completion. The root process (pid == pid()) never goes through
	// this: its exit is the run's ProcessExit path.
	void mark_process_exited(u32 pid, s32 status);

private:
	bool run_guest_callback(ppu::PpuState& caller, u32 func, u64 arg0,
	                        u64 arg1 = 0, u64 arg2 = 0);
	u32 save_data_callback_flow(ppu::PpuState& s, bool load,
	                            std::string_view dir_name, u32 set_buf_ea,
	                            u32 func_stat, u32 func_file,
	                            u32 userdata);
	u32 save_data_selection_flow(ppu::PpuState& s, bool fixed,
	                             u32 set_list_ea, u32 set_buf_ea,
	                             u32 callback, u32 userdata,
	                             std::vector<std::string>& selected,
	                             bool& completed);
	u32 save_data_delete_with_done(ppu::PpuState& s,
	                               const std::vector<std::string>& dirs,
	                               u32 func_done, u32 userdata);
	static bool valid_save_data_user(u32 user_id);
	bool ensure_gcm_label_area(ppu::PpuState& s);
	void publish_gcm_frame(u32 id);
	void service_gcm_vblank(ppu::PpuState& s);
	void write_gcm_label(ppu::PpuState& s, u32 offset, u32 value);
	u32 read_gcm_label(ppu::PpuState& s, u32 offset) const;
	void process_gcm_sync_events(ppu::PpuState& s, const std::vector<rsx::SyncEvent>& events);
	void retry_gcm_pending_semaphores(ppu::PpuState& s);
	bool consume_gcm_commands(ppu::PpuState& s, u32 current_ea);
	bool service_gcm(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_create(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_exit(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_yield(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_join(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_detach(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_set_priority(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_get_priority(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_get_stack_information(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_get_join_state(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_rename(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_recover_page_fault(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_get_page_fault_context(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_stop(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_restart(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_create_debug(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_start(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_atexitspawn(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_atexitregister(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_atexitunregister(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_initialize_tls(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_destroy_tls(ppu::PpuState& s);

	// Atexit drain helpers (called only with `current_` valid): `arm` plants a
	// 2-word trampoline on the exiting thread's stack and jumps it into
	// `h.func`; `spawn` launches the hook's dedicated thread.
	bool arm_atexit_inline(ppu::PpuState& c, const PpuVirtualThread::AtexitEntry& h);
	void spawn_atexit_thread(const PpuVirtualThread& parent, const PpuVirtualThread::AtexitEntry& h);

	DispatchResult handle_process_wait_for_child(ppu::PpuState& s);
	DispatchResult handle_process_get_status(ppu::PpuState& s);
	DispatchResult handle_process_detach_child(ppu::PpuState& s);
	DispatchResult handle_process_is_spu_lock_line_reservation_address(ppu::PpuState& s);
	DispatchResult handle_process_kill(ppu::PpuState& s);
	DispatchResult handle_process_wait_for_child2(ppu::PpuState& s);
	DispatchResult handle_process_exit2(ppu::PpuState& s);

	// sys_game services (_sys_game_*: syscalls 372-376 / 383 / 410-412, RPCS3
	// `Emu/Cell/lv2/sys_game.cpp`): system watchdog, console sw version,
	// temperature (CELL_OK no-op) and the board-storage / rtc status reads.
	DispatchResult handle_game_watchdog_start(ppu::PpuState& s);
	DispatchResult handle_game_watchdog_stop(ppu::PpuState& s);
	DispatchResult handle_game_watchdog_clear(ppu::PpuState& s);
	DispatchResult handle_game_set_system_sw_version(ppu::PpuState& s);
	DispatchResult handle_game_get_system_sw_version(ppu::PpuState& s);
	DispatchResult handle_game_get_temperature(ppu::PpuState& s);
	DispatchResult handle_game_board_storage_read(ppu::PpuState& s);
	DispatchResult handle_game_board_storage_write(ppu::PpuState& s);
	DispatchResult handle_game_get_rtc_status(ppu::PpuState& s);
	DispatchResult handle_process_get_id(ppu::PpuState& s);
	DispatchResult handle_process_get_number_of_object(ppu::PpuState& s);
	DispatchResult handle_process_getppid(ppu::PpuState& s);
	DispatchResult handle_process_get_sdk_version(ppu::PpuState& s);
	DispatchResult handle_process_get_paramsfo(ppu::PpuState& s);
	DispatchResult handle_process_get_ppu_guid(ppu::PpuState& s);
	DispatchResult handle_process_spawn(ppu::PpuState& s);

	DispatchResult handle_memory_container_create(ppu::PpuState& s);
	DispatchResult handle_memory_allocate(ppu::PpuState& s);
	DispatchResult handle_memory_free(ppu::PpuState& s);
	DispatchResult handle_memory_get_user_memory_size(ppu::PpuState& s);
	DispatchResult handle_memory_container_destroy(ppu::PpuState& s);
	DispatchResult handle_memory_container_get_size(ppu::PpuState& s);
	DispatchResult handle_memory_container_destroy_parent(ppu::PpuState& s);
	DispatchResult handle_memory_allocate_from_container(ppu::PpuState& s);
	DispatchResult handle_memory_get_page_attribute(ppu::PpuState& s);
	DispatchResult handle_memory_null_noop(ppu::PpuState& s);

	DispatchResult handle_mmapper_allocate_address(ppu::PpuState& s);
	DispatchResult handle_mmapper_allocate_fixed_address(ppu::PpuState& s);
	DispatchResult handle_mmapper_free_address(ppu::PpuState& s);
	DispatchResult handle_mmapper_allocate_shared_memory(ppu::PpuState& s);
	DispatchResult handle_mmapper_allocate_shared_memory_ext(ppu::PpuState& s);
	DispatchResult handle_mmapper_allocate_shared_memory_from_container(ppu::PpuState& s);
	DispatchResult handle_mmapper_allocate_shared_memory_from_container_ext(ppu::PpuState& s);
	DispatchResult handle_mmapper_free_shared_memory(ppu::PpuState& s);
	DispatchResult handle_mmapper_map_shared_memory(ppu::PpuState& s);
	DispatchResult handle_mmapper_unmap_shared_memory(ppu::PpuState& s);
	DispatchResult handle_mmapper_search_and_map(ppu::PpuState& s);
	DispatchResult handle_mmapper_set_shared_memory_flag(ppu::PpuState& s);
	DispatchResult handle_mmapper_get_shared_memory_attribute(ppu::PpuState& s);
	DispatchResult handle_mmapper_change_address_access_right(ppu::PpuState& s);
	DispatchResult handle_mmapper_enable_page_fault_notification(ppu::PpuState& s);

	DispatchResult handle_fs_open(ppu::PpuState& s);
	DispatchResult handle_fs_read(ppu::PpuState& s);
	DispatchResult handle_fs_write(ppu::PpuState& s);
	DispatchResult handle_fs_close(ppu::PpuState& s);
	DispatchResult handle_fs_opendir(ppu::PpuState& s);
	DispatchResult handle_fs_readdir(ppu::PpuState& s);
	DispatchResult handle_fs_closedir(ppu::PpuState& s);
	DispatchResult handle_fs_stat(ppu::PpuState& s);
	DispatchResult handle_fs_fstat(ppu::PpuState& s);
	DispatchResult handle_fs_lseek(ppu::PpuState& s);
	DispatchResult handle_fs_truncate(ppu::PpuState& s);
	DispatchResult handle_fs_ftruncate(ppu::PpuState& s);
	DispatchResult handle_fs_link(ppu::PpuState& s);
	DispatchResult handle_fs_mkdir(ppu::PpuState& s);
	DispatchResult handle_fs_rename(ppu::PpuState& s);
	DispatchResult handle_fs_rmdir(ppu::PpuState& s);
	DispatchResult handle_fs_unlink(ppu::PpuState& s);
	DispatchResult handle_fs_utime(ppu::PpuState& s);
	DispatchResult handle_fs_access(ppu::PpuState& s);
	DispatchResult handle_fs_fget_block_size(ppu::PpuState& s);
	DispatchResult handle_fs_get_block_size(ppu::PpuState& s);
	DispatchResult handle_fs_test(ppu::PpuState& s);
	DispatchResult handle_fs_fsync(ppu::PpuState& s);
	DispatchResult handle_fs_fcntl(ppu::PpuState& s);

	DispatchResult handle_prx_load_module(ppu::PpuState& s);
	DispatchResult handle_prx_get_module_id_by_address(ppu::PpuState& s);
	DispatchResult handle_prx_load_module_by_fd(ppu::PpuState& s);
	DispatchResult handle_prx_load_module_on_memcontainer_by_fd(ppu::PpuState& s);
	DispatchResult handle_prx_load_module_list(ppu::PpuState& s);
	DispatchResult handle_prx_load_module_list_on_memcontainer(ppu::PpuState& s);
	DispatchResult handle_prx_get_ppu_guid(ppu::PpuState& s);
	DispatchResult handle_prx_load_module_on_memcontainer(ppu::PpuState& s);
	DispatchResult handle_prx_start_module(ppu::PpuState& s);
	DispatchResult handle_prx_stop_module(ppu::PpuState& s);
	DispatchResult handle_prx_unload_module(ppu::PpuState& s);
	DispatchResult handle_prx_get_module_list(ppu::PpuState& s);
	DispatchResult handle_prx_get_module_info(ppu::PpuState& s);
	DispatchResult handle_prx_get_module_id_by_name(ppu::PpuState& s);
	DispatchResult handle_prx_start(ppu::PpuState& s);
	DispatchResult handle_prx_stop(ppu::PpuState& s);

	DispatchResult handle_mutex_create(ppu::PpuState& s);
	DispatchResult handle_mutex_destroy(ppu::PpuState& s);
	DispatchResult handle_mutex_lock(ppu::PpuState& s);
	DispatchResult handle_mutex_trylock(ppu::PpuState& s);
	DispatchResult handle_mutex_unlock(ppu::PpuState& s);
	DispatchResult handle_cond_create(ppu::PpuState& s);
	DispatchResult handle_cond_destroy(ppu::PpuState& s);
	DispatchResult handle_cond_wait(ppu::PpuState& s);
	DispatchResult handle_cond_signal(ppu::PpuState& s);
	DispatchResult handle_cond_signal_all(ppu::PpuState& s);
	DispatchResult handle_cond_signal_to(ppu::PpuState& s);

	DispatchResult handle_semaphore_create(ppu::PpuState& s);
	DispatchResult handle_semaphore_destroy(ppu::PpuState& s);
	DispatchResult handle_semaphore_wait(ppu::PpuState& s);
	DispatchResult handle_semaphore_trywait(ppu::PpuState& s);
	DispatchResult handle_semaphore_post(ppu::PpuState& s);
	DispatchResult handle_semaphore_get_value(ppu::PpuState& s);

	DispatchResult handle_rwlock_create(ppu::PpuState& s);
	DispatchResult handle_rwlock_destroy(ppu::PpuState& s);
	DispatchResult handle_rwlock_rlock(ppu::PpuState& s);
	DispatchResult handle_rwlock_tryrlock(ppu::PpuState& s);
	DispatchResult handle_rwlock_runlock(ppu::PpuState& s);
	DispatchResult handle_rwlock_wlock(ppu::PpuState& s);
	DispatchResult handle_rwlock_trywlock(ppu::PpuState& s);
	DispatchResult handle_rwlock_wunlock(ppu::PpuState& s);

	DispatchResult handle_event_queue_create(ppu::PpuState& s);
	DispatchResult handle_event_queue_destroy(ppu::PpuState& s);
	DispatchResult handle_event_queue_receive(ppu::PpuState& s);
	DispatchResult handle_event_queue_tryreceive(ppu::PpuState& s);
	DispatchResult handle_event_queue_drain(ppu::PpuState& s);
	DispatchResult handle_event_port_create(ppu::PpuState& s);
	DispatchResult handle_event_port_destroy(ppu::PpuState& s);
	DispatchResult handle_event_port_connect_local(ppu::PpuState& s);
	DispatchResult handle_event_port_disconnect(ppu::PpuState& s);
	DispatchResult handle_event_port_send(ppu::PpuState& s);

	DispatchResult handle_event_flag_create(ppu::PpuState& s);
	DispatchResult handle_event_flag_destroy(ppu::PpuState& s);
	DispatchResult handle_event_flag_wait(ppu::PpuState& s);
	DispatchResult handle_event_flag_trywait(ppu::PpuState& s);
	DispatchResult handle_event_flag_set(ppu::PpuState& s);
	DispatchResult handle_event_flag_clear(ppu::PpuState& s);
	DispatchResult handle_event_flag_cancel(ppu::PpuState& s);
	DispatchResult handle_event_flag_get(ppu::PpuState& s);

	DispatchResult handle_lwmutex_create(ppu::PpuState& s);
	DispatchResult handle_lwmutex_destroy(ppu::PpuState& s);
	DispatchResult handle_lwmutex_lock(ppu::PpuState& s);
	DispatchResult handle_lwmutex_unlock(ppu::PpuState& s);
	DispatchResult handle_lwmutex_trylock(ppu::PpuState& s);
	DispatchResult handle_lwmutex_unlock2(ppu::PpuState& s);

	DispatchResult handle_lwcond_create(ppu::PpuState& s);
	DispatchResult handle_lwcond_destroy(ppu::PpuState& s);
	DispatchResult handle_lwcond_queue_wait(ppu::PpuState& s);
	DispatchResult handle_lwcond_signal(ppu::PpuState& s);
	DispatchResult handle_lwcond_signal_all(ppu::PpuState& s);

	DispatchResult handle_timer_create(ppu::PpuState& s);
	DispatchResult handle_timer_destroy(ppu::PpuState& s);
	DispatchResult handle_timer_get_information(ppu::PpuState& s);
	DispatchResult handle_timer_start(ppu::PpuState& s);
	DispatchResult handle_timer_stop(ppu::PpuState& s);
	DispatchResult handle_timer_connect_event_queue(ppu::PpuState& s);
	DispatchResult handle_timer_disconnect_event_queue(ppu::PpuState& s);
	DispatchResult handle_timer_usleep(ppu::PpuState& s);
	DispatchResult handle_timer_sleep(ppu::PpuState& s);

	DispatchResult handle_interrupt_tag_create(ppu::PpuState& s);
	DispatchResult handle_interrupt_tag_destroy(ppu::PpuState& s);
	DispatchResult handle_interrupt_thread_establish(ppu::PpuState& s);
	DispatchResult handle_interrupt_thread_eoi(ppu::PpuState& s);
	DispatchResult handle_interrupt_thread_disestablish(ppu::PpuState& s);

	DispatchResult handle_spu_initialize(ppu::PpuState& s);
	DispatchResult handle_raw_spu_create(ppu::PpuState& s);
	DispatchResult handle_raw_spu_destroy(ppu::PpuState& s);
	DispatchResult handle_raw_spu_create_interrupt_tag(ppu::PpuState& s);
	DispatchResult handle_raw_spu_set_int_mask(ppu::PpuState& s);
	DispatchResult handle_raw_spu_get_int_mask(ppu::PpuState& s);
	DispatchResult handle_raw_spu_set_int_stat(ppu::PpuState& s);
	DispatchResult handle_raw_spu_get_int_stat(ppu::PpuState& s);
	DispatchResult handle_raw_spu_read_puint_mb(ppu::PpuState& s);
	DispatchResult handle_raw_spu_set_spu_cfg(ppu::PpuState& s);
	DispatchResult handle_raw_spu_get_spu_cfg(ppu::PpuState& s);
	DispatchResult handle_spu_thread_set_argument(ppu::PpuState& s);
	DispatchResult handle_spu_thread_group_start_on_exit(ppu::PpuState& s);
	DispatchResult handle_spu_unsupported(ppu::PpuState& s);
	DispatchResult handle_trace_stub(ppu::PpuState& s);
	DispatchResult handle_dbg_stub(ppu::PpuState& s);
	DispatchResult handle_isolated_spu_create_interrupt_tag(ppu::PpuState& s);
	DispatchResult handle_isolated_spu_set_int_mask(ppu::PpuState& s);
	DispatchResult handle_isolated_spu_get_int_mask(ppu::PpuState& s);
	DispatchResult handle_isolated_spu_set_int_stat(ppu::PpuState& s);
	DispatchResult handle_isolated_spu_get_int_stat(ppu::PpuState& s);
	DispatchResult handle_isolated_spu_read_puint_mb(ppu::PpuState& s);
	DispatchResult handle_vm_memory_map(ppu::PpuState& s);
	DispatchResult handle_vm_unmap(ppu::PpuState& s);
	DispatchResult handle_vm_append_memory(ppu::PpuState& s);
	DispatchResult handle_vm_return_memory(ppu::PpuState& s);
	DispatchResult handle_vm_lock(ppu::PpuState& s);
	DispatchResult handle_vm_unlock(ppu::PpuState& s);
	DispatchResult handle_vm_touch(ppu::PpuState& s);
	DispatchResult handle_vm_flush(ppu::PpuState& s);
	DispatchResult handle_vm_invalidate(ppu::PpuState& s);
	DispatchResult handle_vm_store(ppu::PpuState& s);
	DispatchResult handle_vm_sync(ppu::PpuState& s);
	DispatchResult handle_vm_test(ppu::PpuState& s);
	DispatchResult handle_vm_get_statistics(ppu::PpuState& s);
	DispatchResult handle_vm_memory_map_different(ppu::PpuState& s);

	s32 find_thread(u32 id) const;   // index into `threads_`, or -1
	s32 find_process(u32 pid) const; // index into `processes_`, or -1
	s32 find_mutex(u32 id) const;    // index into `mutexes_`, or -1
	s32 find_cond(u32 id) const;     // index into `conds_`, or -1
	s32 find_sem(u32 id) const;      // index into `semaphores_`, or -1
	s32 find_rwlock(u32 id) const;   // index into `rwlocks_`, or -1
	s32 find_event_queue(u32 id) const; // index into `event_queues_`, or -1
	s32 find_event_port(u32 id) const;  // index into `event_ports_`, or -1
	s32 find_event_flag(u32 id) const;  // index into `event_flags_`, or -1
	s32 find_lwmutex(u32 id) const;     // index into `lwmutexes_`, or -1
	s32 find_lwcond(u32 id) const;      // index into `lwconds_`, or -1
	s32 find_timer(u32 id) const;       // index into `timers_`, or -1
	s32 find_int_tag(u32 id) const;     // index into `int_tags_`, or -1
	s32 find_int_serv(u32 id) const;
	bool collect_spu_interrupts();
	bool arm_interrupt_handler(std::size_t serv_idx);
	void finish_interrupt_handler(std::size_t thread_idx, std::size_t serv_idx);
	void finish_interrupt_thread(std::size_t thread_idx, u32 r13_ea, u32 joiner_idx);
	void complete_interrupt_join(std::size_t serv_idx);
	s32 find_raw_spu(u32 id) const;     // index into `spus_`, or -1
	std::size_t live_raw_spu_count() const; // live non-isolated spus (g_raw_spu_ctr)
	void complete_joins(u32 exited_idx); // resume joiners of an exited thread
	void complete_process_waits(u32 dead_pid, s32 status); // resume wait_for_child
	u32 pick_next_ready();           // min aged priority, FIFO within a priority
	void rotate_current();           // running thread to the back of ready_
	void remove_current_from_ready();

	// Sync helpers (synchronous cooperative model, no timeouts):
	u32 sync_try_lock(u32 mi, u32 t_idx); // mutex lock attempt (OK/EDEADLK/EBUSY)
	void wake_thread(u32 idx);            // ready again; resumes at sc with OK
	void lwmutex_guest_update(ppu::PpuState& s, const KernelLwmutex& m, u32 owner_tid);
	void wake_due_sleepers();             // re-ready timers whose deadline passed
	void handoff_cond_waiter(u32 cond_i, u32 w); // (re)queue cond waiter on its mutex
	void release_mutex(u32 mi);           // release one hold; transfer or clear

	// Event/timer helpers:
	bool event_queue_post(u32 qi, const KernelEvent& e); // true if accepted
	void timer_fire_due(KernelTimer& t);                 // expire -> queue, reschedule
	void fire_due_timers();                              // sweep all live timers

	// User-memory heap helpers (slice L):
	bool budget_take(u64 amount);      // reserve bytes from the default container
	void budget_refund(u64 amount);    // release bytes back to the default container
	u32 alloc_mem(u64 size, u32 align, u32 cid = 0); // carve a block charged to `cid`, or 0
	bool release_mem(u32 addr);        // free the block at `addr`, refund its container
	void reset_memory();               // reset heap/budget state (ctor + run)
	void subtract_reserved_range(const KernelMemRange& r); // clip a range out of mem_free_

	// Rebuild every kernel table for a fresh run / a `_sys_process_exit2`
	// reboot: threads, sync objects, processes, prx, memory and the mapper.
	// The synthetic VFS and the virtual clock are NOT reset here -- `run`
	// clears those itself for a clean boot, while a reboot keeps the "HDD".
	void reset_run_state();

	// Detach a slot's register device from the MemorySpace it was attached to and
	// release the SPU. Order matters: `regs` borrows `state`, and the MemorySpace
	// holds a bare pointer to `regs`, so all three have to be unwound explicitly
	// rather than left to member destruction order.
	void release_spu(KernelSpu& spu);

	// File subsystem helpers (slice N):
	s32 find_fs_file(std::string_view path) const; // index into `fs_files_`, or -1
	s32 find_fs_fd(u32 id) const;                  // open fd index, or -1
	void reset_fs();                               // reset fs state (ctor + run)
	void load_storage_seed();
	bool materialize_fs_file(std::size_t index);
	static u64 fs_file_size(const KernelFsFile& file);
	// SYS-07 helpers. `save_data_subpath` validates the RPCS3 name rules and
	// resolves the guest path through `storage_`; it returns the canonical path
	// only when it stays below the title's save root.
	static bool valid_save_data_name(std::string_view name, bool directory);
	bool save_data_subpath(std::string_view dir_name, std::string_view file_name,
	                       std::string& out) const;
	// Drop the open descriptors a dead program left behind while keeping the
	// synthetic VFS (files + explicit directories) for the next program.
	void reset_fs_descriptors();

	// PRX module helpers (slice T):
	void reset_prx();                             // reset module registry (ctor + run)
	void reset_gcm();                             // reset GCM context/config (ctor + run)

	// PRX load core (slice V): validates `flags` (RPCS3 prx_load_module), then
	// resolves `path` against the synthetic VFS and registers a module whose
	// name is the basename, returning its id. A positive error code is returned
	// on failure, so callers spot success by the high bits being clear. When
	// `require_file` is false the VFS existence checks are skipped -- the caller
	// (load-by-fd with a possibly offset-suffixed view path) already proved the
	// backing file exists through an open descriptor.
	u32 prx_register_module(const std::string& path, u64 flags, bool require_file = true);

	// Path helpers (slice Q): a directory exists when it is root, was created
	// with sys_fs_mkdir, or is implied by a stored file; `find_fs_dir_entry`
	// locates an explicitly created directory, or -1.
	bool fs_is_dir(std::string_view path) const;
	s32 find_fs_dir_entry(std::string_view path) const;
	bool fs_dir_has_children(std::string_view path) const;

	// Mapper helpers (slice Z). `find_mmap_area` matches an area base exactly
	// (free_address / search_and_map / enable_page_fault_notification);
	// `find_mmap_area_cover` finds the area containing `addr` (map/unmap).
	s32 find_mmap_area(u32 addr) const;
	s32 find_mmap_area_cover(u32 addr) const;
	s32 find_mmap_shm(u32 id) const;
	void reset_mmapper();                // clears areas/shms/pf entries
	bool mmap_shm_charge(u32 ct, u64 amount); // shared-memory container take (0 = default)
	void mmap_shm_refund(u32 ct, u64 amount); // shared-memory container free

	// Directory helpers (slice O): collect the direct children of `path`
	// (including "." and "..") from the flat file table, sorted by name.
	void collect_fs_dir_entries(std::string_view path,
	                            std::vector<KernelFsDirEntry>& out) const;

	u32 pid_;
	s32 exit_code_;
	u32 process_sdk_version_ = 0; // SYS_PROCESS_PARAM sdk version (0 until a loader sets it)
	u64 process_atexitspawn_ = 0; // sysPrxForUser global, set once
	u64 process_at_exitspawn_ = 0; // sysPrxForUser global, set once
	u32 gcm_context_ea_ = 0;      // guest CellGcmContextData
	u32 gcm_control_ea_ = 0;      // guest CellGcmControl
	u32 gcm_callback_stub_ea_ = 0; // guest trampoline for cellGcmCallback
	u32 gcm_callback_desc_ea_ = 0; // guest function descriptor for the callback
	u32 gcm_label_addr_ = 0;      // guest-visible RSX label area
	std::vector<rsx::SyncEvent> gcm_pending_semaphores_;
	u32 gcm_io_addr_ = 0;         // EA mapped to GCM IO offset 0
	u32 gcm_io_size_ = 0;
	u32 gcm_cmd_begin_ = 0;
	u32 gcm_cmd_end_ = 0;
	u32 gcm_cmd_current_ = 0;
	rsx::FifoControl gcm_fifo_;
	rsx::RsxIomapTable gcm_iomap_;
	std::unique_ptr<rsx::DrawPipeline> gcm_pipeline_;
	u64 gcm_vertex_bytes_ = 0;
	u64 gcm_index_values_ = 0;
	u64 gcm_draw_calls_ = 0;
	u64 gcm_flip_count_ = 0;
	rsx::DrawStatistics gcm_draw_stats_;
	rsx::FrameTiming gcm_frame_timing_;
	u32 gcm_flip_status_ = 0;     // CELL_GCM_DISPLAY_FLIP_STATUS_DONE
	u32 gcm_vblank_handler_ea_ = 0;
	u32 gcm_flip_handler_ea_ = 0;
	u32 gcm_user_handler_ea_ = 0;
	u64 gcm_vblank_period_ns_ = 16'666'667ull;
	u64 gcm_next_vblank_ns_ = 0;
	u64 gcm_vblank_count_ = 0;
	u32 gcm_flip_mode_ = 0;
	std::array<GcmTileInfo, 15> gcm_tiles_{};
	std::array<GcmZcullInfo, 8> gcm_zculls_{};
	std::vector<GcmMainMemoryMapping> gcm_main_mappings_;
	u32 gcm_next_io_page_ = 0;
	u32 gcm_display_offset_[8]{};
	u32 gcm_display_pitch_[8]{};
	u32 gcm_display_width_[8]{};
	u32 gcm_display_height_[8]{};
	u32 video_out_resolution_id_ = kCellVideoOutResolution720;
	u32 video_out_aspect_ = kCellVideoOutAspect16x9;
	u32 video_out_format_ = 0;
	u32 video_out_pitch_ = 1280u * 4u;
	struct SysutilCallbackCall
	{
		u32 func;
		u64 status;
		u64 param;
		u32 userdata;
	};
	u32 sysutil_callbacks_[4]{};
	u32 sysutil_userdata_[4]{};
	std::vector<SysutilCallbackCall> sysutil_pending_callbacks_;
	u64 sysutil_callback_read_count_ = 0;
	bool sysutil_drawing_cb_started_ = false;
	bool sysutil_host_drawing_active_ = false;
	bool sysutil_host_menu_active_ = false;
	bool sysutil_host_exit_requested_ = false;
	std::vector<PpuProcess> processes_; // spawn-model process records (root first)
	u32 next_pid_ = 2;            // pid for the next spawned child (root is pid_)
	std::vector<u8> spawn_image_; // host-registered child image (consumed on spawn)
	std::string spawn_image_name_; // label for the child process / primary thread
	std::string title_id_; // host title id reported by _sys_process_get_paramsfo
	std::string content_dir_; // content root granted by cellGameBootCheck/DataCheck
	bool root_perm_ = false; // ROOT-gated syscalls (rpcs3: has_root_perm on the SELF)
	NowFn clock_;
	std::ostream* console_;

	// ---- game services (_sys_game_*: 372-376 / 383 / 410-412) ----
	bool watchdog_active_ = false;         // watchdog armed (timer is not emulated)
	bool watchdog_needs_restart_ = false;  // restart flag; drained by watchdog_clear
	u64 watchdog_timeout_ns_ = 0;          // rpcs3 scaling: timeout_ms * 1e6, then & -64
	u64 system_sw_version_ = 0;            // console system sw version (ROOT-set)
	std::array<u8, kGameBoardStorageSize> board_storage_{}; // flash window (0xFF default)

	// ---- virtual-thread scheduler (deterministic, cooperative) ----
	std::vector<PpuVirtualThread> threads_;
	std::vector<u32> ready_;              // FIFO queue of runnable thread indices
	u32 current_ = 0;                     // `threads_` index being run
	u32 next_tid_ = 0;                    // id for the next created thread
	u64 stack_cur_ = kStackRegionEnd;     // next free stack byte (grows down)
	u64 quantum_ = 4096;                  // guest instructions per thread slice
	u64 next_host_tick_step_ = 0;         // first slice index for the next host tick
	HostTick host_tick_;                  // optional host work between slices
	FrameCallback frame_callback_;        // optional host presentation on flips
	bool stop_requested_ = false;         // set by a frame callback returning false
	u32 tls_seg_ea_ = 0;                  // PT_TLS image address (sys 60)
	u32 tls_seg_size_ = 0;                // PT_TLS image bytes (set_process_tls)
	u32 tls_mem_size_ = 0;                // PT_TLS mem size incl. BSS (0 = unset)
	std::vector<u32> ppu_breakpoints_;
	std::vector<u32> spu_breakpoints_;
	u32 watch_ea_ = 0;
	u32 watch_bytes_ = 0;
	debug::TraceRecorder trace_;

	// ---- LV2 sync objects (sys_mutex_* / sys_cond_* / sys_semaphore_* / rwlock)
	std::vector<KernelMutex> mutexes_;
	std::vector<KernelCond> conds_;
	std::vector<KernelSem> semaphores_;
	std::vector<KernelRwlock> rwlocks_;
	std::vector<KernelEventQueue> event_queues_;
	std::vector<KernelEventPort> event_ports_;
	std::vector<KernelEventFlag> event_flags_;
	std::vector<KernelLwmutex> lwmutexes_;
	std::vector<KernelLwcond> lwconds_;
	std::vector<KernelTimer> timers_;
	std::vector<KernelIntTag> int_tags_;
	std::vector<KernelIntServ> int_servs_;
	std::vector<KernelSpu> spus_;         // raw/isolated spu slots (id == index)
	std::vector<u64> launched_spu_elfs_;
	std::size_t active_spu_ = 0;          // last stepped raw spu slot
	bool spu_initialized_ = false;        // sys_spu_initialize has run
	u32 spu_max_raw_ = 0;                 // max_raw limit from sys_spu_initialize
	std::vector<KernelMemAlloc> mem_allocs_;     // live sys_memory_allocate blocks
	std::vector<KernelMemRange> mem_free_;       // free ranges (sorted, coalesced)
	std::vector<KernelMemRange> mem_reserved_;   // image ranges excluded from the heap

	std::vector<KernelMemContainer> mem_containers_; // user memory containers
	u64 mem_default_used_ = 0;            // bytes charged to the default container
	u32 vm_next_ea_ = 0x10000000;         // next free sys_vm mapping base address
	std::vector<KernelMmapArea> mmap_areas_;  // reserved mapper-window areas
	std::vector<KernelMmapShm> mmap_shms_;    // shared-memory objects (slice Z)
	std::vector<KernelMmapPf> mmap_pf_;       // page-fault notification entries
	u32 next_mmap_shm_id_ = kMmapShmIdBase;   // id for the next shared-memory object
	VirtualStorage storage_;              // guest mount table for the flat VFS
	StorageSeed storage_seed_;            // boot-image contents restored by reset_fs
	std::vector<KernelFsFile> fs_files_;  // in-memory files keyed by guest path
	std::vector<std::string> fs_dir_paths_; // explicit directories (slice Q)
	std::vector<KernelFsDir> fs_dirs_;    // directory handles (slice O)
	std::vector<KernelFsFd> fs_fds_;      // fd table (open and closed entries)
	u32 next_fd_ = 1;                     // id for the next open descriptor
	std::vector<KernelPrxModule> prx_modules_; // loaded PRX modules (slice T)
	u32 next_prx_id_ = kPrxModuleIdBase;  // id for the next loaded module
	u32 next_sync_id_ = 1;                // object id for the next sync object
	std::vector<u32> sys_heaps_;
	u32 next_sys_heap_id_ = 1;
	u64 guest_time_ns_ = 0;               // virtual guest-system clock
	u64 step_time_ns_ = 0;                // clock advance per guest instruction
	KernelPerformanceCounters performance_;
};

} // namespace cellforge::kernel

