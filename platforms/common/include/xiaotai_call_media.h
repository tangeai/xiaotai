#ifndef XIAOTAI_CALL_MEDIA_H
#define XIAOTAI_CALL_MEDIA_H

#include <stdbool.h>
#include <stdint.h>

/* A successful local subscription authorizes one stream on one connection. */
static inline bool xiaotai_call_media_receive(uint32_t generation,
                                             uint32_t subscription_generation,
                                             uint8_t expected_stream,
                                             uint8_t received_stream)
{
    return generation != 0 && generation == subscription_generation &&
           expected_stream == received_stream;
}

#endif
