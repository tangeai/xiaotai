// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/ota_writer.h"
#include <stdbool.h>

/* One best-effort note per verified transaction, independent of stage. */
bool ota_writer_claim_note(xiaotai_ota_txn_t *txn);
