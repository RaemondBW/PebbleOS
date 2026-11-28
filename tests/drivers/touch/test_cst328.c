/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/intc.h>
#include <pbl/drivers/touch.h>
#include <pbl/input/input.h>

#include <clar.h>
#include <fake_work.h>

extern const struct pbl_touch test_panel;
static pbl_intc_handler_t s_irq;
static void *s_irq_arg;
static uint64_t s_now;
static uint8_t s_report[7];
static unsigned s_acks, s_normal, s_samples;
static struct pbl_touch_sample s_last;

uint64_t pbl_uptime_ms(void) {
  return s_now;
}

int pbl_i2c_transfer(const struct pbl_i2c_dev *dev, struct pbl_i2c_msg *msgs, uint8_t count) {
  cl_assert_equal_i(dev->addr, 0x1a);
  cl_assert_equal_i(msgs[0].flags, PBL_I2C_MSG_WRITE);
  if (count == 2) {
    const uint8_t reg[] = {0xd0, 0};
    cl_assert_equal_i(msgs[0].len, sizeof(reg));
    cl_assert_equal_m(msgs[0].buf, reg, sizeof(reg));
    cl_assert_equal_i(msgs[1].flags, PBL_I2C_MSG_READ);
    cl_assert_equal_i(msgs[1].len, sizeof(s_report));
    memcpy(msgs[1].buf, s_report, sizeof(s_report));
  } else if (msgs[0].len == 2) {
    const uint8_t normal[] = {0xd1, 9};
    cl_assert_equal_m(msgs[0].buf, normal, sizeof(normal));
    s_normal++;
  } else {
    const uint8_t ack[] = {0xd0, 0, 0xab};
    cl_assert_equal_i(msgs[0].len, sizeof(ack));
    cl_assert_equal_m(msgs[0].buf, ack, sizeof(ack));
    s_acks++;
  }
  return 0;
}
int pbl_intc_request(const struct pbl_irq_spec *spec, pbl_intc_handler_t handler, void *arg) {
  s_irq = handler;
  s_irq_arg = arg;
  return 0;
}

int pbl_intc_enable(const struct pbl_irq_spec *spec) {
  return 0;
}
int pbl_intc_disable(const struct pbl_irq_spec *spec) {
  return 0;
}
int pbl_gpio_configure(const struct pbl_gpio *gpio, uint32_t flags) {
  return 0;
}
int pbl_gpio_set_raw(const struct pbl_gpio *gpio, bool high) {
  return 0;
}
int pbl_gpio_set(const struct pbl_gpio *gpio, bool active) {
  return 0;
}
static void prv_input(const struct pbl_input_event *event, void *data) {
  if (event->sync && event->type == PBL_INPUT_EV_ABS) {
    pbl_touch_get_last(&test_panel, &s_last);
    s_samples++;
  }
}
PBL_INPUT_CALLBACK_DEFINE(prv_input, nullptr);
static void prv_fire_next(void) {
  struct pbl_delayed_work *next = fake_work_get_next();
  cl_assert(next != nullptr);
  fake_work_fire(next);
}

void test_cst328__down_drag_lost_and_explicit_release(void) {
  cl_assert_equal_i(pbl_device_init(&test_panel.dev), 0);
  cl_assert_equal_i(s_normal, 1);
  cl_assert_equal_i(pbl_touch_enable(&test_panel), 0);
  prv_fire_next();
  cl_assert_equal_i(s_samples, 0);
  cl_assert_equal_i(s_acks, 1);
  const uint8_t contact[] = {6, 0x0d, 0x12, 0x89, 0, 1, 0xab};
  memcpy(s_report, contact, sizeof(contact));
  s_irq(s_irq_arg);
  prv_fire_next();
  cl_assert(s_last.down);
  cl_assert_equal_i(s_last.x, 216);
  cl_assert_equal_i(s_last.y, 297);
  prv_fire_next();
  cl_assert_equal_i(s_samples, 1);
  s_report[1] = 0xff;
  s_report[2] = 0xff;
  prv_fire_next();
  cl_assert_equal_i(s_last.x, 239);
  cl_assert_equal_i(s_last.y, 319);
  s_report[0] = 0xab;
  s_now = 149;
  prv_fire_next();
  cl_assert(s_last.down);
  s_now++;
  prv_fire_next();
  cl_assert(!s_last.down);
  cl_assert_equal_i(s_last.x, 239);
  cl_assert(fake_work_get_next() == nullptr);
  memcpy(s_report, contact, sizeof(contact));
  s_irq(s_irq_arg);
  prv_fire_next();
  s_report[5] = 0;
  prv_fire_next();
  cl_assert(!s_last.down);
  cl_assert_equal_i(s_last.x, 216);
  cl_assert_equal_i(s_last.y, 297);
  cl_assert_equal_i(s_samples, 5);
  cl_assert_equal_i(pbl_touch_disable(&test_panel), 0);
}
