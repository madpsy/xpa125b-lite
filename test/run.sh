#!/bin/sh
# Builds and runs the host-side tests: the pure logic (logic.cpp), and the PTT core (ptt.cpp) against a simulated chip.
set -e
cd "$(dirname "$0")/.."
out="${TMPDIR:-/tmp}/xpa125b-lite-test-bin"
mkdir -p "$out"
flags="-std=c++17 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined"
${CXX:-c++} $flags -o "$out/logic" test/test_logic.cpp logic.cpp
"$out/logic"
${CXX:-c++} $flags -Itest/fake -o "$out/ptt" test/test_ptt.cpp ptt.cpp logic.cpp
"$out/ptt"
