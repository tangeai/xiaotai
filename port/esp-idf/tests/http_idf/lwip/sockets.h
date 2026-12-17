// SPDX-License-Identifier: MIT
/* Host stand-in: the one socket call port/esp-idf/http.c makes (the idle peek). */
#pragma once
#include <stddef.h>
#include <sys/socket.h>
int lwip_recv(int fd, void *data, size_t size, int flags);
