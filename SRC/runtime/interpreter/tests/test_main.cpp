// Runs the interpreter tests, then requires that every decoded operation was executed
// successfully by at least one test (AGENTS.md 16.3: every CPU instruction has a test).
#include "interp_test_support.hpp"

#include <iostream>

namespace itest {
std::set<p3fes::mips::Op>& coverage()
{
    static std::set<p3fes::mips::Op> ops;
    return ops;
}
} // namespace itest

int main(int argc, char** argv)
{
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int status = p3fes::test::runAll(filter);
    if (filter == nullptr) {
        using p3fes::mips::Op;
        unsigned missing = 0;
        for (unsigned n = 1; n < static_cast<unsigned>(Op::Count); ++n) {
            const auto op = static_cast<Op>(n);
            if (itest::coverage().count(op) == 0) {
                std::cout << "[ MISS ] no test executes " << p3fes::mips::info(op).mnemonic << " (op " << n << ")\n";
                ++missing;
            }
        }
        std::cout << (static_cast<unsigned>(Op::Count) - 1 - missing) << '/' << (static_cast<unsigned>(Op::Count) - 1)
                  << " operations executed by tests\n";
        if (missing != 0) status = 1;
    }
    return status;
}
