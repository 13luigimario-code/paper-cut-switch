#!/usr/bin/env python3
"""The Horizon changes abseil 20240722 needs beyond those Dawn's patch brings (tools/switch/build_deps.sh).

    absl_horizon.py <abseil source folder>

Horizon (newlib over libnx) has no mmap, no visible strerror_r and no ELF auxiliary vector; abseil 20240722
assumes each on any non-Windows ELF target. Each change is a string replacement that stops the build if its
text isn't found (a different abseil), and is skipped when already made."""
import pathlib
import sys

CHANGES = [
    # poison.cc: without mmap (or a sanitizer) its last branch returns before `data` is declared, and the line
    # after the #endif still names it
    ("absl/base/internal/poison.cc",
     "#else\n  return GetBadPointerInternal();\n#endif",
     "#else\n  void* data = nullptr;  // (no mmap, as on Horizon)\n  (void)data;\n  return GetBadPointerInternal();\n#endif"),
    # strerror.cc: newlib declares strerror_r only for some feature macros; strerror's text, copied
    ("absl/base/internal/strerror.cc",
     "const char* StrErrorAdaptor(int errnum, char* buf, size_t buflen) {\n#if defined(_WIN32)",
     "const char* StrErrorAdaptor(int errnum, char* buf, size_t buflen) {\n#if defined(__SWITCH__)\n"
     "  const char* text = strerror(errnum);\n"
     "  if (buflen == 0) return buf;\n"
     "  strncpy(buf, text != nullptr ? text : \"\", buflen - 1);\n"
     "  buf[buflen - 1] = '\\0';\n"
     "  return buf;\n"
     "#elif defined(_WIN32)"),
    # stack consumption (a test aid) measures with signals on an mmap'd stack: not on Horizon
    ("absl/debugging/internal/stack_consumption.h",
     "#elif !defined(__APPLE__) && !defined(_WIN32) &&",
     "#elif !defined(__APPLE__) && !defined(_WIN32) && !defined(__SWITCH__) &&"),
    # failure_signal_handler.cc: newlib's sigaction has no SA_SIGINFO, sa_sigaction or alternate stacks (Horizon
    # raises no signals); its fallback, plain signal(), builds
    ("absl/debugging/failure_signal_handler.cc",
     "#if !defined(_WIN32) && !defined(__wasi__)\n#define ABSL_HAVE_SIGACTION",
     "#if !defined(_WIN32) && !defined(__wasi__) && !defined(__SWITCH__)\n#define ABSL_HAVE_SIGACTION"),
    # the vDSO's ELF image: Linux's
    ("absl/debugging/internal/elf_mem_image.h",
     "!defined(__VXWORKS__) && !defined(__hexagon__)\n",
     "!defined(__VXWORKS__) && !defined(__hexagon__) && !defined(__SWITCH__)\n"),
]


def main():
    root = pathlib.Path(sys.argv[1])
    for rel, old, new in CHANGES:
        path = root / rel
        text = path.read_text()
        if new in text:
            continue
        if old not in text:
            sys.exit(f"absl_horizon.py: {rel} isn't as expected (another abseil version?)")
        path.write_text(text.replace(old, new, 1))
        print(f"absl_horizon.py: {rel}")


if __name__ == "__main__":
    main()
