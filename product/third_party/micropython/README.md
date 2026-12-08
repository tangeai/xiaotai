# MicroPython 1.29.0 Embed

The generated Embed sources are pinned to upstream
`0fd6c573ea815774668bbb16b8e197c8822368b2`. The [tag archive](https://codeload.github.com/micropython/micropython/tar.gz/refs/tags/v1.29.0)
has SHA-256 `8072f6ad42c0e3bbfca88ed09bf8f1106ce207a39129af920f70081b8f2fe286`.
Retain the upstream [LICENSE](LICENSE). The host supplies its own lifetime,
GC entry and recovery logic, so the example `port/embed_util.c` is excluded.

Generate the sources with the archive's `ports/embed/embed.mk`, the included
`mpconfigport.h`, and a Makefile containing
`include $(MICROPYTHON_TOP)/ports/embed/embed.mk`. Pass the extracted
archive path as `MICROPYTHON_TOP` and compare the output files with this
directory. The ordinary firmware build uses the pinned generated source
offline. The Xtensa build uses the upstream portable setjmp NLR backend.
