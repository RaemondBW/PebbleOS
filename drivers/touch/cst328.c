/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/devicetree.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/intc.h>
#include <pbl/drivers/touch.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

struct cst328 {
  struct pbl_touch touch;
  struct pbl_i2c_dev i2c;
  struct pbl_irq_spec irq;
  struct pbl_gpio int_pin;
  struct pbl_gpio reset;
  struct cst328_state *state;
};

struct cst328_state {
  struct pbl_delayed_work work;
  const struct cst328 *dev;
  uint64_t last_contact_ms;
  uint16_t x, y;
  bool down;
};

static void prv_poll(struct pbl_work *work) {
  struct cst328_state *s = PBL_CONTAINER_OF(work, struct cst328_state, work.work);
  const struct cst328 *dev = s->dev;
  const uint8_t reg[] = {0xd0, 0x00};
  const uint8_t ack[] = {0xd0, 0x00, 0xab};
  uint8_t b[7];
  bool down = s->down;
  uint64_t now = pbl_uptime_ms();
  int ret = pbl_i2c_write_read(&dev->i2c, reg, sizeof(reg), b, sizeof(b));
  if (!ret) {
    ret = pbl_i2c_write(&dev->i2c, ack, sizeof(ack));
  }
  if (!ret && b[6] == 0xab && b[0] != 0xab) {
    down = (b[5] & 0x7f) != 0 && (b[0] & 0x0f) == 6;
    if (down) {
      s->last_contact_ms = now;
      s->x = PBL_MIN((b[1] << 4) | (b[3] >> 4), dev->touch.props.size_x - 1);
      s->y = PBL_MIN((b[2] << 4) | (b[3] & 15), dev->touch.props.size_y - 1);
    }
  } else if (down && now - s->last_contact_ms >= 150) {
    down = false;
  }

  if ((down || s->down) && pbl_touch_is_enabled(&dev->touch)) {
    struct pbl_touch_sample last;
    pbl_touch_get_last(&dev->touch, &last);
    if (last.down != down || (down && (last.x != s->x || last.y != s->y))) {
      pbl_touch_report(&dev->touch, down, s->x, s->y);
    }
  }
  s->down = down;
  if (down) {
    pbl_delayed_work_schedule(&pbl_sys_workq, &s->work, PBL_MSEC(10));
  }
}

static void prv_irq(void *arg) {
  struct cst328_state *s = arg;
  pbl_delayed_work_schedule(&pbl_sys_workq, &s->work, PBL_NO_WAIT);
}

static int prv_init(const struct pbl_touch *touch) {
  const struct cst328 *dev = PBL_CONTAINER_OF(touch, struct cst328, touch);
  struct cst328_state *s = dev->state;
  int ret = pbl_device_init(&dev->irq.intc->dev);
  if (ret) {
    return ret;
  }
  ret = pbl_gpio_configure(&dev->int_pin, PBL_GPIO_INPUT);
  if (ret) {
    return ret;
  }
  ret = pbl_gpio_configure(&dev->reset, PBL_GPIO_OUTPUT_ACTIVE);
  if (ret) {
    return ret;
  }
  pbl_sleep_ms(10);
  ret = pbl_gpio_set(&dev->reset, false);
  if (ret) {
    return ret;
  }
  pbl_sleep_ms(100);
  const uint8_t normal[] = {0xd1, 0x09};
  ret = pbl_i2c_write(&dev->i2c, normal, sizeof(normal));
  if (ret) {
    return ret;
  }
  s->dev = dev;
  pbl_delayed_work_init(&s->work, prv_poll);
  return pbl_intc_request(&dev->irq, prv_irq, s);
}

static int prv_enable(const struct pbl_touch *touch) {
  const struct cst328 *dev = PBL_CONTAINER_OF(touch, struct cst328, touch);
  int ret = pbl_intc_enable(&dev->irq);
  if (!ret) {
    prv_irq(dev->state);
  }
  return ret;
}

static int prv_disable(const struct pbl_touch *touch) {
  const struct cst328 *dev = PBL_CONTAINER_OF(touch, struct cst328, touch);
  return pbl_intc_disable(&dev->irq);
}

static const struct pbl_touch_ops s_ops = {
  .init = prv_init,
  .enable = prv_enable,
  .disable = prv_disable,
};

#define PBL_CST328_DEFINE(sym, bus, address, intr, int_gpio, rst_gpio, width, height)          \
  PBL_TOUCH_STATE_DEFINE(sym);                                                                 \
  static struct cst328_state sym##_state_cst328;                                               \
  PBL_DEVICE_INSTANCE(sym, struct cst328, struct pbl_touch, touch) {                           \
    .touch =                                                                                   \
        PBL_TOUCH_INIT(sym, "cst328", &(bus)->dev, &s_ops, .size_x = width, .size_y = height), \
    .i2c = PBL_I2C_DEV(bus, address), .irq = intr, .int_pin = int_gpio, .reset = rst_gpio,     \
    .state = &sym##_state_cst328,                                                              \
  }

#include PBL_DT_INSTANCES(hynitron_cst328)
