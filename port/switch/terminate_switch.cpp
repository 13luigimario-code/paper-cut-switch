// What ended the program, when a C++ exception does: newlib's abort() exits with 1 and no word, and devkitA64's
// libstdc++ terminates without its verbose handler. This one, installed before the constructors run (the
// first of them, priority 101), logs the exception's type and message first.
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <typeinfo>

#include <cxxabi.h>

namespace {

[[noreturn]] void terminateLogged() {
  std::fprintf(stderr, "[switch] std::terminate: ");
  if (std::type_info* type = abi::__cxa_current_exception_type()) {
    int status = 0;
    char* name = abi::__cxa_demangle(type->name(), nullptr, nullptr, &status);
    std::fprintf(stderr, "an uncaught %s", status == 0 && name != nullptr ? name : type->name());
    std::free(name);
    try {
      throw;
    } catch (const std::exception& e) {
      std::fprintf(stderr, ": %s", e.what());
    } catch (...) {
    }
    std::fprintf(stderr, "\n");
  } else {
    std::fprintf(stderr, "no exception (a noexcept function threw, or terminate was called)\n");
  }
  std::fflush(stderr);
  std::fflush(stdout);
  std::abort();
}

__attribute__((constructor(101))) void installTerminate() {
  std::set_terminate(terminateLogged);
}

} // namespace
