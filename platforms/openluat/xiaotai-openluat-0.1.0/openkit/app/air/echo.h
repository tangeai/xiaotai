#ifndef XIAOTAI_AIR_ECHO_H
#define XIAOTAI_AIR_ECHO_H
#include <stdint.h>
/* Serialized by the application's single audio lease. No work in the DMA IRQ. */
int air_echo_reset(void);
int air_echo_reset_g711(void);
int air_echo_reset_ai(void);
int air_echo_ai(void);
/* Borrow the current aligned block only during the same capture call. */
const int16_t *air_echo_reference(void);
void air_echo_probe(const int16_t *mic);
int air_echo_match(const int16_t *out,unsigned raw_level,unsigned level,unsigned far);
int air_echo_g711(void);
void air_echo_close(void);
void air_echo_apply(int16_t *mic,const int16_t *render);
uint32_t air_echo_delay(void);
uint32_t air_echo_bytes(void);
uint32_t air_echo_faults(void);
int air_echo_paired(void);
#endif
