#include <xmmintrin.h>
#include "p3fes/game/port/p3g.hpp"

#include "p3fes/runtime/guest_memory.hpp"

#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace p3g {

namespace {

const Resolver* gResolver = nullptr;

struct PendingFn {
    std::uint32_t* addr;
    FnRef fn;
};
std::vector<PendingFn>& pendingFunctions()
{
    static std::vector<PendingFn> v;
    return v;
}
thread_local p3fes::hle::Guest* tGuest = nullptr;
thread_local std::uint8_t* tRam = nullptr;
thread_local std::uint8_t* tSpr = nullptr;

std::string hex(u32 v)
{
    char b[16];
    std::snprintf(b, sizeof b, "0x%08X", v);
    return b;
}

} // namespace

void setResolver(const Resolver* resolver) noexcept
{
    gResolver = resolver;
    // The gfn objects constructed before the resolver existed (a converted unit's file-scope
    // tables of guest function pointers, initialized at load time): resolved now, so every
    // table entry has its address before any game code runs. An unresolvable entry stops the
    // process at startup with its name; it must not silently read as NULL, which game code
    // tests for (admini.c: `gAdminiSeqTable[i].adminiExitFunc != NULL`).
    auto& pending = pendingFunctions();
    for (const auto& [addr, f] : pending) {
        try {
            *addr = resolveFunction(f.usa, f.name);
        } catch (const std::exception& ex) {
            std::fputs(ex.what(), stderr);
            std::fputs("\n", stderr);
            std::abort();
        }
    }
    pending.clear();
}

// A gfn constructed while no resolver exists yet (static initialization): parked, and written
// when the resolver is installed. A function-local vector is constructed on first use, safe at
// any static-initialization point.
u32 deferFunction(u32* addr, FnRef f)
{
    if (gResolver != nullptr) return resolveFunction(f.usa, f.name);
    pendingFunctions().emplace_back(addr, f);
    return 0;
}

void fail(const std::string& what) { throw p3fes::hle::GuestCallFailed("converted code: " + what); }

p3fes::hle::Guest& guest()
{
    if (tGuest == nullptr) fail("no guest: converted code runs only inside an adapter or a GuestScope");
    return *tGuest;
}

#if defined(_M_X64) || defined(__x86_64__)
// MXCSR: DAZ bit 6, rounding control bits 13-14 (11 = toward zero), FTZ bit 15.
unsigned enterEeFloatMode() noexcept
{
    const unsigned old = _mm_getcsr();
    _mm_setcsr((old & ~0x6000u) | 0x6000u | 0x8000u | 0x0040u);
    return old;
}
unsigned enterHostFloatMode() noexcept
{
    const unsigned old = _mm_getcsr();
    _mm_setcsr(old & ~(0x6000u | 0x8000u | 0x0040u));
    return old;
}
void restoreFloatMode(unsigned previous) noexcept { _mm_setcsr(previous); }
#else
#error "EE float mode: only x86-64 hosts are handled so far"
#endif

u32 stackPush(std::size_t size, u32& previous) noexcept
{
    auto& sp = guest().cpu().r(29);
    previous = sp.u32(0);
    const u32 a = (previous - static_cast<u32>((size + 15u) & ~std::size_t{15})) & ~15u;
    sp.setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(a))));
    return a;
}

void stackPop(u32 sp) noexcept
{
    guest().cpu().r(29).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(sp))));
}

namespace {
thread_local Frame* tFrame = nullptr;
thread_local u32 tReservedFor = 0;
thread_local u32 tReservedSp = 0;
} // namespace

void noteReservedFrame(u32 eur, u32 entrySp) noexcept
{
    tReservedFor = eur;
    tReservedSp = entrySp;
}

Frame* currentFrame() noexcept { return tFrame; }

Frame::Frame(u32 usaFunction, const char* name) : outer_(tFrame)
{
    const u32 eur = resolveFunction(usaFunction, name);
    const std::uint8_t* code = hostOf(eur);
    u32 w = 0;
    if (code != nullptr) std::memcpy(&w, code, 4);
    const u32 size = (w & 0xFFFF0000u) == 0x27BD0000u && (w & 0x8000u) != 0 ? 0x10000u - (w & 0xFFFFu) : 0;
    auto& sp = guest().cpu().r(29);
    if (tReservedFor == eur && eur != 0) {
        top_ = tReservedSp; // reserved by the binding
        tReservedFor = 0;
    } else {
        restoreSp_ = sp.u32(0);
        top_ = restoreSp_;
        sp.setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(restoreSp_ - size))));
        pushed_ = true;
    }
    bottom_ = top_ - size;
    tFrame = this;
}

Frame::~Frame()
{
    tFrame = outer_;
    if (pushed_)
        guest().cpu().r(29).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(restoreSp_))));
}

u32 Frame::place(std::size_t size, std::size_t align) noexcept
{
    if (align == 0) align = 1;
    // The Metrowerks code aligns a local aggregate of 16 bytes or more to 16 (kwlnInitGameData:
    // 0x1C-byte array at sp+0x60, 0x14-byte records at sp+0x40 and sp+0x20 in a 0x80 frame).
    if (size >= 16 && align < 16) align = 16;
    const std::uint64_t a = (static_cast<std::uint64_t>(top_) - size) & ~static_cast<std::uint64_t>(align - 1);
    if (size > top_ || a < bottom_) return 0;
    top_ = static_cast<u32>(a);
    return top_;
}

GuestScope::GuestScope(p3fes::hle::Guest& g) noexcept
    : previous_(tGuest), previousRam_(tRam), previousSpr_(tSpr), previousFpu_(enterEeFloatMode())
{
    tGuest = &g;
    tRam = g.memory().rdram().data();
    tSpr = g.memory().scratchpad().data();
}

GuestScope::~GuestScope()
{
    restoreFloatMode(previousFpu_);
    tGuest = previous_;
    tRam = previousRam_;
    tSpr = previousSpr_;
}

std::uint8_t* argPtr(u32 a)
{
    if (a == 0) return nullptr;
    using namespace p3fes::runtime;
    const u32 seg = a & 0xF0000000u;
    const bool mirror = seg == 0x00000000u || seg == 0x20000000u || seg == 0x30000000u ||
                        seg == 0x80000000u || seg == 0xA0000000u;
    const bool spr = a - kScratchpadBase < kScratchpadSize;
    if (mirror && (a & 0x0FFFFFFFu) < kRdramSize) return hostOf(a);
    if (spr) return hostOf(a);
    fail("a pointer argument is outside guest memory: " + hex(a));
}

std::uint8_t* hostOf(u32 a) noexcept
{
    using namespace p3fes::runtime;
    if (a == 0) return nullptr;
    if (tRam != nullptr) {
        // kuseg/kseg0/kseg1 and the uncached mirrors (0x20000000, 0x30000000) of RDRAM.
        const u32 seg = a & 0xF0000000u;
        if ((seg == 0x00000000u || seg == 0x20000000u || seg == 0x30000000u || seg == 0x80000000u ||
             seg == 0xA0000000u) &&
            (a & 0x0FFFFFFFu) < kRdramSize)
            return tRam + (a & 0x0FFFFFFFu);
        if (a - kScratchpadBase < kScratchpadSize) return tSpr + (a - kScratchpadBase);
    }
    return reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(a));
}

bool tryGuestOf(const void* p, u32& out) noexcept
{
    using namespace p3fes::runtime;
    const auto* b = static_cast<const std::uint8_t*>(p);
    if (b == nullptr) {
        out = 0;
        return true;
    }
    if (tRam != nullptr && b >= tRam && b < tRam + kRdramSize) {
        out = static_cast<u32>(b - tRam);
        return true;
    }
    if (tSpr != nullptr && b >= tSpr && b < tSpr + kScratchpadSize) {
        out = kScratchpadBase + static_cast<u32>(b - tSpr);
        return true;
    }
    const auto raw = reinterpret_cast<std::uintptr_t>(p);
    // A number smuggled through a pointer type (KWLNTASK_STOP is (void*)0xFFFFFFFF), or a PS2 I/O address.
    if (raw < 0x10000u || (raw >= 0x10000000u && raw < 0x20000000u) || (raw >= 0xFFFF0000u && raw <= 0xFFFFFFFFu)) {
        out = static_cast<u32>(raw);
        return true;
    }
    return false;
}

u32 guestOf(const void* p)
{
    u32 a = 0;
    if (!tryGuestOf(p, a)) fail("a host pointer is stored in guest memory");
    return a;
}

u32 resolveFunction(u32 usa, const char* name)
{
    const u32 a = gResolver != nullptr ? gResolver->function(usa) : 0;
    if (a == 0) fail(std::string("no address in this executable for function ") + name + " (USA " + hex(usa) + ")");
    return a;
}

u32 resolveData(u32 usa, const char* name)
{
    const u32 a = gResolver != nullptr ? gResolver->data(usa) : 0;
    if (a == 0) fail(std::string("no address in this executable for data ") + name + " (USA " + hex(usa) + ")");
    return a;
}

FnRef::operator void*() const { return hostOf(resolveFunction(usa, name)); }

char* lit(u32 usaFunction, const char* text)
{
    struct Key {
        u32 fn;
        const char* text;
        bool operator==(const Key&) const = default;
    };
    struct Hash {
        std::size_t operator()(const Key& k) const noexcept
        {
            return std::hash<const void*>{}(k.text) ^ (static_cast<std::size_t>(k.fn) * 0x9E3779B97F4A7C15ull);
        }
    };
    static std::unordered_map<Key, u32, Hash> cache;
    auto it = cache.find({usaFunction, text});
    if (it == cache.end()) {
        const u32 a = gResolver != nullptr ? gResolver->string(usaFunction, text) : 0;
        it = cache.emplace(Key{usaFunction, text}, a).first;
    }
    if (it->second != 0 && tRam != nullptr) return reinterpret_cast<char*>(hostOf(it->second));
    return const_cast<char*>(text);
}

namespace detail {

namespace {
constexpr unsigned kSp = 29;
}

CallFrame::CallFrame(p3fes::hle::Guest& guest) : g(guest)
{
    savedSp = g.cpu().r(kSp).u32(0);
    sp = savedSp;
}

void CallFrame::setGpr(std::uint64_t v)
{
    if (gpr >= 8) fail("more than 8 integer arguments to a guest function (stack arguments are not handled)");
    const unsigned reg = gpr < 4 ? 4 + gpr : 8 + (gpr - 4);
    g.cpu().r(reg).setU64(0, v);
    ++gpr;
}

void CallFrame::setFpr(float v)
{
    if (fpr >= 8) fail("more than 8 float arguments to a guest function");
    g.cpu().fpu.fpr[12 + fpr++] = std::bit_cast<u32>(v);
}

u32 CallFrame::bounce(const void* host, std::size_t size, bool back)
{
    if (ncopies == std::size(copies)) fail("too many host objects passed to one guest call");
    const u32 n = static_cast<u32>((size + 15) & ~std::size_t{15});
    sp -= n;
    std::uint8_t* dst = g.memory().hostPointer(sp, n);
    if (dst == nullptr) fail("guest stack is not in RAM");
    std::memcpy(dst, host, size);
    if (size < n) std::memset(dst + size, 0, n - size);
    copies[ncopies++] = {sp, const_cast<void*>(host), size, back};
    return sp;
}

std::uint64_t CallFrame::call(u32 function, const char* name)
{
    // Bounced objects sit below the caller's stack pointer; the callee's frame goes below them.
    g.cpu().r(kSp).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(sp))));
    const unsigned fpu = enterHostFloatMode();
    try {
        const std::uint64_t v0 = g.call(function, {});
        restoreFloatMode(fpu);
        return v0;
    } catch (const p3fes::hle::GuestCallFailed& e) {
        restoreFloatMode(fpu);
        g.cpu().r(kSp).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(savedSp))));
        throw p3fes::hle::GuestCallFailed(std::string(name) + ": " + e.what());
    }
}

void CallFrame::finish()
{
    for (unsigned i = 0; i < ncopies; ++i)
        if (copies[i].back)
            std::memcpy(copies[i].host, g.memory().hostPointer(copies[i].guest, static_cast<u32>(copies[i].size)), copies[i].size);
    g.cpu().r(kSp).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(savedSp))));
}

} // namespace detail

} // namespace p3g
