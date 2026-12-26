PHP_ARG_ENABLE(chunklight, whether to enable chunklight support,
[  --enable-chunklight          Enable chunklight support])

if test "$PHP_CHUNKLIGHT" != "no"; then
  PHP_REQUIRE_CXX()
  PHP_NEW_EXTENSION(chunklight, chunklight.cpp, $ext_shared,, -std=c++17 -fno-strict-aliasing, yes)
fi
