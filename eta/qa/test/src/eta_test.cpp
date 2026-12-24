#define BOOST_TEST_MODULE eta.unit.test
#include <boost/test/unit_test.hpp>

#include <cstdlib>
#include <stdexcept>

#include <eta/runtime/nng_init.h>

namespace {

struct TestEnvironmentFixture {
    TestEnvironmentFixture() {
#if defined(_WIN32)
        _putenv_s("ETA_MODULE_PATH", "");
#else
        unsetenv("ETA_MODULE_PATH");
#endif
        // Several suites call nng directly, before any runtime code would.
        if (eta::runtime::ensure_nng_initialized() != 0) throw std::runtime_error("nng_init failed");
    }
};

BOOST_GLOBAL_FIXTURE(TestEnvironmentFixture);

} // namespace
