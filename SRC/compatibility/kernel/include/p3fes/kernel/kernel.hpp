// High-level emulation of the EE kernel (docs/kernel-hle.md).
//
// The game reaches the kernel through `syscall` with the call number in $v1 and arguments in
// $a0-$a3/$t0. The executor (interpreter now, JIT later) stops on the syscall exception and hands
// the live EEState to Kernel::syscall(). The kernel either completes the call (return value in
// $v0, pc after the syscall) or switches threads: the live state is saved into the current
// thread and replaced by the next ready thread's state.
//
// Threads are kept on the host: each guest thread owns a saved EEState. No guest memory is used
// for thread control blocks, so guest code that inspects kernel memory directly will not see them
// (none observed; recorded as a difference in docs/kernel-hle.md). Scheduling follows the EE
// kernel rules as documented by ps2sdk and implemented by the Play! emulator's HLE kernel (used as
// a behaviour reference only): priority 0 is highest, threads of equal priority run in FIFO order,
// a running thread keeps the CPU until it blocks, yields (RotateThreadReadyQueue) or a
// higher-priority thread becomes ready at a kernel call or at interrupt exit.
//
// Interrupt handlers (AddIntcHandler / AddDmacHandler) are guest functions. The kernel runs them
// through GuestCaller, provided by the executor, on a separate interrupt EEState.
//
// Every call the kernel does not implement returns Action::Unimplemented and changes nothing: the
// executor stops with a clear report (AGENTS.md section 2: no silent success).
#pragma once

#include "p3fes/dma/dmac.hpp"
#include "p3fes/ee/ee_state.hpp"
#include "p3fes/kernel/intc.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace p3fes::kernel {

enum class ThreadStatus : std::uint8_t {
    Ready,             // runnable (includes the running thread)
    Sleeping,          // SleepThread
    Waiting,           // WaitSema
    Suspended,
    SuspendedSleeping,
    SuspendedWaiting,
    Dormant,           // created or exited, not started
};

struct Thread {
    std::int32_t id = 0;
    ThreadStatus status = ThreadStatus::Dormant;
    std::uint32_t entry = 0;
    std::uint32_t stackBase = 0;
    std::uint32_t stackSize = 0;
    std::uint32_t gp = 0;
    std::uint32_t initPriority = 0;
    std::uint32_t priority = 0;
    std::uint32_t attr = 0;
    std::uint32_t option = 0;
    std::uint32_t heapBase = 0;
    std::uint32_t wakeupCount = 0;
    std::int32_t waitSema = -1;
    ee::EEState context{};  // saved state while not running
};

struct Semaphore {
    std::int32_t count = 0;
    std::int32_t maxCount = 0;
    std::int32_t initCount = 0;
    std::uint32_t attr = 0;
    std::uint32_t option = 0;
    std::deque<std::int32_t> waiters;
};

struct InterruptHandler {
    std::int32_t id = 0;
    std::uint32_t cause = 0;   // INTC cause or DMAC channel
    std::uint32_t address = 0;
    std::uint32_t arg = 0;
    std::uint32_t gp = 0;
    bool enabled = true;
};

enum class Action : std::uint8_t {
    Continue,       // call completed, keep executing the live state
    Switched,       // the live state now belongs to another thread
    Idle,           // no thread is ready: the executor must advance time to the next interrupt
    Exit,           // the program ended (Exit / last thread gone)
    Unimplemented,  // nothing was changed; the executor stops
};

struct SyscallResult {
    Action action = Action::Continue;
    std::int32_t number = 0;
    std::string detail;
};

// The SIF side of the kernel calls (sceSifSetDma, sceSifDmaStat, sceSifSetDChain, sceSifSetReg,
// sceSifGetReg). Implemented by the IOP compatibility layer (compatibility/iop), which the kernel
// must not depend on.
class SifBackend {
public:
    virtual ~SifBackend() = default;
    // `transfers` points at `count` 16-byte SifDmaTransfer records {src, dest, size, attr}.
    virtual std::uint32_t setDma(std::uint32_t transfers, std::uint32_t count) = 0;
    virtual std::int32_t dmaStat(std::uint32_t id) = 0;
    virtual void setDChain(bool inInterrupt) = 0;
    virtual std::uint32_t getReg(std::uint32_t reg) = 0;
    virtual void setReg(std::uint32_t reg, std::uint32_t value) = 0;
    // sceSifStopDma: stop the EE's SIF DMA before an IOP reset.
    virtual void stopDma() = 0;
};

// Runs a guest function on `state` until it returns to `returnAddress` (the kernel sets $ra to it).
// Returns false if execution stopped for any other reason; the kernel then reports Unimplemented.
using GuestCaller = std::function<bool(ee::EEState& state, std::uint32_t returnAddress)>;

struct KernelConfig {
    std::uint32_t ramSize = runtime::kRdramSize;
    std::vector<std::string> arguments;      // argv as passed to the ELF (argv[0] = boot path)
    std::function<void(const std::string&)> log;  // one line per kernel event; may be empty
    std::function<void(const std::string&)> tty;  // text the program sends to the debug console
    std::function<void(std::uint32_t interlaced, std::uint32_t mode, std::uint32_t frame)> setGsCrt;
    // GsPutIMR: the GS IMR register value (the GS module owns the register).
    std::function<void(std::uint64_t imr)> gsPutImr;
};

class Kernel {
public:
    // Address the kernel uses as $ra for guest callbacks and thread entry functions. It lies in
    // kernel RAM (physical 0x00000000-0x0007FFFF), which game code does not execute.
    static constexpr std::uint32_t kCallbackReturn = 0x00001000u;
    static constexpr std::uint32_t kThreadExit = 0x00001010u;
    static constexpr std::uint32_t kInterruptStackTop = 0x00070000u; // below the SDK alarm patch at 0x76000
    static constexpr std::uint32_t kThreadContextReserve = 0x2A0u; // EE kernel STACKRES
    // Guest-visible syscall table (256 words) holding the handlers installed with SetSyscall,
    // 0 for built-in calls. The game's SDK startup code locates the kernel's table by searching
    // kernel RAM for its own handler addresses (docs/kernel-hle.md), so the table must exist in
    // guest memory. Placed where the Play! emulator puts it; the real BIOS address is unknown.
    static constexpr std::uint32_t kSyscallTable = 0x00010000u;

    Kernel(runtime::GuestMemory& memory, KernelConfig config);

    // Executor callback used to run guest code on the kernel's behalf (interrupt handlers, custom
    // syscall handlers installed with SetSyscall). Must be set before such code is needed.
    void setGuestCaller(GuestCaller caller) { caller_ = std::move(caller); }
    void setSif(SifBackend* sif) noexcept { sif_ = sif; }

    // Writes the exit stub (addiu v1, zero, 0x23; syscall) at kThreadExit and maps the INTC.
    void install();

    // Handles the syscall at state.pc. state must be the live state of the current thread, or
    // the interrupt state while an interrupt handler runs (inInterrupt == true).
    SyscallResult syscall(ee::EEState& state, bool inInterrupt = false);

    // Delivers pending INTC interrupts if the live state accepts them (Status IE+EIE, not EXL,
    // INTC MASK & STAT). Runs every enabled handler for each pending cause, acknowledges the
    // cause, then reschedules. Returns Switched if another thread now owns `live`, Idle if no
    // thread is ready, Unimplemented if a handler did not return (detail says why).
    SyscallResult deliverInterrupts(ee::EEState& live);
    // True when INTC has a pending, unmasked cause and the live state has interrupts enabled.
    [[nodiscard]] bool interruptPending(const ee::EEState& live) const noexcept;

    // While Idle: after an interrupt made a thread ready, loads it into `live`.
    // Returns false if still no thread is ready.
    bool resumeFromIdle(ee::EEState& live);

    [[nodiscard]] Intc& intc() noexcept { return *intc_; }
    [[nodiscard]] dma::Dmac& dmac() noexcept { return *dmac_; }
    [[nodiscard]] std::int32_t currentThread() const noexcept { return current_; }
    [[nodiscard]] const std::map<std::int32_t, Thread>& threads() const noexcept { return threads_; }
    [[nodiscard]] const std::map<std::int32_t, Semaphore>& semaphores() const noexcept { return semas_; }
    [[nodiscard]] std::uint64_t syscallCount(std::int32_t number) const;
    [[nodiscard]] const std::map<std::int32_t, std::uint64_t>& syscallCounts() const noexcept { return counts_; }

private:
    using Handler = SyscallResult (Kernel::*)(ee::EEState&, bool);

    // Helpers
    std::uint32_t arg(const ee::EEState& s, unsigned i) const noexcept;
    void setReturn(ee::EEState& s, std::int64_t v) const noexcept;
    void log(const std::string& line) const;
    SyscallResult reschedule(ee::EEState& live);   // after state changes made the current thread not the best
    std::optional<std::int32_t> pickNext() const;
    void unlink(std::int32_t id);
    void link(std::int32_t id);                     // append to its priority's ready queue
    void resetThreadContext(Thread& t);

    // Calls
    SyscallResult scSetGsCrt(ee::EEState&, bool);
    SyscallResult scExit(ee::EEState&, bool);
    SyscallResult scAddIntcHandler(ee::EEState&, bool);
    SyscallResult scRemoveIntcHandler(ee::EEState&, bool);
    SyscallResult scEnableIntc(ee::EEState&, bool);
    SyscallResult scDisableIntc(ee::EEState&, bool);
    SyscallResult scCreateThread(ee::EEState&, bool);
    SyscallResult scDeleteThread(ee::EEState&, bool);
    SyscallResult scStartThread(ee::EEState&, bool);
    SyscallResult scExitThread(ee::EEState&, bool);
    SyscallResult scChangeThreadPriority(ee::EEState&, bool);
    SyscallResult scRotateThreadReadyQueue(ee::EEState&, bool);
    SyscallResult scGetThreadId(ee::EEState&, bool);
    SyscallResult scReferThreadStatus(ee::EEState&, bool);
    SyscallResult scSleepThread(ee::EEState&, bool);
    SyscallResult scWakeupThread(ee::EEState&, bool);
    SyscallResult scCancelWakeupThread(ee::EEState&, bool);
    SyscallResult scSuspendThread(ee::EEState&, bool);
    SyscallResult scResumeThread(ee::EEState&, bool);
    SyscallResult scSetupThread(ee::EEState&, bool);
    SyscallResult scSetupHeap(ee::EEState&, bool);
    SyscallResult scEndOfHeap(ee::EEState&, bool);
    SyscallResult scCreateSema(ee::EEState&, bool);
    SyscallResult scDeleteSema(ee::EEState&, bool);
    SyscallResult scSignalSema(ee::EEState&, bool);
    SyscallResult scWaitSema(ee::EEState&, bool);
    SyscallResult scPollSema(ee::EEState&, bool);
    SyscallResult scReferSemaStatus(ee::EEState&, bool);
    SyscallResult scFlushCache(ee::EEState&, bool);
    SyscallResult scGsGetIMR(ee::EEState&, bool);
    SyscallResult scGsPutIMR(ee::EEState&, bool);
    SyscallResult scGetMemorySize(ee::EEState&, bool);
    SyscallResult scMachineType(ee::EEState&, bool);
    SyscallResult scGetOsdConfigParam(ee::EEState&, bool);
    SyscallResult scSetSyscall(ee::EEState&, bool);
    SyscallResult scSetOsdConfigParam(ee::EEState&, bool);
    SyscallResult scGetCop0(ee::EEState&, bool);
    SyscallResult scDeci2Call(ee::EEState&, bool);
    SyscallResult scAddDmacHandler(ee::EEState&, bool);
    SyscallResult scRemoveDmacHandler(ee::EEState&, bool);
    SyscallResult scEnableDmac(ee::EEState&, bool);
    SyscallResult scDisableDmac(ee::EEState&, bool);
    SyscallResult scSetHandlerEnabled(ee::EEState&, bool);
    SyscallResult scSif(ee::EEState&, bool);
    SyscallResult runHandlers(ee::EEState& live, std::vector<InterruptHandler>& list, unsigned cause, const char* kind);
    SyscallResult callCustom(ee::EEState& s, std::uint32_t address, std::int32_t number);

    runtime::GuestMemory& memory_;
    KernelConfig config_;
    std::shared_ptr<Intc> intc_;
    std::shared_ptr<dma::Dmac> dmac_;
    SifBackend* sif_ = nullptr;
    std::vector<InterruptHandler> dmacHandlers_;
    std::map<std::int32_t, Handler> table_;
    std::map<std::int32_t, std::uint64_t> counts_;

    std::map<std::int32_t, Thread> threads_;
    std::map<std::uint32_t, std::deque<std::int32_t>> ready_;  // priority -> FIFO
    std::int32_t current_ = 0;       // 0: no thread (before SetupThread, or idle)
    std::int32_t nextThreadId_ = 1;
    std::map<std::int32_t, Semaphore> semas_;
    std::int32_t nextSemaId_ = 1;
    std::vector<InterruptHandler> intcHandlers_; // in call order
    std::int32_t nextHandlerId_ = 1;
    GuestCaller caller_;
    std::uint32_t gsImr_ = 0xFF00u;
    std::optional<std::uint32_t> osdConfig_;
    struct Deci2Handler {
        std::uint32_t device = 0;
        std::uint32_t buffer = 0;
    };
    std::map<std::int32_t, Deci2Handler> deci2_;
    std::int32_t nextDeci2Id_ = 1;  // set by SetOsdConfigParam
    std::uint32_t heapEnd_ = 0;
};

} // namespace p3fes::kernel
