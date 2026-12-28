#pragma once

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace jsfs_test {

using TestFn = void (*)();

struct TestCase {
    std::string name;
    TestFn fn;
};

inline std::vector<TestCase>& Tests()
{
    static std::vector<TestCase> tests;
    return tests;
}

inline int& FailureCount()
{
    static int count = 0;
    return count;
}

inline int& CheckCount()
{
    static int count = 0;
    return count;
}

struct Registrar {
    Registrar(const char* name, TestFn fn)
    {
        Tests().push_back({name, fn});
    }
};

inline int RunAll(int argc, char** argv)
{
    const char* filter = argc > 1 ? argv[1] : nullptr;
    for (const auto& test : Tests()) {
        if (filter != nullptr && std::strstr(test.name.c_str(), filter) == nullptr) {
            continue;
        }
        const int before = FailureCount();
        test.fn();
        std::printf("%-8s %s\n", FailureCount() == before ? "PASS" : "FAIL", test.name.c_str());
    }
    std::printf("%d checks, %d failures\n", CheckCount(), FailureCount());
    return FailureCount() == 0 ? 0 : 1;
}

}  // namespace jsfs_test

#define JSFS_TEST(name)                                                        \
    static void JsfsTest_##name();                                             \
    static ::jsfs_test::Registrar kReg_##name{#name, &JsfsTest_##name};        \
    static void JsfsTest_##name()

#define JSFS_TEST_MAIN()                                    \
    int main(int argc, char** argv)                         \
    {                                                       \
        return ::jsfs_test::RunAll(argc, argv);             \
    }

#define JSFS_CHECK(cond)                                                    \
    do {                                                                    \
        ++::jsfs_test::CheckCount();                                        \
        if (!(cond)) {                                                      \
            ++::jsfs_test::FailureCount();                                  \
            std::printf("  check failed: %s (%s:%d)\n", #cond, __FILE__,    \
                        __LINE__);                                          \
        }                                                                   \
    } while (0)

#define JSFS_CHECK_EQ(a, b)                                                  \
    do {                                                                     \
        ++::jsfs_test::CheckCount();                                         \
        if (!((a) == (b))) {                                                 \
            ++::jsfs_test::FailureCount();                                   \
            std::printf("  check failed: %s == %s (%s:%d)\n", #a, #b,        \
                        __FILE__, __LINE__);                                 \
        }                                                                    \
    } while (0)
