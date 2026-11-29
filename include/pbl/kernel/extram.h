/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stddef.h>

/**
 * @defgroup kernel_extram External RAM
 * @ingroup kernel
 * @brief RAM outside the SoC, such as PSRAM behind the data cache: large, and slower than the
 * SoC's own, for data that is not on a hot path.
 * @{
 */

/**
 * @brief Where the external RAM is mapped.
 *
 * @param size Set to its size in bytes, 0 if there is none or it did not come up.
 * @return Its first byte, or NULL if there is none.
 */
void *pbl_extram_get(size_t *size);

/** @} */
