// Runs WiiCompiled's platform tests as one program on the build machine, through the same harness the PS5 app
// uses (scripts/platform_tests_build.py): renamed mains, per-test symbol suffixes, one process. If they pass here
// as they do under ctest, the harness changes nothing, and a failure on the console is the console's.
#include "platform_tests.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// A program runs at most once per process (WiiCompiled maps guest memory once per process); a second run of the
// same program goes to a fresh copy of this program, through PTEST_ONLY.
// A test that re-launches its own program (nand_commit's exit-child) reaches this program instead; PTEST_CURRENT,
// set before each test, sends the child's arguments back to that test. PTEST_ONLY runs one test.
int main(int argc, char **argv)
{
    if (const char *current = std::getenv("PTEST_CURRENT"); current != nullptr && argc > 1)
        for (const PlatformTest &t : platform_tests)
            if (std::strcmp(t.name, current) == 0 && t.fn != nullptr)
                return t.fn(argc, argv);
    const char *only = std::getenv("PTEST_ONLY");
    unsigned pass = 0, fail = 0;
    bool ran[sizeof(platform_tests) / sizeof(platform_tests[0])] = {};
    for (const PlatformTest &t : platform_tests)
    {
        if (only != nullptr && std::strcmp(t.name, only) != 0)
            continue;
        if (t.fn != nullptr && ran[t.program])
        {
            const std::string command = std::string("PTEST_ONLY=") + t.name + " \"" + argv[0] + "\"";
            const int status = std::system(command.c_str());
            std::printf("%s %s (fresh process)\n", status == 0 ? "PASS" : "FAIL", t.name);
            status == 0 ? ++pass : ++fail;
            continue;
        }
        if (t.fn != nullptr)
            ran[t.program] = true;
        setenv("PTEST_CURRENT", t.name, 1);
        if (t.fn == nullptr)
        {
            std::printf("NOT BUILT %s: %s\n", t.name, t.compile_error);
            ++fail;
            continue;
        }
        char *test_argv[5] = {argv[0]};
        for (int a = 0; a < t.arg_count; ++a)
            test_argv[a + 1] = const_cast<char *>(t.args[a]);
        std::fflush(stdout);
        const int code = t.fn(t.arg_count + 1, test_argv);
        std::fflush(stdout);
        std::printf("%s %s %d\n", code == 0 ? "PASS" : "FAIL", t.name, code);
        code == 0 ? ++pass : ++fail;
    }
    std::printf("harness on the build machine: %u passed, %u failed\n", pass, fail);
    return fail == 0 ? 0 : 1;
}
