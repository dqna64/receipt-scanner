#!/usr/bin/env bash
# Fails on two coroutine patterns that GCC mishandles and Clang accepts, so a Clang-only local
# build can't catch them:
# - a bare `co_await` as a Catch2 assertion macro argument, e.g. `REQUIRE(co_await f())`: the
#   co_await re-executes inside the macro's wrapper (f runs 2-3x). Bind the result to a local first.
# - a braced list as a call argument in a co_await statement, e.g. `co_await f(g({a, b}))`:
#   GCC 12 (the deploy image's compiler) fails with "array used as initializer" or an internal
#   compiler error. Build the argument in a statement of its own first.
# Used by the pre-push hook and CI. Usage: check-test-patterns.sh [dir...] (default: tests/)
set -euo pipefail

repo_root="$(git rev-parse --show-toplevel)"
dirs=("$@")
[ ${#dirs[@]} -eq 0 ] && dirs=("$repo_root/tests")

# Slurps each file so a macro split across lines (`REQUIRE(\n  co_await ...`) still matches;
# [^;]* stops the match at the end of the assertion statement. `//` comments are blanked first
# (newlines kept, so line numbers stay right) -- prose like "CHECK (...)" in a comment otherwise
# matches through to the next real co_await.
hits=$(find "${dirs[@]}" -type f \( -name '*.cpp' -o -name '*.h' -o -name '*.hpp' \) -print0 |
  xargs -0 perl -0777 -ne '
    s{//[^\n]*}{}g;
    while (/\b((?:REQUIRE|CHECK)\w*)\s*\([^;]*?\bco_await\b/g) {
      my $line = 1 + (substr($_, 0, $-[0]) =~ tr/\n//);
      print "$ARGV:$line: $1(... co_await ...) -- bind the co_await result to a local first\n";
    }
    # A "({" that opens a raw string such as R"({...})" is JSON text, not a braced list.
    while (/\bco_await\b[^;]*?\(\{(?!")[^;]*;/g) {
      my $line = 1 + (substr($_, 0, $-[0]) =~ tr/\n//);
      print "$ARGV:$line: co_await ...({...}) -- build the braced-list argument in its own statement\n";
    }')

if [ -n "$hits" ]; then
  echo "coroutine patterns that GCC mishandles:" >&2
  echo "$hits" >&2
  exit 1
fi
