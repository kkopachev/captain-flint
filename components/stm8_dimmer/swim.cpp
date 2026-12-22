// SWIM host driver - see swim.h. GPLv3+ (protocol handling derived from
// rumpeltux/esp-stlink, (C) 2017 Hagen Fritsch).
#ifdef USE_ESP32

#include "swim.h"

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "soc/gpio_reg.h"
#include "soc/soc_caps.h"
#if SOC_DEDICATED_GPIO_SUPPORTED
// Chips with "dedicated GPIO" (C3, C6, H2, S2, S3) can read a pin with one
// CPU instruction. Through the normal GPIO register a poll takes ~290 ns on
// the C6, long enough to miss the target's ~250 ns '1' bits.
#include "driver/dedic_gpio.h"
#include "hal/dedic_gpio_cpu_ll.h"
#endif

namespace esphome {
namespace stm8_dimmer {

// All bit-level code runs from IRAM with interrupts masked: a flash-cache miss
// or an ISR in the middle of a 2.75 us bit would corrupt the frame.
static portMUX_TYPE swim_mux = portMUX_INITIALIZER_UNLOCKED;

#define SWIM_INLINE static inline __attribute__((always_inline))

SWIM_INLINE uint32_t now() { return (uint32_t) esp_cpu_get_cycle_count(); }
SWIM_INLINE void wait_until(uint32_t t) {
  while ((int32_t) (now() - t) < 0) {
  }
}
// Open-drain: writing 1 releases the line (pull-up makes it high).
SWIM_INLINE void line_low(uint32_t mask) { REG_WRITE(GPIO_OUT_W1TC_REG, mask); }
SWIM_INLINE void line_release(uint32_t mask) { REG_WRITE(GPIO_OUT_W1TS_REG, mask); }
// Read masks are separate from the write mask: with dedicated GPIO the read
// mask selects the dedicated input channel, not the GPIO number.
static bool s_fast_in = false;
SWIM_INLINE bool line_read(uint32_t mask) {
#if SOC_DEDICATED_GPIO_SUPPORTED
  if (s_fast_in)
    return (dedic_gpio_cpu_ll_read_in() & mask) != 0;
#endif
  return (REG_READ(GPIO_IN_REG) & mask) != 0;
}
// Wait until the line reaches `level`. Returns false on timeout.
SWIM_INLINE bool wait_level(uint32_t mask, bool level, uint32_t timeout) {
  const uint32_t start = now();
  while (line_read(mask) != level) {
    if (now() - start > timeout)
      return false;
  }
  return true;
}

void Swim::init(uint8_t gpio, uint32_t short_pulse_ns) {
  this->mask_ = 1u << gpio;
  gpio_config_t io = {};
  io.pin_bit_mask = 1ULL << gpio;
  io.mode = GPIO_MODE_INPUT_OUTPUT_OD;
  io.pull_up_en = GPIO_PULLUP_ENABLE;  // helps, but an external pull-up is still required
  io.pull_down_en = GPIO_PULLDOWN_DISABLE;
  io.intr_type = GPIO_INTR_DISABLE;
  gpio_config(&io);
  gpio_set_drive_capability((gpio_num_t) gpio, GPIO_DRIVE_CAP_3);
  gpio_set_level((gpio_num_t) gpio, 1);

  this->rmask_ = this->mask_;
#if SOC_DEDICATED_GPIO_SUPPORTED
  // Input-only bundle: output keeps using the open-drain GPIO set up above.
  static int gpios[1];
  gpios[0] = gpio;
  dedic_gpio_bundle_config_t cfg = {};
  cfg.gpio_array = gpios;
  cfg.array_size = 1;
  cfg.flags.in_en = 1;
  dedic_gpio_bundle_handle_t bundle = nullptr;
  uint32_t offset = 0;
  if (dedic_gpio_new_bundle(&cfg, &bundle) == ESP_OK && dedic_gpio_get_in_offset(bundle, &offset) == ESP_OK) {
    s_fast_in = true;
    this->rmask_ = 1u << offset;
  }
#endif
  this->fast_in_ = s_fast_in;

  this->cpu_mhz_ = esp_rom_get_cpu_ticks_per_us();
  this->clk_ = this->cpu_mhz_ / 8;  // SWIM clock = HSI/2 = 8 MHz
  this->total_ = 22 * this->clk_;
  this->short_ = short_pulse_ns * this->cpu_mhz_ / 1000;
  this->sample_ = 9 * this->clk_;
  this->byte_gap_ = 25 * this->cpu_mhz_ / 10;  // 2.5 us
  this->bit_timeout_ = 3 * this->total_;
  this->resp_timeout_ = 500 * this->cpu_mhz_;  // 500 us: SWIM may wait for the bus
}

// Host -> target bit starting at `next`. '1' = short low, '0' = long low.
// If the previous bit was '0' the line is still low and must be released
// `short_` before this bit starts.
void IRAM_ATTR Swim::write_bit_(uint32_t next, bool prev_bit, bool bit) {
  if (!prev_bit) {
    wait_until(next - this->short_);
    line_release(this->mask_);
  }
  wait_until(next);
  line_low(this->mask_);
  if (bit) {
    wait_until(next + this->short_);
    line_release(this->mask_);
  }
}

// Target acknowledge bit after a host frame: 1 = ACK, 0 = NACK, <0 error.
int IRAM_ATTR Swim::read_ack_(uint32_t &edge) {
  // The host just released the line; let it rise first so the tail of our
  // own last bit is not mistaken for the target's ACK edge.
  if (!wait_level(this->rmask_, true, this->bit_timeout_))
    return SWIM_ERR_STUCK_LOW;
  if (!wait_level(this->rmask_, false, this->resp_timeout_))
    return SWIM_ERR_TIMEOUT;
  edge = now();
  wait_until(edge + this->sample_);
  const bool bit = line_read(this->rmask_);
  if (!wait_level(this->rmask_, true, this->bit_timeout_))
    return SWIM_ERR_TIMEOUT;
  return bit ? 1 : 0;
}

// Send `nbits` of `value` MSB first (top bit is the '0' start bit), then even
// parity, release the line and return the target's ACK (1) / NACK (0) / error.
int IRAM_ATTR Swim::write_frame_(uint32_t &next, uint32_t value, int nbits) {
  bool prev = true;  // idle line is high
  uint32_t parity = 0;
  for (int i = nbits - 1; i >= 0; i--) {
    const bool b = (value >> i) & 1;
    this->write_bit_(next, prev, b);
    parity ^= b;
    prev = b;
    next += this->total_;
  }
  this->write_bit_(next, prev, parity & 1);
  if (!(parity & 1)) {
    wait_until(next + this->total_ - this->short_);
    line_release(this->mask_);
  }
  // Listen right away, not at the end of our parity bit: the target samples
  // that bit early and may start its ACK (a ~250 ns pulse) well before the
  // bit period is over. Waiting the full period could miss it entirely.
  uint32_t edge;
  return this->read_ack_(edge);
}

int IRAM_ATTR Swim::send_command_(uint8_t cmd, const uint8_t *data, size_t len) {
  uint32_t next = now() + this->byte_gap_;
  this->fail_stage_ = 0;
  int ack = this->write_frame_(next, cmd & 0x07, 4);  // '0' + 3-bit command
  if (ack < 0)
    return ack;
  if (ack == 0)
    return SWIM_ERR_NACK;
  for (size_t i = 0; i < len; i++) {
    int tries = 0;
    this->fail_stage_ = 1 + (int) i;
    do {
      next = now() + this->byte_gap_;
      ack = this->write_frame_(next, data[i], 9);  // '0' + 8 data bits
      if (ack < 0)
        return ack;
    } while (ack == 0 && ++tries < 8);  // NACK = target busy, resend
    if (ack == 0)
      return SWIM_ERR_TOO_MANY_NACKS;
  }
  return SWIM_OK;
}

// Target -> host byte: '1' header, 8 data bits, parity; host answers ACK/NACK.
// Every bit is located by its own falling edge (wait high, then wait low), so
// timing errors do not accumulate across consecutive '0' bits.
int IRAM_ATTR Swim::read_byte_(uint32_t &edge, uint32_t first_edge_timeout) {
  if (!wait_level(this->rmask_, true, this->bit_timeout_) ||
      !wait_level(this->rmask_, false, first_edge_timeout))
    return SWIM_ERR_TIMEOUT;
  edge = now();
  wait_until(edge + this->sample_);
  if (!line_read(this->rmask_))
    return SWIM_ERR_BAD_HEADER;

  uint32_t bits = 0;
  for (int i = 0; i < 9; i++) {
    if (!wait_level(this->rmask_, true, this->bit_timeout_) ||
        !wait_level(this->rmask_, false, this->bit_timeout_))
      return SWIM_ERR_TIMEOUT;
    edge = now();
    wait_until(edge + this->sample_);
    bits = (bits << 1) | (line_read(this->rmask_) ? 1 : 0);
  }
  const uint32_t data = bits >> 1;
  const bool ok = (uint32_t) __builtin_parity(data) == (bits & 1);

  // Host ACK bit, one bit period after the parity bit's falling edge.
  const uint32_t next = edge + this->total_;
  wait_level(this->rmask_, true, this->bit_timeout_);
  this->write_bit_(next, true, ok);
  if (!ok) {
    wait_until(next + this->total_ - this->short_);
    line_release(this->mask_);
  }
  // Return as soon as the line is ours no more: the target may start the next
  // byte's header (a ~250 ns pulse) before our ACK bit period ends. Waiting it
  // out could miss that header and lock onto the first data bit instead
  // ("bad header", or a timeout one bit later).
  return ok ? (int) data : SWIM_ERR_PARITY;
}

int IRAM_ATTR Swim::wait_sync_(uint32_t edge_timeout) {
  this->last_rise_ns_ = 0;
  this->last_pulse_ns_ = 0;
  // The host just released the line. Wait for it to actually rise first:
  // through a level shifter the rise takes a while, and treating that
  // leftover low as the sync pulse would measure the rise time instead.
  const uint32_t released = now();
  if (!wait_level(this->rmask_, true, 50 * this->cpu_mhz_))
    return SWIM_ERR_STUCK_LOW;
  this->last_rise_ns_ = (int) ((now() - released) * 1000 / this->cpu_mhz_);
  if (!wait_level(this->rmask_, false, edge_timeout))
    return SWIM_ERR_NO_SYNC;
  const uint32_t start = now();
  const bool rose = wait_level(this->rmask_, true, 100 * this->cpu_mhz_);
  const int ns = (int) ((now() - start) * 1000 / this->cpu_mhz_);
  this->last_pulse_ns_ = ns;
  // Nominal 128 SWIM clocks = 16 us.
  if (!rose || ns < 5000 || ns > 40000)
    return SWIM_ERR_BAD_SYNC;
  wait_until(now() + this->cpu_mhz_);  // >= 300 ns before first command
  return ns;
}

int IRAM_ATTR Swim::entry() {
  portENTER_CRITICAL(&swim_mux);
  line_low(this->mask_);
  esp_rom_delay_us(16);
  // 4 pulses @ 1 kHz, then 4 pulses @ 2 kHz.
  for (int i = 0; i < 16; i++) {
    if (i & 1)
      line_low(this->mask_);
    else
      line_release(this->mask_);
    esp_rom_delay_us(i < 8 ? 500 : 250);
  }
  line_release(this->mask_);
  const int r = this->wait_sync_(2000 * this->cpu_mhz_);  // 2 ms
  portEXIT_CRITICAL(&swim_mux);
  return r;
}

int IRAM_ATTR Swim::line_reset() {
  portENTER_CRITICAL(&swim_mux);
  line_low(this->mask_);
  esp_rom_delay_us(20);  // > 128 SWIM clocks
  line_release(this->mask_);
  const int r = this->wait_sync_(100 * this->cpu_mhz_);
  portEXIT_CRITICAL(&swim_mux);
  return r;
}

int IRAM_ATTR Swim::read(uint32_t addr, uint8_t *dst, size_t len) {
  if (len == 0 || len > 255)
    return SWIM_ERR_ARG;
  const uint8_t spec[4] = {(uint8_t) len, (uint8_t) (addr >> 16), (uint8_t) (addr >> 8), (uint8_t) addr};
  portENTER_CRITICAL(&swim_mux);
  int r = this->send_command_(1, spec, 4);  // ROTF
  for (size_t i = 0; r == SWIM_OK && i < len; i++) {
    uint32_t edge;
    this->fail_stage_ = 100 + (int) i;
    const int b = this->read_byte_(edge, this->resp_timeout_);
    if (b < 0)
      r = b;
    else
      dst[i] = (uint8_t) b;
  }
  portEXIT_CRITICAL(&swim_mux);
  return r;
}

int IRAM_ATTR Swim::write(uint32_t addr, const uint8_t *src, size_t len) {
  if (len == 0 || len > 32)
    return SWIM_ERR_ARG;
  uint8_t buf[4 + 32];
  buf[0] = (uint8_t) len;
  buf[1] = (uint8_t) (addr >> 16);
  buf[2] = (uint8_t) (addr >> 8);
  buf[3] = (uint8_t) addr;
  for (size_t i = 0; i < len; i++)
    buf[4 + i] = src[i];
  portENTER_CRITICAL(&swim_mux);
  const int r = this->send_command_(2, buf, 4 + len);  // WOTF
  portEXIT_CRITICAL(&swim_mux);
  return r;
}

const char *Swim::status_str(int status) {
  switch (status) {
    case SWIM_OK:
      return "ok";
    case SWIM_ERR_TIMEOUT:
      return "timeout";
    case SWIM_ERR_BAD_HEADER:
      return "bad header";
    case SWIM_ERR_PARITY:
      return "parity error";
    case SWIM_ERR_NACK:
      return "NACK";
    case SWIM_ERR_NO_SYNC:
      return "no sync pulse";
    case SWIM_ERR_BAD_SYNC:
      return "bad sync pulse";
    case SWIM_ERR_ARG:
      return "bad argument";
    case SWIM_ERR_TOO_MANY_NACKS:
      return "too many NACKs";
    case SWIM_ERR_STUCK_LOW:
      return "line stuck low";
    default:
      return "unknown";
  }
}

}  // namespace stm8_dimmer
}  // namespace esphome

#endif  // USE_ESP32
