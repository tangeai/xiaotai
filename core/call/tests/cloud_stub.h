// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/cloud_service.h"
#include <stdatomic.h>
extern atomic_uint starts, connects, drains, joins, leaves, mics;
extern atomic_uint_fast64_t generation;
extern atomic_bool reject_connect, released;
extern atomic_int expected_mode;
extern xiaotai_cloud_service_session *const fixture_session;
