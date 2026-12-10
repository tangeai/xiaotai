# Lua 5.4.9 core

These files are the unmodified interpreter, parser, auxiliary API and headers
from the [Lua 5.4.9 source archive](https://www.lua.org/ftp/lua-5.4.9.tar.gz).
The upstream SHA-256 is
`2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6`.
The MIT copyright and permission notice are in [LICENSE](LICENSE).

To verify a vendor copy, check the archive SHA-256, extract it, and compare
each tracked `.c` and `.h` byte-for-byte with `lua-5.4.9/src/`.
`core.cmake` selects the Lua core and auxiliary library. The standalone
interpreter and the standard Lua libraries are excluded. The firmware and
host tests compile the core with `LUAI_MAXCCALLS=24`.
