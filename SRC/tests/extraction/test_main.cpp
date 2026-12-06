#include "../support/test_framework.hpp"

int main(int argc, char** argv)
{
    return p3fes::test::runAll(argc > 1 ? argv[1] : nullptr);
}
