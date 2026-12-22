#ifndef UPLINK143_H
#define UPLINK143_H
#include <stdint.h>
/* All observers return void: never participate in admission or scheduling. */
void u143_count(unsigned kind,int rc);
void u143_queue(unsigned kind,uintptr_t q,uintptr_t node,uintptr_t segments,
 unsigned frames,unsigned bytes,unsigned rf,unsigned rb,unsigned retained,unsigned reason);
void u143_bind(uintptr_t pacer,uintptr_t queue,uintptr_t segments,unsigned active);
void u143_pacer(uintptr_t pacer,unsigned packets,unsigned bytes,unsigned budget,unsigned window);
void u143_segment(unsigned kind,uintptr_t pacer,uintptr_t segment);
unsigned u143_begin(unsigned kind);
void u143_end(unsigned token);
void u143_poll(void);
void u143_retire(uintptr_t segments);
unsigned u143_now(void);
void u143_loop(unsigned dt);
void u143_audio_enter(void);
#if !defined(__BYLE__) && !defined(U143_HOST) && !defined(U143_IMPLEMENTATION)
#define u143_count(...) ((void)0)
#define u143_queue(...) ((void)0)
#define u143_bind(...) ((void)0)
#define u143_pacer(...) ((void)0)
#define u143_segment(...) ((void)0)
#define u143_retire(...) ((void)0)
#define u143_begin(...) 0U
#define u143_end(...) ((void)0)
#endif
#endif
