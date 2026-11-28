/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

PBL_DEVICE_STATE_DEFINE(bus);
PBL_DEVICE_STATE_DEFINE(intc);
static const struct pbl_i2c_bus bus = {.dev = PBL_DEVICE_INIT(bus, "i2c", nullptr, nullptr)};
static const struct pbl_intc intc = {.dev = PBL_DEVICE_INIT(intc, "intc", nullptr, nullptr)};

PBL_CST328_DEFINE(test_panel, &bus, 0x1a, PBL_IRQ_SPEC(&intc, 12, 2), PBL_GPIO(nullptr, 12, 0),
                  PBL_GPIO(nullptr, 45, PBL_GPIO_ACTIVE_LOW), 240, 320);
