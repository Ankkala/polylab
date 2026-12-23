#!/bin/sh
# The tests under AddressSanitizer (with leak checking, which macOS's lacks) and
# UndefinedBehaviorSanitizer on Linux, with GCC and clang, in Docker (Docker Desktop or colima):
# what CI's sanitize job runs, and the single header compiled as C and C++ with warnings as errors,
# as its single-header job does. The tree is copied into the container; logs go to build/linux/.
# The compilers are in an image of their own, built the first time; GCC and clang run side by side.
#
#     scripts/sanitize_linux.sh
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$root/build/linux"
docker build -q -t plob-sanitize - > "$root/build/linux/image.txt" 2>&1 <<'EOF' || { cat "$root/build/linux/image.txt"; exit 1; }
FROM ubuntu:24.04
RUN apt-get update -qq && apt-get install -y -qq cmake gcc g++ clang python3
EOF
docker run --rm -v "$root":/src:ro -v "$root/build/linux":/out plob-sanitize sh -c '
jobs=$(( ($(nproc) + 1) / 2 ))
tests() { # tests COMPILER
  w=/w-$1
  mkdir $w && tar -C /src --exclude=./build --exclude=./out --exclude=./.git -cf - . | tar -C $w -xf - || return 1
  CC=$1 cmake -S $w -B $w/build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DPLOB_SANITIZE=ON -DPLOB_BUILD_STUDIO=OFF >/dev/null || return 1
  if ! cmake --build $w/build -j"$jobs" > /out/build-$1.txt 2>&1; then echo "$1: build failed (build/linux/build-$1.txt)"; return 1; fi
  echo "$1: built with $(grep -c ": warning: " /out/build-$1.txt) warnings"
  # GCC checks stack use after return by default on Linux, which makes the tests 150 times slower
  if ASAN_OPTIONS=detect_leaks=1:detect_stack_use_after_return=0 UBSAN_OPTIONS=print_stacktrace=1 ctest --test-dir $w/build -j"$jobs" --output-on-failure > /out/ctest-$1.txt 2>&1
  then echo "$1: tests passed"; else echo "$1: TESTS FAILED (build/linux/ctest-$1.txt)"; return 1; fi
}
header() { # header NAME COMPILER...
  n=$1; shift
  if "$@" -Wall -Wextra -Werror -I/src/dist -o /tmp/$n > /out/header-$n.txt 2>&1; then echo "single header: $*: clean"
  else echo "single header: $*: WARNINGS"; head -20 /out/header-$n.txt; return 1; fi
}
printf "#define PLOB3D_IMPLEMENTATION\n#include \"plob3d.h\"\nint main(void){return 0;}\n" > /tmp/t.c && cp /tmp/t.c /tmp/t.cpp
fail=0
tests gcc & a=$!
tests clang & b=$!
wait $a || fail=1
wait $b || fail=1
header gcc gcc -std=c99 /tmp/t.c -lm & a=$!
header g++ g++ -std=c++17 /tmp/t.cpp & b=$!
header clang clang -std=c99 /tmp/t.c -lm & c=$!
header clang++ clang++ -std=c++17 /tmp/t.cpp & d=$!
for p in $a $b $c $d; do wait $p || fail=1; done
exit $fail'
