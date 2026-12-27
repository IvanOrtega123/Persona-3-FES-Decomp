// Runtime of the game code converted from the upstream decompilation (docs/native-game-code.md,
// "Converter design"). Every converted unit includes this header first.
//
// The converted C runs as host C++ on the game's own data in guest memory:
//
//  * Data stays where the PS2 code expects it. C++ reaches it through host pointers into the
//    guest RAM buffer, so `work->state++` is an ordinary memory access.
//  * A pointer stored in guest memory (a struct field, a global) is a `gptr<T>`: 4 bytes holding
//    the guest address, converting to and from `T*`. Function pointers are `gfn<Sig>`, also a
//    4-byte guest address, everywhere. So structure layouts stay byte-identical to the PS2's.
//  * Globals are guest data: `P3G_DATA(T, name, usa)` is the object at the executable's address of
//    the upstream symbol (identified by its USA address; the executable's binding maps it).
//  * A call to a function that has no C++ version yet goes to the original code on the
//    interpreter (`callGuest`); a converted function is entered from guest code through an
//    adapter (`Adapter`) bound at its entry.
//
// Nothing here knows an executable: game/<executable> installs a Resolver.
#pragma once

#include "p3fes/hle/guest.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace p3g {

using u32 = std::uint32_t;

// ---------------------------------------------------------------------------------------------
// The guest the converted code is running on.

// Maps upstream (USA) addresses of functions and data to the running executable's.
struct Resolver {
    virtual ~Resolver() = default;
    virtual u32 function(u32 usa) const = 0; // 0: unknown
    virtual u32 data(u32 usa) const = 0;     // 0: unknown
    // The executable's copy of a string literal of a converted function (0: none known).
    virtual u32 string(u32 usaFunction, const char* text) const = 0;
};

void setResolver(const Resolver* resolver) noexcept;
[[noreturn]] void fail(const std::string& what);

// The guest of the innermost converted function being run (set by Adapter and by tests).
p3fes::hle::Guest& guest();

class GuestScope {
public:
    explicit GuestScope(p3fes::hle::Guest& g) noexcept;
    ~GuestScope();
    GuestScope(const GuestScope&) = delete;
    GuestScope& operator=(const GuestScope&) = delete;

private:
    p3fes::hle::Guest* previous_;
    std::uint8_t* previousRam_;
    std::uint8_t* previousSpr_;
    unsigned previousFpu_;
};

// The EE FPU's arithmetic, as far as the host's single-precision unit can give it: results rounded
// toward zero, denormal operands and results as zero. Set while converted code runs, and put back
// to the host's own mode while guest code (the interpreter, native replacements) runs. What still
// differs: a PS2 float with exponent 255 is a number, not Inf/NaN, and overflow clamps to
// 0x7FFFFFFF (docs/native-game-code.md).
unsigned enterEeFloatMode() noexcept;   // returns the previous mode
std::uint8_t* hostOf(u32 a) noexcept;
u32 stackPush(std::size_t size, u32& previous) noexcept; // lowers the guest $sp (16-aligned); returns it
void stackPop(u32 sp) noexcept;
u32 resolveFunction(u32 usa, const char* name);

// A pointer argument of a converted function: as hostOf, but a guest address outside the RDRAM
// and the scratchpad never becomes a host pointer to dereference (hostOf's fallback reinterprets
// such an address, and converted code reading it would crash the process instead of failing the
// call: a verify shadow cannot take a wild pointer, and the skip says the address).
std::uint8_t* argPtr(u32 a);

// The original's stack frame of a converted function that keeps locals on the guest stack.
// Entered from guest code, the binding has already reserved it (`addiu $sp, $sp, -n` at the
// original's entry); called from other converted code, it is reserved here. Locals are placed
// from the top of the frame down in declaration order, as the Metrowerks code lays them out
// (observed in mdl00317730 and func_001875f0, docs/native-game-code.md), so a field the C never
// writes reads the bytes the original would read there.
class Frame {
public:
    Frame(u32 usaFunction, const char* name);
    ~Frame();
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;
    // A local of `size` bytes aligned to `align`: its guest address, or 0 when the frame is full.
    u32 place(std::size_t size, std::size_t align) noexcept;
    void release(u32 previousTop) noexcept { top_ = previousTop; }
    u32 top() const noexcept { return top_; }

private:
    Frame* outer_;
    u32 top_ = 0, bottom_ = 0, restoreSp_ = 0;
    bool pushed_ = false;
};
Frame* currentFrame() noexcept;
// The binding: guest code entered `eur` with $sp at `entrySp` and the frame below it reserved.
void noteReservedFrame(u32 eur, u32 entrySp) noexcept;

// A local whose address reaches other code (an array passed to a function, `&local`): kept on
// the guest stack, as the original keeps it, so guest code reads and writes the real object
// (a host copy would have to guess its size: `char path[0x100]` filled by the callee).
template <typename T>
class StackLocal {
public:
    StackLocal() noexcept
    {
        Frame* f = currentFrame();
        u32 a = 0;
        if (f != nullptr) {
            frameTop_ = f->top();
            a = f->place(sizeof(T), alignof(T));
            if (a != 0) frame_ = f;
        }
        if (a == 0) a = stackPush(sizeof(T), saved_);
        p_ = reinterpret_cast<T*>(hostOf(a));
    }
    ~StackLocal()
    {
        if (frame_ != nullptr) frame_->release(frameTop_);
        else stackPop(saved_);
    }
    StackLocal(const StackLocal&) = delete;
    StackLocal& operator=(const StackLocal&) = delete;
    T& operator*() const noexcept { return *p_; }

private:
    Frame* frame_ = nullptr;
    u32 frameTop_ = 0;
    u32 saved_ = 0;
    T* p_ = nullptr;
};
void restoreFloatMode(unsigned previous) noexcept;
unsigned enterHostFloatMode() noexcept; // returns the previous mode

// Host address of guest address `a` (RDRAM, its mirrors, the scratchpad). Other values, which the
// game only ever uses as numbers smuggled through a pointer type, come back unchanged; using one
// as memory is a host access violation (they are below 0x10000 or in the PS2's I/O range).
std::uint8_t* hostOf(u32 a) noexcept;
// Guest address of a host pointer into guest memory; 0 for null; small numbers unchanged.
// Returns false when `p` is a host object (a C++ local or constant) instead.
bool tryGuestOf(const void* p, u32& out) noexcept;
u32 guestOf(const void* p);

u32 resolveFunction(u32 usa, const char* name);
u32 resolveData(u32 usa, const char* name);

// C's casts between integers and pointers, as the PS2 does them: an integer is a guest address
// (`(void*)0x717fb` is the guest's number 0x717fb, `(u32)ptr` the guest address of `ptr`).
// toPtr also takes pointers, for macros whose `(void*)(x)` sees both (RwRenderStateSet).
template <typename S>
struct gfn;
template <typename P>
inline constexpr bool isGfn = false;
template <typename S>
inline constexpr bool isGfn<gfn<S>> = true;

template <typename P, typename I>
    requires(std::is_pointer_v<P> || isGfn<P>)
P toPtr(const I& v) noexcept
{
    if constexpr (isGfn<P>) {
        if constexpr (std::is_integral_v<I> || std::is_enum_v<I>) return P(static_cast<u32>(v));
        else return (P)(v);
    } else if constexpr (std::is_integral_v<I> || std::is_enum_v<I>) return reinterpret_cast<P>(hostOf(static_cast<u32>(v)));
    else if constexpr (std::is_pointer_v<I>) return (P)(v);
    else return (P)(v); // gptr, gfn: their own conversions
}
template <typename I, typename V>
    requires(std::is_integral_v<I> || std::is_enum_v<I>)
I toInt(const V& v)
{
    if constexpr (std::is_pointer_v<V>) {
        if constexpr (std::is_function_v<std::remove_pointer_t<V>>)
            static_assert(!sizeof(V), "a host function's address has no guest value");
        else
            return static_cast<I>(guestOf(v));
    } else if constexpr (requires { v.addr; }) {
        return static_cast<I>(v.addr); // gptr, gfn
    } else if constexpr (std::is_array_v<V>) {
        return static_cast<I>(guestOf(&v[0])); // an array decays to its first element's address
    } else {
        return static_cast<I>(v);
    }
}

// A string literal of the converted function `usaFunction`: the executable's copy when there is
// one (so a pointer the guest keeps is the one the original code would keep), else the C++ text.
char* lit(u32 usaFunction, const char* text);
#define P3G_STR(usaFunction, text) (::p3g::lit((usaFunction), (text)))

// ---------------------------------------------------------------------------------------------
// Guest pointers.

template <typename T>
struct gptr {
    u32 addr;

    gptr() = default;
    constexpr gptr(std::nullptr_t) noexcept : addr(0) {}
    gptr(T* p) : addr(guestOf(p)) {}
    // C assigns integers to pointers (with a warning): the integer is a guest address.
    template <typename I>
        requires(std::is_integral_v<I> && !std::is_same_v<I, bool>)
    gptr(I v) noexcept : addr(static_cast<u32>(v)) {}
    // C converts void* to any object pointer implicitly.
    template <typename V>
        requires(std::is_void_v<V> && !std::is_void_v<T>)
    gptr(V* p) : addr(guestOf(p)) {}
    template <typename U>
        requires(!std::is_same_v<U, T> && std::is_convertible_v<U*, T*>)
    gptr(gptr<U> p) noexcept : addr(p.addr) {}

    operator T*() const noexcept { return reinterpret_cast<T*>(hostOf(addr)); }
    template <typename U>
    explicit operator U*() const noexcept { return reinterpret_cast<U*>(hostOf(addr)); }
    explicit operator u32() const noexcept { return addr; }
    T* operator->() const noexcept { return *this; }

    gptr& operator++() noexcept { addr += sizeof(T); return *this; }
    gptr& operator--() noexcept { addr -= sizeof(T); return *this; }
    gptr operator++(int) noexcept { gptr o = *this; addr += sizeof(T); return o; }
    gptr operator--(int) noexcept { gptr o = *this; addr -= sizeof(T); return o; }
    gptr& operator+=(std::ptrdiff_t n) noexcept { addr += static_cast<u32>(n * sizeof(T)); return *this; }
    gptr& operator-=(std::ptrdiff_t n) noexcept { addr -= static_cast<u32>(n * sizeof(T)); return *this; }
};

template <typename T>
    requires std::is_void_v<T>
struct gptr<T> {
    u32 addr;

    gptr() = default;
    constexpr gptr(std::nullptr_t) noexcept : addr(0) {}
    gptr(T* p) : addr(guestOf(p)) {}
    template <typename U>
    gptr(gptr<U> p) noexcept : addr(p.addr) {}

    template <typename I>
        requires(std::is_integral_v<I> && !std::is_same_v<I, bool>)
    gptr(I v) noexcept : addr(static_cast<u32>(v)) {}
    operator T*() const noexcept { return hostOf(addr); }
    // `(void*)p` on a const void pointer: C casts the const away.
    explicit operator void*() const noexcept
        requires std::is_const_v<T>
    {
        return hostOf(addr);
    }
    // void* converts to any object pointer in C.
    template <typename U>
        requires(!std::is_void_v<U>)
    operator U*() const noexcept { return reinterpret_cast<U*>(hostOf(addr)); }
    explicit operator u32() const noexcept { return addr; }
};

static_assert(sizeof(gptr<int>) == 4 && alignof(gptr<int>) == 4 && std::is_trivially_copyable_v<gptr<int>>);
static_assert(sizeof(gptr<void>) == 4 && std::is_trivially_copyable_v<gptr<void>>);

// ---------------------------------------------------------------------------------------------
// Calls into guest code.

// A function named by its upstream (USA) entry, as a value.
struct FnRef {
    u32 usa;
    const char* name;
    // A function's address kept as data (a task's next update, returned as void*).
    operator void*() const;
};

// A gfn constructed while no resolver is installed yet (static initialization): parked, and
// written when the resolver is (p3g.cpp setResolver).
u32 deferFunction(u32* addr, FnRef f);

// A whole-structure assignment: memcpy, never a compiler-widened aligned copy. The host
// compiler may widen a struct copy into aligned 16-byte stores trusting the record's declared
// alignment, but a guest instance can sit at any 8-byte address (RenderWare packs matrices into
// frames; Metrowerks emitted lw/sw for such copies - a movaps on the host crashed on one:
// docs/native-game-code.md).
template <typename T>
void copyAssign(T& dst, const T& src)
{
    static_assert(std::is_trivially_copyable_v<T>);
    std::memcpy(&dst, &src, sizeof(T));
}

template <typename Sig>
struct gfn;

namespace detail {

// A void* result, which C converts to any object pointer without a cast.
struct VoidResult {
    void* p;
    operator void*() const noexcept { return p; }
    template <typename T>
        requires(!std::is_void_v<T>)
    operator T*() const noexcept { return static_cast<T*>(p); }
    // `(u32)call()`: the guest address.
    template <typename I>
        requires(std::is_integral_v<I> && !std::is_same_v<I, bool>)
    explicit operator I() const { return static_cast<I>(guestOf(p)); }
    template <typename T>
    operator gptr<T>() const { return gptr<T>(static_cast<T*>(p)); }
};
template <typename R>
using CResult = std::conditional_t<std::is_same_v<R, void*>, VoidResult, R>;

// C's implicit conversion of an argument to a parameter type.
template <typename To, typename From>
To cconv(From&& v)
{
    using D = std::decay_t<From>;
    if constexpr (std::is_convertible_v<From, To>) return v;
    else if constexpr (std::is_enum_v<To> && (std::is_arithmetic_v<D> || std::is_enum_v<D>)) return static_cast<To>(v);
    else return (To)(v);
}

struct CallFrame {
    p3fes::hle::Guest& g;
    unsigned gpr = 0;
    unsigned fpr = 0;
    u32 savedSp;
    u32 sp;
    struct Copy {
        u32 guest;
        void* host;
        std::size_t size;
        bool back;
    };
    Copy copies[8]{};
    unsigned ncopies = 0;

    explicit CallFrame(p3fes::hle::Guest& guest);
    void setGpr(std::uint64_t v);
    void setFpr(float v);
    // A host object passed by pointer: copied to the guest stack (and back, unless const).
    u32 bounce(const void* host, std::size_t size, bool back);
    std::uint64_t call(u32 function, const char* name);
    void finish();
};

template <typename T>
void pass(CallFrame& f, const T& v)
{
    using D = std::decay_t<T>;
    if constexpr (std::is_same_v<D, float>) {
        f.setFpr(v);
    } else if constexpr (std::is_same_v<D, double>) {
        f.setFpr(static_cast<float>(v)); // varargs promote float to double; the EE passes singles
    } else if constexpr (std::is_enum_v<D>) {
        f.setGpr(static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::underlying_type_t<D>>(v))));
    } else if constexpr (std::is_integral_v<D>) {
        if constexpr (sizeof(D) == 8) f.setGpr(static_cast<std::uint64_t>(v));
        else if constexpr (std::is_signed_v<D>) f.setGpr(static_cast<std::uint64_t>(static_cast<std::int64_t>(v)));
        else f.setGpr(static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(static_cast<u32>(v)))));
    } else if constexpr (std::is_same_v<D, std::nullptr_t>) {
        f.setGpr(0);
    } else if constexpr (requires { v.addr; }) { // gptr, gfn
        f.setGpr(static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(v.addr))));
    } else if constexpr (std::is_same_v<D, FnRef>) {
        f.setGpr(static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(resolveFunction(v.usa, v.name)))));
    } else if constexpr (std::is_pointer_v<D>) {
        using P = std::remove_pointer_t<D>;
        u32 a = 0;
        if (!tryGuestOf(v, a)) {
            if constexpr (std::is_same_v<std::remove_cv_t<P>, char>) {
                a = f.bounce(v, std::strlen(v) + 1, !std::is_const_v<P>);
            } else if constexpr (!std::is_void_v<P> && !std::is_function_v<P> && requires { sizeof(P); }) {
                a = f.bounce(v, sizeof(P), !std::is_const_v<P>);
            } else {
                fail("a host object of unknown size is passed to guest code");
            }
        }
        f.setGpr(static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(a))));
    } else {
        static_assert(sizeof(D) == 0, "argument type the EE calling convention binding does not handle");
    }
}

template <typename R>
R result(CallFrame& f, std::uint64_t v0)
{
    if constexpr (std::is_void_v<R>) {
        (void)f; (void)v0;
    } else if constexpr (std::is_same_v<R, float>) {
        return std::bit_cast<float>(f.g.cpu().fpu.fpr[0]);
    } else if constexpr (std::is_pointer_v<R>) {
        return reinterpret_cast<R>(hostOf(static_cast<u32>(v0)));
    } else if constexpr (requires(R r) { r.addr; }) {
        R r;
        r.addr = static_cast<u32>(v0);
        return r;
    } else if constexpr (std::is_enum_v<R>) {
        return static_cast<R>(static_cast<std::underlying_type_t<R>>(v0));
    } else {
        return static_cast<R>(v0);
    }
}

} // namespace detail

// Calls guest function `function` (the executable's address) with C++ arguments.
template <typename R, typename... A>
R callGuest(u32 function, const char* name, const A&... args)
{
    detail::CallFrame f(guest());
    (detail::pass(f, args), ...);
    const std::uint64_t v0 = f.call(function, name);
    if constexpr (std::is_void_v<R>) {
        f.finish();
    } else {
        R r = detail::result<R>(f, v0);
        f.finish();
        return r;
    }
}

// The executable's address of upstream function `Usa`, looked up once.
template <u32 Usa>
u32 fnAddress(const char* name)
{
    static const u32 a = resolveFunction(Usa, name);
    return a;
}

// A guest function pointer: the address only. Calling it runs the guest code there (which may be
// a converted function, reached through its adapter).
template <typename R, typename... A>
struct gfn<R(A...)> {
    u32 addr;

    gfn() = default;
    constexpr gfn(std::nullptr_t) noexcept : addr(0) {}
    // Static initialization happens before the resolver is installed: parked and resolved then
    // (p3g.cpp setResolver); runtime construction resolves immediately.
    gfn(FnRef f) : addr(deferFunction(&addr, f)) {}
    template <typename S>
    gfn(gfn<S> o) noexcept : addr(o.addr) {}
    explicit gfn(u32 a) noexcept : addr(a) {}
    // `(Func)ptr`: a guest pointer used as a code address (a task's next update function).
    template <typename V>
        requires(!std::is_function_v<V>)
    explicit gfn(V* p) : addr(guestOf(p)) {}
    explicit operator u32() const noexcept { return addr; }
    explicit operator bool() const noexcept { return addr != 0; }
    friend bool operator==(gfn a, gfn b) noexcept { return a.addr == b.addr; }
    friend bool operator==(gfn a, std::nullptr_t) noexcept { return a.addr == 0; }
    friend bool operator==(gfn a, FnRef b) { return a.addr == resolveFunction(b.usa, b.name); }

    // Arguments convert as C converts them (an int for an enum parameter, void* for T*).
    template <typename... V>
        requires(sizeof...(V) == sizeof...(A))
    detail::CResult<R> operator()(V&&... v) const
    {
        if constexpr (std::is_void_v<R>) callGuest<R>(addr, "function pointer", detail::cconv<A>(std::forward<V>(v))...);
        else return detail::CResult<R>{callGuest<R>(addr, "function pointer", detail::cconv<A>(std::forward<V>(v))...)};
    }
    const gfn& operator*() const noexcept { return *this; } // (*fp)(...)
};

template <typename R, typename... A>
struct gfn<R(A..., ...)> {
    const gfn& operator*() const noexcept { return *this; }
    u32 addr;

    gfn() = default;
    constexpr gfn(std::nullptr_t) noexcept : addr(0) {}
    // Static initialization happens before the resolver is installed: parked and resolved then
    // (p3g.cpp setResolver); runtime construction resolves immediately.
    gfn(FnRef f) : addr(deferFunction(&addr, f)) {}
    template <typename S>
    gfn(gfn<S> o) noexcept : addr(o.addr) {}
    explicit operator bool() const noexcept { return addr != 0; }
    friend bool operator==(gfn a, gfn b) noexcept { return a.addr == b.addr; }

    template <typename... V>
    R operator()(A... a, V... v) const { return callGuest<R>(addr, "function pointer", a..., v...); }
};

static_assert(sizeof(gfn<void(int)>) == 4);

// ---------------------------------------------------------------------------------------------
// Guest data.

template <typename T, u32 Usa>
T& data(const char* name)
{
    static const u32 a = resolveData(Usa, name);
    return *reinterpret_cast<T*>(hostOf(a));
}

// ---------------------------------------------------------------------------------------------
// Entering a converted function from guest code.

struct Adapter {
    p3fes::hle::Guest& g;
    unsigned gpr = 0;
    unsigned fpr = 0;

    template <typename T>
    T arg()
    {
        if constexpr (std::is_same_v<T, float>) {
            if (fpr >= 8) fail("more than 8 float arguments");
            return std::bit_cast<float>(g.cpu().fpu.fpr[12 + fpr++]);
        } else {
            if (gpr >= 8) fail("more than 8 integer arguments (stack arguments are not handled)");
            const unsigned reg = gpr < 4 ? 4 + gpr : 8 + (gpr - 4);
            ++gpr;
            const std::uint64_t v = g.cpu().r(reg).u64(0);
            if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(argPtr(static_cast<u32>(v)));
            else if constexpr (requires(T t) { t.addr; }) { T t; t.addr = static_cast<u32>(v); return t; }
            else if constexpr (std::is_enum_v<T>) return static_cast<T>(static_cast<std::underlying_type_t<T>>(v));
            else return static_cast<T>(v);
        }
    }

    template <typename T>
    void ret(const T& v)
    {
        using D = std::decay_t<T>;
        if constexpr (std::is_same_v<D, float>) {
            g.cpu().fpu.fpr[0] = std::bit_cast<u32>(v);
        } else if constexpr (std::is_pointer_v<D>) {
            g.ret(static_cast<std::uint32_t>(v ? guestOf(v) : 0));
        } else if constexpr (requires { v.addr; }) {
            g.ret(v.addr);
        } else if constexpr (std::is_enum_v<D>) {
            g.ret(static_cast<std::int32_t>(v));
        } else if constexpr (std::is_same_v<D, bool>) {
            g.ret(static_cast<std::int32_t>(v));
        } else {
            g.ret(v);
        }
    }
};

// One converted function, as a unit registers it: upstream (USA) entry, name, adapter.
struct PortedFunction {
    u32 usa;
    const char* name;
    bool returnsValue;
    void (*enter)(p3fes::hle::Guest&);
    bool returnsFloat = false; // result in $f0 (the verifier compares it there)
};

} // namespace p3g
