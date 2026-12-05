// What ended the program, when a C++ exception does: newlib's abort() exits with 1 and no word, and devkitA64's
// libstdc++ terminates without its verbose handler. This one, installed before the constructors run (the
// first of them, priority 101), logs the exception's type and message first.
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <typeinfo>

#include <cxxabi.h>

namespace {

// (to stdout and stderr both: the log is stdout's, and the game's own logging may have taken stderr over)
#define BOTH(...)                                                                                                     \
  do {                                                                                                                \
    std::fprintf(stdout, __VA_ARGS__);                                                                                \
    std::fprintf(stderr, __VA_ARGS__);                                                                                \
  } while (0)

[[noreturn]] void terminateLogged() {
  BOTH("[switch] std::terminate: ");
  if (std::type_info* type = abi::__cxa_current_exception_type()) {
    int status = 0;
    char* name = abi::__cxa_demangle(type->name(), nullptr, nullptr, &status);
    BOTH("an uncaught %s", status == 0 && name != nullptr ? name : type->name());
    std::free(name);
    try {
      throw;
    } catch (const std::exception& e) {
      BOTH(": %s", e.what());
    } catch (...) {
    }
    BOTH("\n");
  } else {
    BOTH("no exception (a noexcept function threw, or terminate was called)\n");
  }
  std::fflush(stderr);
  std::fflush(stdout);
  std::abort();
}

__attribute__((constructor(101))) void installTerminate() {
  std::set_terminate(terminateLogged);
}

} // namespace
