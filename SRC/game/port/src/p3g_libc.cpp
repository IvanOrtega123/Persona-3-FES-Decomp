// The C library functions upstream's libc.h declares, for converted game code: the host's, with
// the PS2's 32-bit size_t. They work on host pointers into guest memory like any converted code.
// Not provided (a converted unit that uses one fails to link, which shows it): printf, sscanf,
// qsort (its comparator is guest code) and realloc (the game's heap is guest state).
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "p3fes/game/port/p3g_prelude.hpp"

namespace p3g::game {

void* memcpy(void* dst, const void* src, size_t size) { return std::memcpy(dst, src, size); }
void* memmove(void* dst, const void* src, size_t size) { return std::memmove(dst, src, size); }
void* memset(void* dst, int value, size_t size) { return std::memset(dst, value, size); }
int memcmp(const void* left, const void* right, size_t size) { return std::memcmp(left, right, size); }
size_t strlen(const char* string) { return static_cast<size_t>(std::strlen(string)); }
char* strcpy(char* dst, const char* src) { return std::strcpy(dst, src); }
char* strncpy(char* dst, const char* src, size_t size) { return std::strncpy(dst, src, size); }
char* strcat(char* dst, const char* src) { return std::strcat(dst, src); }
char* strchr(const char* string, int character) { return const_cast<char*>(std::strchr(string, character)); }
int strcmp(const char* left, const char* right) { return std::strcmp(left, right); }
int strncmp(const char* left, const char* right, size_t size) { return std::strncmp(left, right, size); }
// rw/std/stdlib.h's view (k_fldrc.c reads map ids from file names). The verifier compares it with
// the game's own atoi on every call.
int atoi(const char* string) { return std::atoi(string); }

// The template sprintf in the prelude takes calls with arguments (it passes guest pointers as host
// pointers); this one is a call with the format alone.
int sprintf(char* buffer, const char* fmt, ...)
{
    std::va_list ap;
    va_start(ap, fmt);
    const int n = std::vsprintf(buffer, fmt, ap);
    va_end(ap);
    return n;
}

} // namespace p3g::game
