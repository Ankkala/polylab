#!/bin/sh
# The tests under AddressSanitizer (with leak checking, which macOS's lacks) and
# UndefinedBehaviorSanitizer on Linux, with GCC and clang, in Docker (Docker Desktop or colima):
# what CI's sanitize job runs, and the single header compiled as C and C++ with warnings as errors,
# as its single-header job does. The tree is copied into the container; logs go to build/linux/.
#
#     scripts/sanitize_linux.sh
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$root/build/linux"
docker run --rm -v "$root":/src:ro -v "$root/build/linux":/out ubuntu:24.04 sh -c '
set -e
apt-get update -qq >/dev/null && apt-get install -y -qq cmake gcc g++ clang python3 >/dev/null 2>&1
fail=0
for cc in gcc clang; do
  rm -rf /w && cp -r /src /w && rm -rf /w/build
  CC=$cc cmake -S /w -B /w/build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DPLOB_SANITIZE=ON -DPLOB_BUILD_STUDIO=OFF >/dev/null
  if ! cmake --build /w/build -j"$(nproc)" > /out/build-$cc.txt 2>&1; then echo "$cc: build failed (build/linux/build-$cc.txt)"; fail=1; continue; fi
  echo "$cc: built with $(grep -c ": warning: " /out/build-$cc.txt) warnings"
  # GCC checks stack use after return by default on Linux, which makes the tests 150 times slower
  if ASAN_OPTIONS=detect_leaks=1:detect_stack_use_after_return=0 UBSAN_OPTIONS=print_stacktrace=1 ctest --test-dir /w/build --output-on-failure > /out/ctest-$cc.txt 2>&1
  then echo "$cc: tests passed"; else echo "$cc: TESTS FAILED (build/linux/ctest-$cc.txt)"; fail=1; fi
done
cd /w && printf "#define PLOB3D_IMPLEMENTATION\n#include \"plob3d.h\"\nint main(void){return 0;}\n" > /tmp/t.c && cp /tmp/t.c /tmp/t.cpp
for c in "gcc -std=c99 /tmp/t.c -lm" "g++ -std=c++17 /tmp/t.cpp" "clang -std=c99 /tmp/t.c -lm" "clang++ -std=c++17 /tmp/t.cpp"; do
  if $c -Wall -Wextra -Werror -Idist -o /tmp/t > /out/header.txt 2>&1; then echo "single header: $c: clean"
  else echo "single header: $c: WARNINGS"; cat /out/header.txt | head -20; fail=1; fi
done
exit $fail'
