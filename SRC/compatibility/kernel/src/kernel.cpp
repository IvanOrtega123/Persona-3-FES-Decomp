#include "p3fes/kernel/kernel.hpp"

#include "p3fes/kernel/syscall_names.hpp"

#include <algorithm>
#include <cstdio>

namespace p3fes::kernel {
namespace {

constexpr unsigned kA0 = 4, kV0 = 2, kV1 = 3, kT0 = 8, kSp = 29, kFp = 30, kGp = 28, kRa = 31;
constexpr std::uint32_t kThreadFrameReserve = 0x20; // stack frame below a new thread's context area

// THS_* status codes returned by ReferThreadStatus (ps2sdk kernel.h).
constexpr std::uint32_t kThsRun = 0x01, kThsReady = 0x02, kThsWait = 0x04, kThsSuspend = 0x08, kThsDormant = 0x10;

std::string hex(std::uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof b, "0x%08X", v);
    return b;
}

} // namespace

Kernel::Kernel(runtime::GuestMemory& memory, KernelConfig config)
    : memory_(memory), config_(std::move(config)), intc_(std::make_shared<Intc>()), dmac_(std::make_shared<dma::Dmac>())
{
    table_ = {
        {0x02, &Kernel::scSetGsCrt},
        {0x04, &Kernel::scExit},
        {0x10, &Kernel::scAddIntcHandler},
        {0x11, &Kernel::scRemoveIntcHandler},
        {0x14, &Kernel::scEnableIntc},
        {0x15, &Kernel::scDisableIntc},
        {-0x1A, &Kernel::scEnableIntc},
        {-0x1B, &Kernel::scDisableIntc},
        {0x20, &Kernel::scCreateThread},
        {0x21, &Kernel::scDeleteThread},
        {0x22, &Kernel::scStartThread},
        {0x23, &Kernel::scExitThread},
        {0x29, &Kernel::scChangeThreadPriority},
        {-0x2A, &Kernel::scChangeThreadPriority},
        {0x2B, &Kernel::scRotateThreadReadyQueue},
        {-0x2C, &Kernel::scRotateThreadReadyQueue},
        {0x2F, &Kernel::scGetThreadId},
        {-0x2F, &Kernel::scGetThreadId},
        {0x30, &Kernel::scReferThreadStatus},
        {-0x31, &Kernel::scReferThreadStatus},
        {0x32, &Kernel::scSleepThread},
        {0x33, &Kernel::scWakeupThread},
        {-0x34, &Kernel::scWakeupThread},
        {0x35, &Kernel::scCancelWakeupThread},
        {-0x36, &Kernel::scCancelWakeupThread},
        {0x37, &Kernel::scSuspendThread},
        {-0x38, &Kernel::scSuspendThread},
        {0x39, &Kernel::scResumeThread},
        {-0x3A, &Kernel::scResumeThread},
        {0x3C, &Kernel::scSetupThread},
        {0x3D, &Kernel::scSetupHeap},
        {0x3E, &Kernel::scEndOfHeap},
        {0x40, &Kernel::scCreateSema},
        {0x41, &Kernel::scDeleteSema},
        {-0x49, &Kernel::scDeleteSema},
        {0x42, &Kernel::scSignalSema},
        {-0x43, &Kernel::scSignalSema},
        {0x44, &Kernel::scWaitSema},
        {0x45, &Kernel::scPollSema},
        {-0x46, &Kernel::scPollSema},
        {0x47, &Kernel::scReferSemaStatus},
        {-0x48, &Kernel::scReferSemaStatus},
        {0x4B, &Kernel::scGetOsdConfigParam},
        {0x64, &Kernel::scFlushCache},
        {-0x68, &Kernel::scFlushCache},
        {0x70, &Kernel::scGsGetIMR},
        {-0x70, &Kernel::scGsGetIMR},
        {0x71, &Kernel::scGsPutIMR},
        {-0x71, &Kernel::scGsPutIMR},
        {0x7E, &Kernel::scMachineType},
        {0x7F, &Kernel::scGetMemorySize},
        {0x74, &Kernel::scSetSyscall},
        {0x4A, &Kernel::scSetOsdConfigParam},
        {0x63, &Kernel::scGetCop0},
        {-0x67, &Kernel::scGetCop0},
        {0x7C, &Kernel::scDeci2Call},
        {0x12, &Kernel::scAddDmacHandler},
        {0x13, &Kernel::scRemoveDmacHandler},
        {0x16, &Kernel::scEnableDmac},
        {-0x1C, &Kernel::scEnableDmac},
        {0x17, &Kernel::scDisableDmac},
        {-0x1D, &Kernel::scDisableDmac},
        {0x5C, &Kernel::scSetHandlerEnabled},
        {-0x5C, &Kernel::scSetHandlerEnabled},
        {0x5D, &Kernel::scSetHandlerEnabled},
        {-0x5D, &Kernel::scSetHandlerEnabled},
        {0x5E, &Kernel::scSetHandlerEnabled},
        {-0x5E, &Kernel::scSetHandlerEnabled},
        {0x5F, &Kernel::scSetHandlerEnabled},
        {-0x5F, &Kernel::scSetHandlerEnabled},
        {0x76, &Kernel::scSif},
        {-0x76, &Kernel::scSif},
        {0x77, &Kernel::scSif},
        {-0x77, &Kernel::scSif},
        {0x78, &Kernel::scSif},
        {-0x78, &Kernel::scSif},
        {0x79, &Kernel::scSif},
        {0x7A, &Kernel::scSif},
        {0x6B, &Kernel::scSif},
    };
}

void Kernel::install()
{
    // addiu v1, zero, 0x23 (ExitThread); syscall
    memory_.store32(kThreadExit, 0x24030023u);
    memory_.store32(kThreadExit + 4, 0x0000000Cu);
    memory_.mapMmio(kIntcStat, kIntcRegionSize, intc_);
    memory_.mapMmio(dma::kDmacBase, dma::kDmacRegionSize, dmac_);
}

std::uint64_t Kernel::syscallCount(std::int32_t number) const
{
    const auto it = counts_.find(number);
    return it == counts_.end() ? 0 : it->second;
}

std::uint32_t Kernel::arg(const ee::EEState& s, unsigned i) const noexcept
{
    return s.r(i < 4 ? kA0 + i : kT0 + (i - 4)).u32(0);
}

void Kernel::setReturn(ee::EEState& s, std::int64_t v) const noexcept
{
    s.r(kV0).setU64(0, static_cast<std::uint64_t>(v));
}

void Kernel::log(const std::string& line) const
{
    if (config_.log) config_.log(line);
}

SyscallResult Kernel::syscall(ee::EEState& state, bool inInterrupt)
{
    const auto number = state.r(kV1).s32(0);
    SyscallResult result;
    result.number = number;
    if (state.inDelaySlot != 0) {
        result.action = Action::Unimplemented;
        result.detail = "syscall in a branch delay slot";
        return result;
    }
    // A handler installed with SetSyscall replaces the built-in call (both the plain and the
    // negative interrupt-context number select the same table entry, as in the EE kernel).
    const std::uint32_t index = number < 0 ? static_cast<std::uint32_t>(-static_cast<std::int64_t>(number)) : static_cast<std::uint32_t>(number);
    if (const std::uint32_t handler = index < 0x100 ? memory_.load32(kSyscallTable + index * 4) : 0; handler != 0) {
        ++counts_[number];
        const std::uint32_t syscallPc = state.pc;
        state.pc = syscallPc + 4;
        state.nextPc = syscallPc + 8;
        result = callCustom(state, handler, number);
        result.number = number;
        if (result.action == Action::Unimplemented) {
            state.pc = syscallPc;
            state.nextPc = syscallPc + 4;
        }
        return result;
    }
    const auto it = table_.find(number);
    if (it == table_.end()) {
        result.action = Action::Unimplemented;
        const auto name = syscallName(number);
        result.detail = "syscall " + std::to_string(number) + " (" + (name ? std::string(*name) : "unknown") + ") not implemented";
        return result;
    }
    ++counts_[number];
    // The call completes at the instruction after the syscall, whatever the outcome.
    const std::uint32_t syscallPc = state.pc;
    state.pc = syscallPc + 4;
    state.nextPc = syscallPc + 8;
    state.inDelaySlot = 0;
    result = (this->*(it->second))(state, inInterrupt);
    result.number = number;
    if (result.action == Action::Unimplemented) {
        state.pc = syscallPc; // leave the state as it was
        state.nextPc = syscallPc + 4;
    }
    return result;
}

// --- scheduling --------------------------------------------------------------------------

std::optional<std::int32_t> Kernel::pickNext() const
{
    for (const auto& [prio, q] : ready_) {
        if (!q.empty()) return q.front();
    }
    return std::nullopt;
}

void Kernel::unlink(std::int32_t id)
{
    for (auto& [prio, q] : ready_) {
        q.erase(std::remove(q.begin(), q.end(), id), q.end());
    }
}

void Kernel::link(std::int32_t id)
{
    unlink(id);
    ready_[threads_.at(id).priority].push_back(id);
}

void Kernel::resetThreadContext(Thread& t)
{
    ee::EEState c{};
    ee::resetPowerOn(c, t.entry);
    const std::uint32_t top = t.stackBase + t.stackSize;
    c.r(kSp).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(top - kThreadFrameReserve))));
    c.r(kFp).setU64(0, c.r(kSp).u64(0));
    c.r(kGp).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(t.gp))));
    c.r(kRa).setU64(0, kThreadExit);
    c.pc = t.entry;
    c.nextPc = t.entry + 4;
    t.context = c;
}

SyscallResult Kernel::reschedule(ee::EEState& live)
{
    const auto next = pickNext();
    if (current_ != 0 && next && *next == current_) return {Action::Continue, 0, {}};
    if (current_ != 0) {
        auto& cur = threads_.at(current_);
        // Keep the COP0/FPU environment of the live state for the next thread: COP0 is CPU-global.
        cur.context = live;
    }
    if (!next) {
        log("idle (no ready thread)");
        current_ = 0;
        return {Action::Idle, 0, {}};
    }
    // COP0 and time (the retired-instruction count) are CPU-global, not per thread.
    const auto cop0 = live.cop0;
    const auto retired = live.retired;
    live = threads_.at(*next).context;
    live.cop0 = cop0;
    live.retired = retired;
    log("switch thread " + std::to_string(current_) + " -> " + std::to_string(*next));
    current_ = *next;
    return {Action::Switched, 0, {}};
}

bool Kernel::resumeFromIdle(ee::EEState& live)
{
    if (current_ != 0) return true;
    const auto next = pickNext();
    if (!next) return false;
    const auto cop0 = live.cop0;
    const auto retired = live.retired;
    live = threads_.at(*next).context;
    live.cop0 = cop0;
    live.retired = retired;
    current_ = *next;
    log("resume thread " + std::to_string(current_) + " from idle");
    return true;
}

bool Kernel::interruptPending(const ee::EEState& live) const noexcept
{
    const bool intc = intc_->pending() != 0;
    const bool dmac = dmac_->pending() != 0;
    if (!intc && !dmac) return false;
    if (current_ == 0) return true; // idle: the kernel's idle loop runs with interrupts enabled
    const std::uint32_t st = live.cop0[ee::Cop0Reg::Status];
    if (!(st & ee::status::IE) || !(st & ee::status::EIE) || (st & ee::status::EXL) || (st & ee::status::ERL)) return false;
    return (intc && (st & ee::status::IM2)) || (dmac && (st & ee::status::IM3));
}

SyscallResult Kernel::runHandlers(ee::EEState& live, std::vector<InterruptHandler>& list, unsigned cause, const char* kind)
{
    for (std::size_t i = 0; i < list.size(); ++i) {
        const InterruptHandler h = list[i];
        if (!h.enabled || h.cause != cause) continue;
        ee::EEState is = live;
        is.cop0[ee::Cop0Reg::Status] |= ee::status::EXL; // handlers run at exception level
        is.r(kA0).setU64(0, cause);
        is.r(kA0 + 1).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(h.arg))));
        is.r(kA0 + 2).setU64(0, 0);
        is.r(kGp).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(h.gp))));
        is.r(kSp).setU64(0, kInterruptStackTop - 0x10u);
        is.r(kRa).setU64(0, kCallbackReturn);
        is.pc = h.address;
        is.nextPc = h.address + 4;
        is.inDelaySlot = 0;
        if (!caller_(is, kCallbackReturn)) {
            return {Action::Unimplemented, 0, std::string(kind) + " handler " + hex(h.address) + " for " + std::to_string(cause) + " did not return"};
        }
        live.retired = is.retired;
        if (is.r(kV0).s32(0) < 0) break; // a negative return ends the handler chain
    }
    return {};
}

SyscallResult Kernel::deliverInterrupts(ee::EEState& live)
{
    if (!caller_) return {Action::Unimplemented, 0, "no guest caller installed"};
    for (unsigned cause = 0; cause < 15; ++cause) {
        if ((intc_->pending() & (1u << cause)) == 0) continue;
        intc_->acknowledge(cause);
        if (auto r = runHandlers(live, intcHandlers_, cause, "INTC"); r.action != Action::Continue) return r;
    }
    for (unsigned ch = 0; ch < 10; ++ch) {
        if ((dmac_->pending() & (1u << ch)) == 0) continue;
        dmac_->acknowledge(ch);
        if (auto r = runHandlers(live, dmacHandlers_, ch, "DMAC"); r.action != Action::Continue) return r;
    }
    if (current_ == 0) {
        return resumeFromIdle(live) ? SyscallResult{Action::Switched, 0, {}} : SyscallResult{Action::Idle, 0, {}};
    }
    return reschedule(live);
}

// --- calls -------------------------------------------------------------------------------

SyscallResult Kernel::scSetGsCrt(ee::EEState& s, bool)
{
    log("SetGsCrt(interlace=" + std::to_string(arg(s, 0)) + ", mode=" + std::to_string(arg(s, 1)) +
        ", field/frame=" + std::to_string(arg(s, 2)) + ")");
    if (config_.setGsCrt) config_.setGsCrt(arg(s, 0), arg(s, 1), arg(s, 2));
    return {};
}

SyscallResult Kernel::scExit(ee::EEState& s, bool)
{
    log("Exit(" + std::to_string(static_cast<std::int32_t>(arg(s, 0))) + ")");
    return {Action::Exit, 0, "Exit called"};
}

SyscallResult Kernel::scAddIntcHandler(ee::EEState& s, bool)
{
    InterruptHandler h;
    h.id = nextHandlerId_++;
    h.cause = arg(s, 0);
    h.address = arg(s, 1);
    const auto next = static_cast<std::int32_t>(arg(s, 2));
    h.arg = arg(s, 3);
    h.gp = s.r(kGp).u32(0);
    if (next == 0) {
        intcHandlers_.insert(intcHandlers_.begin(), h);
    } else if (next == -1) {
        intcHandlers_.push_back(h);
    } else {
        auto it = std::find_if(intcHandlers_.begin(), intcHandlers_.end(), [&](const auto& x) { return x.id == next; });
        intcHandlers_.insert(it, h);
    }
    log("AddIntcHandler(cause=" + std::to_string(h.cause) + ", " + hex(h.address) + ", arg=" + hex(h.arg) + ") -> " +
        std::to_string(h.id));
    setReturn(s, h.id);
    return {};
}

SyscallResult Kernel::scRemoveIntcHandler(ee::EEState& s, bool)
{
    const auto id = static_cast<std::int32_t>(arg(s, 1));
    std::erase_if(intcHandlers_, [&](const auto& h) { return h.id == id; });
    setReturn(s, 0);
    return {};
}

SyscallResult Kernel::scEnableIntc(ee::EEState& s, bool)
{
    const std::uint32_t bit = 1u << (arg(s, 0) & 31u);
    const bool change = (intc_->mask() & bit) == 0;
    if (change) intc_->toggleMask(bit);
    log("EnableIntc(" + std::to_string(arg(s, 0)) + ")");
    setReturn(s, change ? 1 : 0);
    return {};
}

SyscallResult Kernel::scDisableIntc(ee::EEState& s, bool)
{
    const std::uint32_t bit = 1u << (arg(s, 0) & 31u);
    const bool change = (intc_->mask() & bit) != 0;
    if (change) intc_->toggleMask(bit);
    setReturn(s, change ? 1 : 0);
    return {};
}

SyscallResult Kernel::scCreateThread(ee::EEState& s, bool)
{
    const std::uint32_t p = arg(s, 0);
    Thread t;
    t.id = nextThreadId_++;
    t.entry = memory_.load32(p + 4);
    t.stackBase = memory_.load32(p + 8);
    t.stackSize = memory_.load32(p + 12);
    t.gp = memory_.load32(p + 16);
    t.initPriority = memory_.load32(p + 20);
    t.priority = t.initPriority;
    t.attr = memory_.load32(p + 28);
    t.option = memory_.load32(p + 32);
    t.heapBase = current_ != 0 ? threads_.at(current_).heapBase : 0;
    t.status = ThreadStatus::Dormant;
    resetThreadContext(t);
    log("CreateThread(entry=" + hex(t.entry) + ", stack=" + hex(t.stackBase) + "+" + hex(t.stackSize) + ", prio=" +
        std::to_string(t.initPriority) + ") -> " + std::to_string(t.id));
    setReturn(s, t.id);
    threads_.emplace(t.id, std::move(t));
    return {};
}

SyscallResult Kernel::scDeleteThread(ee::EEState& s, bool)
{
    const auto id = static_cast<std::int32_t>(arg(s, 0));
    const auto it = threads_.find(id);
    if (id == current_ || it == threads_.end() || it->second.status != ThreadStatus::Dormant) {
        setReturn(s, -1);
        return {};
    }
    threads_.erase(it);
    setReturn(s, id);
    return {};
}

SyscallResult Kernel::scStartThread(ee::EEState& s, bool inInterrupt)
{
    const auto id = static_cast<std::int32_t>(arg(s, 0));
    const auto it = threads_.find(id);
    if (it == threads_.end() || it->second.status != ThreadStatus::Dormant) {
        setReturn(s, -1);
        return {};
    }
    auto& t = it->second;
    resetThreadContext(t);
    t.context.r(kA0).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(arg(s, 1)))));
    t.status = ThreadStatus::Ready;
    link(id);
    log("StartThread(" + std::to_string(id) + ", arg=" + hex(arg(s, 1)) + ")");
    setReturn(s, id);
    return inInterrupt ? SyscallResult{} : reschedule(s);
}

SyscallResult Kernel::scExitThread(ee::EEState& s, bool inInterrupt)
{
    if (inInterrupt || current_ == 0) return {Action::Unimplemented, 0, "ExitThread outside a thread"};
    auto& t = threads_.at(current_);
    log("ExitThread(" + std::to_string(current_) + ")");
    t.status = ThreadStatus::Dormant;
    unlink(current_);
    const auto exited = current_;
    auto r = reschedule(s);
    resetThreadContext(threads_.at(exited)); // after the switch saved it
    return r;
}

SyscallResult Kernel::scChangeThreadPriority(ee::EEState& s, bool inInterrupt)
{
    auto id = static_cast<std::int32_t>(arg(s, 0));
    if (id == 0) id = current_;
    const auto it = threads_.find(id);
    if (it == threads_.end()) {
        setReturn(s, -1);
        return {};
    }
    auto& t = it->second;
    const auto old = t.priority;
    t.priority = arg(s, 1);
    if (t.status == ThreadStatus::Ready) {
        unlink(id);
        if (id == current_) ready_[t.priority].push_front(id); // the running thread stays at the head
        else ready_[t.priority].push_back(id);
    }
    setReturn(s, static_cast<std::int64_t>(old));
    return inInterrupt ? SyscallResult{} : reschedule(s);
}

SyscallResult Kernel::scRotateThreadReadyQueue(ee::EEState& s, bool inInterrupt)
{
    const std::uint32_t prio = arg(s, 0);
    if (auto it = ready_.find(prio); it != ready_.end() && it->second.size() > 1) {
        const auto first = it->second.front();
        it->second.pop_front();
        it->second.push_back(first);
    }
    setReturn(s, prio);
    return inInterrupt ? SyscallResult{} : reschedule(s);
}

SyscallResult Kernel::scGetThreadId(ee::EEState& s, bool)
{
    setReturn(s, current_);
    return {};
}

SyscallResult Kernel::scReferThreadStatus(ee::EEState& s, bool)
{
    auto id = static_cast<std::int32_t>(arg(s, 0));
    if (id == 0) id = current_;
    const auto it = threads_.find(id);
    if (it == threads_.end()) {
        setReturn(s, 0);
        return {};
    }
    const auto& t = it->second;
    std::uint32_t st = 0, waitType = 0;
    switch (t.status) {
    case ThreadStatus::Ready: st = id == current_ ? kThsRun : kThsReady; break;
    case ThreadStatus::Sleeping: st = kThsWait; waitType = 1; break;
    case ThreadStatus::Waiting: st = kThsWait; waitType = 2; break;
    case ThreadStatus::Suspended: st = kThsSuspend; break;
    case ThreadStatus::SuspendedSleeping: st = kThsWait | kThsSuspend; waitType = 1; break;
    case ThreadStatus::SuspendedWaiting: st = kThsWait | kThsSuspend; waitType = 2; break;
    case ThreadStatus::Dormant: st = kThsDormant; break;
    }
    if (const std::uint32_t p = arg(s, 1); p != 0) {
        memory_.store32(p + 0, st);
        memory_.store32(p + 4, t.entry);
        memory_.store32(p + 8, t.stackBase);
        memory_.store32(p + 12, t.stackSize);
        memory_.store32(p + 16, t.gp);
        memory_.store32(p + 20, t.initPriority);
        memory_.store32(p + 24, t.priority);
        memory_.store32(p + 28, t.attr);
        memory_.store32(p + 32, t.option);
        memory_.store32(p + 36, waitType);
        memory_.store32(p + 40, static_cast<std::uint32_t>(t.waitSema));
        memory_.store32(p + 44, t.wakeupCount);
    }
    setReturn(s, st);
    return {};
}

SyscallResult Kernel::scSleepThread(ee::EEState& s, bool inInterrupt)
{
    if (inInterrupt || current_ == 0) return {Action::Unimplemented, 0, "SleepThread outside a thread"};
    setReturn(s, current_);
    auto& t = threads_.at(current_);
    if (t.wakeupCount > 0) {
        --t.wakeupCount;
        return {};
    }
    t.status = ThreadStatus::Sleeping;
    unlink(current_);
    return reschedule(s);
}

SyscallResult Kernel::scWakeupThread(ee::EEState& s, bool inInterrupt)
{
    const auto id = static_cast<std::int32_t>(arg(s, 0));
    const auto it = threads_.find(id);
    if (id == 0 || id == current_ || it == threads_.end() || it->second.status == ThreadStatus::Dormant) {
        setReturn(s, -1);
        return {};
    }
    setReturn(s, id);
    auto& t = it->second;
    if (t.status == ThreadStatus::Sleeping) {
        t.status = ThreadStatus::Ready;
        link(id);
        return inInterrupt ? SyscallResult{} : reschedule(s);
    }
    if (t.status == ThreadStatus::SuspendedSleeping) {
        t.status = ThreadStatus::Suspended;
        return {};
    }
    ++t.wakeupCount;
    return {};
}

SyscallResult Kernel::scCancelWakeupThread(ee::EEState& s, bool)
{
    auto id = static_cast<std::int32_t>(arg(s, 0));
    if (id == 0) id = current_;
    const auto it = threads_.find(id);
    if (it == threads_.end()) {
        setReturn(s, -1);
        return {};
    }
    setReturn(s, it->second.wakeupCount);
    it->second.wakeupCount = 0;
    return {};
}

SyscallResult Kernel::scSuspendThread(ee::EEState& s, bool)
{
    const auto id = static_cast<std::int32_t>(arg(s, 0));
    const auto it = threads_.find(id);
    if (id == current_ || it == threads_.end()) {
        setReturn(s, -1);
        return {};
    }
    auto& t = it->second;
    switch (t.status) {
    case ThreadStatus::Ready: t.status = ThreadStatus::Suspended; unlink(id); break;
    case ThreadStatus::Sleeping: t.status = ThreadStatus::SuspendedSleeping; break;
    case ThreadStatus::Waiting: t.status = ThreadStatus::SuspendedWaiting; break;
    default: setReturn(s, -1); return {};
    }
    setReturn(s, id);
    return {};
}

SyscallResult Kernel::scResumeThread(ee::EEState& s, bool inInterrupt)
{
    const auto id = static_cast<std::int32_t>(arg(s, 0));
    const auto it = threads_.find(id);
    if (it == threads_.end()) {
        setReturn(s, -1);
        return {};
    }
    auto& t = it->second;
    switch (t.status) {
    case ThreadStatus::Suspended: t.status = ThreadStatus::Ready; link(id); break;
    case ThreadStatus::SuspendedSleeping: t.status = ThreadStatus::Sleeping; break;
    case ThreadStatus::SuspendedWaiting: t.status = ThreadStatus::Waiting; break;
    default: setReturn(s, -1); return {};
    }
    setReturn(s, id);
    return inInterrupt ? SyscallResult{} : reschedule(s);
}

SyscallResult Kernel::scSetupThread(ee::EEState& s, bool)
{
    const std::uint32_t gp = arg(s, 0);
    const std::uint32_t stack = arg(s, 1);
    const std::uint32_t size = arg(s, 2);
    const std::uint32_t args = arg(s, 3);
    // stack == -1: top of RAM minus 4 KiB (as observed by the Play! emulator's HLE kernel).
    const std::uint32_t top = stack == 0xFFFFFFFFu ? config_.ramSize - 0x1000u : stack + size;

    // argc, argv[], NULL, then the strings.
    if (args != 0) {
        const auto argc = static_cast<std::uint32_t>(config_.arguments.size());
        memory_.store32(args, argc);
        std::uint32_t ptrs = args + 4;
        std::uint32_t payload = ptrs + (argc + 1) * 4;
        for (const auto& a : config_.arguments) {
            memory_.store32(ptrs, payload);
            ptrs += 4;
            for (const char c : a) memory_.store8(payload++, static_cast<std::uint8_t>(c));
            memory_.store8(payload++, 0);
        }
        memory_.store32(ptrs, 0);
    }

    std::int32_t id = current_;
    if (id == 0) id = nextThreadId_++;
    Thread& t = threads_[id];
    t.id = id;
    t.status = ThreadStatus::Ready;
    t.stackBase = top - size;
    t.stackSize = size;
    t.gp = gp;
    t.initPriority = 0;
    t.priority = 0;
    t.entry = s.pc - 4;
    link(id);
    current_ = id;
    const std::uint32_t sp = top - kThreadContextReserve;
    log("SetupThread(gp=" + hex(gp) + ", stack=" + hex(stack) + ", size=" + hex(size) + ", args=" + hex(args) +
        ", root=" + hex(arg(s, 4)) + ") -> thread " + std::to_string(id) + ", sp=" + hex(sp));
    setReturn(s, static_cast<std::int32_t>(sp));
    return {};
}

SyscallResult Kernel::scSetupHeap(ee::EEState& s, bool)
{
    if (current_ == 0) return {Action::Unimplemented, 0, "SetupHeap before SetupThread"};
    auto& t = threads_.at(current_);
    const std::uint32_t start = arg(s, 0);
    const std::uint32_t size = arg(s, 1);
    t.heapBase = size == 0xFFFFFFFFu ? t.stackBase : start + size;
    heapEnd_ = t.heapBase;
    log("SetupHeap(" + hex(start) + ", " + hex(size) + ") -> " + hex(t.heapBase));
    setReturn(s, static_cast<std::int32_t>(t.heapBase));
    return {};
}

SyscallResult Kernel::scEndOfHeap(ee::EEState& s, bool)
{
    const std::uint32_t v = current_ != 0 ? threads_.at(current_).heapBase : heapEnd_;
    setReturn(s, static_cast<std::int32_t>(v));
    return {};
}

SyscallResult Kernel::scCreateSema(ee::EEState& s, bool)
{
    const std::uint32_t p = arg(s, 0);
    Semaphore sem;
    sem.maxCount = static_cast<std::int32_t>(memory_.load32(p + 4));
    sem.initCount = static_cast<std::int32_t>(memory_.load32(p + 8));
    sem.count = sem.initCount;
    sem.attr = memory_.load32(p + 16);
    sem.option = memory_.load32(p + 20);
    const auto id = nextSemaId_++;
    log("CreateSema(init=" + std::to_string(sem.initCount) + ", max=" + std::to_string(sem.maxCount) + ") -> " + std::to_string(id));
    semas_.emplace(id, std::move(sem));
    setReturn(s, id);
    return {};
}

SyscallResult Kernel::scDeleteSema(ee::EEState& s, bool inInterrupt)
{
    const auto id = static_cast<std::int32_t>(arg(s, 0));
    const auto it = semas_.find(id);
    if (it == semas_.end()) {
        setReturn(s, -1);
        return {};
    }
    // Waiting threads are released (they see the call fail), as on the EE kernel.
    for (const auto w : it->second.waiters) {
        auto& t = threads_.at(w);
        t.waitSema = -1;
        t.context.r(kV0).setU64(0, static_cast<std::uint64_t>(-1));
        if (t.status == ThreadStatus::Waiting) {
            t.status = ThreadStatus::Ready;
            link(w);
        } else if (t.status == ThreadStatus::SuspendedWaiting) {
            t.status = ThreadStatus::Suspended;
        }
    }
    semas_.erase(it);
    setReturn(s, id);
    return inInterrupt ? SyscallResult{} : reschedule(s);
}

SyscallResult Kernel::scSignalSema(ee::EEState& s, bool inInterrupt)
{
    const auto id = static_cast<std::int32_t>(arg(s, 0));
    const auto it = semas_.find(id);
    if (it == semas_.end()) {
        setReturn(s, -1);
        return {};
    }
    setReturn(s, id);
    auto& sem = it->second;
    if (!sem.waiters.empty()) {
        const auto w = sem.waiters.front();
        sem.waiters.pop_front();
        auto& t = threads_.at(w);
        t.waitSema = -1;
        t.context.r(kV0).setU64(0, static_cast<std::uint64_t>(id));
        if (t.status == ThreadStatus::Waiting) {
            t.status = ThreadStatus::Ready;
            link(w);
        } else if (t.status == ThreadStatus::SuspendedWaiting) {
            t.status = ThreadStatus::Suspended;
        }
        return inInterrupt ? SyscallResult{} : reschedule(s);
    }
    ++sem.count;
    return {};
}

SyscallResult Kernel::scWaitSema(ee::EEState& s, bool inInterrupt)
{
    const auto id = static_cast<std::int32_t>(arg(s, 0));
    const auto it = semas_.find(id);
    if (it == semas_.end()) {
        setReturn(s, -1);
        return {};
    }
    auto& sem = it->second;
    setReturn(s, id);
    if (sem.count > 0) {
        --sem.count;
        return {};
    }
    if (inInterrupt || current_ == 0) return {Action::Unimplemented, 0, "WaitSema would block outside a thread"};
    auto& t = threads_.at(current_);
    t.status = ThreadStatus::Waiting;
    t.waitSema = id;
    sem.waiters.push_back(current_);
    unlink(current_);
    return reschedule(s);
}

SyscallResult Kernel::scPollSema(ee::EEState& s, bool)
{
    const auto id = static_cast<std::int32_t>(arg(s, 0));
    const auto it = semas_.find(id);
    if (it == semas_.end() || it->second.count == 0) {
        setReturn(s, -1);
        return {};
    }
    --it->second.count;
    setReturn(s, id);
    return {};
}

SyscallResult Kernel::scReferSemaStatus(ee::EEState& s, bool)
{
    const auto id = static_cast<std::int32_t>(arg(s, 0));
    const auto it = semas_.find(id);
    if (it == semas_.end()) {
        setReturn(s, -1);
        return {};
    }
    const auto& sem = it->second;
    if (const std::uint32_t p = arg(s, 1); p != 0) {
        memory_.store32(p + 0, static_cast<std::uint32_t>(sem.count));
        memory_.store32(p + 4, static_cast<std::uint32_t>(sem.maxCount));
        memory_.store32(p + 8, static_cast<std::uint32_t>(sem.initCount));
        memory_.store32(p + 12, static_cast<std::uint32_t>(sem.waiters.size()));
        memory_.store32(p + 16, sem.attr);
        memory_.store32(p + 20, sem.option);
    }
    setReturn(s, id);
    return {};
}

SyscallResult Kernel::scFlushCache(ee::EEState& s, bool)
{
    // No cache is modelled. Mode 2 (instruction cache) will matter for the JIT code cache
    // (docs/jit-design.md section 4); until then nothing to do.
    setReturn(s, 0);
    return {};
}

SyscallResult Kernel::scGsGetIMR(ee::EEState& s, bool)
{
    setReturn(s, static_cast<std::int32_t>(gsImr_));
    return {};
}

SyscallResult Kernel::scGsPutIMR(ee::EEState& s, bool)
{
    // Kept for GsGetIMR; the GS module owns the register itself (KernelConfig::gsPutImr).
    gsImr_ = arg(s, 0);
    log("GsPutIMR(" + hex(gsImr_) + ")");
    if (config_.gsPutImr) config_.gsPutImr(gsImr_);
    return {};
}

SyscallResult Kernel::scGetMemorySize(ee::EEState& s, bool)
{
    setReturn(s, static_cast<std::int32_t>(config_.ramSize));
    return {};
}

SyscallResult Kernel::scMachineType(ee::EEState& s, bool)
{
    setReturn(s, 0); // retail console (ps2sdk documents 0 for a CEX unit); unverified
    return {};
}

SyscallResult Kernel::scGetOsdConfigParam(ee::EEState& s, bool)
{
    // OSD config word (ps2sdk ConfigParam): screenType bits 1-2 (0 = 4:3), videoOutput bit 3,
    // japLanguage bit 4 (1 = non-Japanese), version bits 13-15, language bits 16-20 (1 = English).
    constexpr std::uint32_t kEnglish = 1, kVersion = 1;
    const std::uint32_t word = osdConfig_.value_or((1u << 4) | (kVersion << 13) | (kEnglish << 16));
    if (const std::uint32_t p = arg(s, 0); p != 0) memory_.store32(p, word);
    return {};
}

SyscallResult Kernel::scSetSyscall(ee::EEState& s, bool)
{
    const std::uint32_t number = arg(s, 0);
    const std::uint32_t address = arg(s, 1);
    log("SetSyscall(" + hex(number) + ", " + hex(address) + ")");
    if (number < 0x100) {
        memory_.store32(kSyscallTable + number * 4, address);
    } else if (number == 0x12C) {
        // Out-of-range entry used to place an INTC handler on timer 3 (behaviour as implemented
        // by the Play! emulator; reason in its sources: some libcdvd versions rely on it).
        InterruptHandler h;
        h.id = nextHandlerId_++;
        h.cause = IntcTimer3;
        h.address = address & 0x1FFFFFFFu;
        intcHandlers_.insert(intcHandlers_.begin(), h);
        if ((intc_->mask() & (1u << IntcTimer3)) == 0) intc_->toggleMask(1u << IntcTimer3);
    } else {
        return {Action::Unimplemented, 0, "SetSyscall for out-of-range entry " + hex(number)};
    }
    setReturn(s, 0);
    return {};
}

SyscallResult Kernel::callCustom(ee::EEState& s, std::uint32_t address, std::int32_t number)
{
    if (!caller_) return {Action::Unimplemented, 0, "custom syscall handler but no guest caller installed"};
    // The handler runs like a kernel call: same arguments, kernel stack, returns with jr $ra.
    log("custom syscall " + std::to_string(number) + " -> " + hex(address) + "(" + hex(arg(s, 0)) + ", " + hex(arg(s, 1)) +
        ", " + hex(arg(s, 2)) + ", " + hex(arg(s, 3)) + ")");
    ee::EEState k = s;
    k.cop0[ee::Cop0Reg::Status] |= ee::status::EXL;
    k.r(kSp).setU64(0, kInterruptStackTop - 0x400u);
    k.r(kRa).setU64(0, kCallbackReturn);
    k.pc = address;
    k.nextPc = address + 4;
    k.inDelaySlot = 0;
    if (!caller_(k, kCallbackReturn)) {
        return {Action::Unimplemented, 0, "custom syscall handler " + hex(address) + " for " + std::to_string(number) + " did not return"};
    }
    s.r(kV0) = k.r(kV0);
    s.r(kV1) = k.r(kV1);
    s.retired = k.retired;
    return {};
}

SyscallResult Kernel::scSetOsdConfigParam(ee::EEState& s, bool)
{
    if (const std::uint32_t p = arg(s, 0); p != 0) {
        osdConfig_ = memory_.load32(p);
        log("SetOsdConfigParam(" + hex(*osdConfig_) + ")");
    }
    return {};
}

SyscallResult Kernel::scGetCop0(ee::EEState& s, bool)
{
    setReturn(s, static_cast<std::int32_t>(s.cop0.r[arg(s, 0) & 31u]));
    return {};
}

SyscallResult Kernel::scDeci2Call(ee::EEState& s, bool)
{
    // DECI2 is the development-kit debug channel. Retail behaviour is not documented; this follows
    // the Play! emulator (a host is "connected" and accepts everything), which retail games are
    // known to run with. Text sent on it is forwarded to the tty sink. docs/kernel-hle.md.
    const std::uint32_t function = arg(s, 0);
    const std::uint32_t param = arg(s, 1);
    switch (function) {
    case 0x01: { // open(device, buffer, handler, ...)
        const auto id = nextDeci2Id_++;
        deci2_[id] = {memory_.load32(param), memory_.load32(param + 4)};
        log("Deci2Open(device=" + hex(deci2_[id].device) + ") -> " + std::to_string(id));
        setReturn(s, id);
        return {};
    }
    case 0x03: { // send
        const auto id = static_cast<std::int32_t>(memory_.load32(param));
        const auto it = deci2_.find(id);
        if (it != deci2_.end()) {
            const std::uint32_t buf = it->second.buffer;
            const std::uint32_t data = memory_.load32(buf + 0x10);
            if (data != 0) {
                const std::uint32_t size = memory_.load32(data);
                if (size >= 0x0C && size < 0x10000) {
                    std::string text;
                    for (std::uint32_t i = 0; i < size - 0x0C; ++i) text.push_back(static_cast<char>(memory_.load8(data + 0x0C + i)));
                    if (config_.tty) config_.tty(text);
                }
                memory_.store32(buf + 4, 0);
            } else {
                memory_.store32(buf + 4, static_cast<std::uint32_t>(-1));
            }
        }
        setReturn(s, 1);
        return {};
    }
    case 0x04: { // poll
        const auto id = static_cast<std::int32_t>(memory_.load32(param));
        if (const auto it = deci2_.find(id); it != deci2_.end()) memory_.store32(it->second.buffer + 0x0C, 0);
        setReturn(s, 1);
        return {};
    }
    case 0x10: { // kputs(string)
        std::string text;
        for (std::uint32_t a = memory_.load32(param); text.size() < 4096; ++a) {
            const char c = static_cast<char>(memory_.load8(a));
            if (c == 0) break;
            text.push_back(c);
        }
        if (config_.tty) config_.tty(text);
        return {};
    }
    default:
        return {Action::Unimplemented, 0, "Deci2Call function " + hex(function)};
    }
}

SyscallResult Kernel::scAddDmacHandler(ee::EEState& s, bool)
{
    InterruptHandler h;
    h.id = nextHandlerId_++;
    h.cause = arg(s, 0);
    h.address = arg(s, 1);
    const auto next = static_cast<std::int32_t>(arg(s, 2));
    h.arg = arg(s, 3);
    h.gp = s.r(kGp).u32(0);
    if (next == 0) {
        dmacHandlers_.insert(dmacHandlers_.begin(), h);
    } else if (next == -1) {
        dmacHandlers_.push_back(h);
    } else {
        auto it = std::find_if(dmacHandlers_.begin(), dmacHandlers_.end(), [&](const auto& x) { return x.id == next; });
        dmacHandlers_.insert(it, h);
    }
    log("AddDmacHandler(channel=" + std::to_string(h.cause) + ", " + hex(h.address) + ", arg=" + hex(h.arg) + ") -> " + std::to_string(h.id));
    setReturn(s, h.id);
    return {};
}

SyscallResult Kernel::scRemoveDmacHandler(ee::EEState& s, bool)
{
    const auto id = static_cast<std::int32_t>(arg(s, 1));
    std::erase_if(dmacHandlers_, [&](const auto& h) { return h.id == id; });
    setReturn(s, 0);
    return {};
}

SyscallResult Kernel::scEnableDmac(ee::EEState& s, bool)
{
    const unsigned ch = arg(s, 0) & 15u;
    const bool change = !dmac_->maskEnabled(ch);
    if (change) dmac_->toggleMask(ch);
    log("EnableDmac(" + std::to_string(ch) + ")");
    setReturn(s, change ? 1 : 0);
    return {};
}

SyscallResult Kernel::scDisableDmac(ee::EEState& s, bool)
{
    const unsigned ch = arg(s, 0) & 15u;
    const bool change = dmac_->maskEnabled(ch);
    if (change) dmac_->toggleMask(ch);
    setReturn(s, change ? 1 : 0);
    return {};
}

SyscallResult Kernel::scSetHandlerEnabled(ee::EEState& s, bool)
{
    // 0x5C/0x5D: Enable/DisableIntcHandler(cause, id); 0x5E/0x5F: the DMAC equivalents.
    const auto number = s.r(kV1).s32(0);
    const auto n = number < 0 ? -number : number;
    auto& list = (n == 0x5C || n == 0x5D) ? intcHandlers_ : dmacHandlers_;
    const bool enable = n == 0x5C || n == 0x5E;
    const auto id = static_cast<std::int32_t>(arg(s, 1));
    for (auto& h : list) {
        if (h.id == id) h.enabled = enable;
    }
    setReturn(s, 0);
    return {};
}

SyscallResult Kernel::scSif(ee::EEState& s, bool inInterrupt)
{
    const auto number = s.r(kV1).s32(0);
    if (sif_ == nullptr) return {Action::Unimplemented, 0, "SIF call without a SIF backend"};
    switch (number < 0 ? -number : number) {
    case 0x76: setReturn(s, sif_->dmaStat(arg(s, 0))); break;
    case 0x77: setReturn(s, static_cast<std::int32_t>(sif_->setDma(arg(s, 0), arg(s, 1)))); break;
    case 0x78: sif_->setDChain(inInterrupt || number < 0); break;
    case 0x79: sif_->setReg(arg(s, 0), arg(s, 1)); setReturn(s, 0); break;
    case 0x7A: setReturn(s, static_cast<std::int32_t>(sif_->getReg(arg(s, 0)))); break;
    case 0x6B: sif_->stopDma(); setReturn(s, 0); break;
    default: return {Action::Unimplemented, 0, "unknown SIF call"};
    }
    return {};
}

} // namespace p3fes::kernel
