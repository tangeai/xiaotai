#ifndef XIAOTAI_HANDOFF202_H
#define XIAOTAI_HANDOFF202_H
#ifdef XIAOTAI_203D1
#include "xiaotai_guard203.h"
#ifdef XIAOTAI_DIAG193
void x203_rx_checkpoint(unsigned now);
#else
#define x203_rx_checkpoint(now) ((void)0)
#endif
#endif
#if defined(XIAOTAI_202D1) && defined(XIAOTAI_DIAG193)
void x202_note(const char *event, unsigned generation, int value);
void x202_poll(unsigned now);
#define X202(event, gen, value) x202_note((event), (gen), (value))
#else
#define X202(event, gen, value) ((void)0)
#define x202_poll(now) ((void)0)
#endif
#endif
