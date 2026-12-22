// SWIM (STM8 Single Wire Interface Module) host driver for ESP32-family chips.
//
// Protocol behaviour follows rumpeltux/esp-stlink (C) 2017 Hagen Fritsch and its
// ESP32-S3 port; this file is GPLv3+ accordingly.
//
// Low-speed SWIM only (bit = 22 SWIM clocks @ 8 MHz = 2.75 us).
// The line is driven open-drain: an external pull-up (680R..1k to the STM8's VDD)
// is REQUIRED.
#pragma once

#include <cstddef>
#include <cstdint>

namespace esphome {
namespace stm8_dimmer {

enum SwimStatus : int {
  SWIM_OK = 0,
  SWIM_ERR_TIMEOUT = -1,     // no edge from target when one was expected
  SWIM_ERR_BAD_HEADER = -2,  // target frame did not start with '1'
  SWIM_ERR_PARITY = -3,      // target frame parity mismatch
  SWIM_ERR_NACK = -4,        // target NACKed a command
  SWIM_ERR_NO_SYNC = -5,     // no sync pulse after entry / line reset
  SWIM_ERR_BAD_SYNC = -6,    // sync pulse length implausible
  SWIM_ERR_ARG = -7,
  SWIM_ERR_TOO_MANY_NACKS = -8,
  SWIM_ERR_STUCK_LOW = -9,   // line did not rise after the host released it
};

class Swim {
 public:
  // gpio must be < 32. short_pulse_ns: width of the short (2-clock) part of a bit;
  // nudge it (250..400) if the target NACKs/parity-errors.
  void init(uint8_t gpio, uint32_t short_pulse_ns = 330);

  // Full SWIM entry sequence (~6 ms, does NOT reset the target).
  // Returns measured sync pulse length in ns (nominal 16000) or <0.
  int entry();
  // Communication reset (line held low > 128 SWIM clocks). Use to recover an
  // already-active SWIM link. Returns sync length in ns or <0.
  int line_reset();

  // Read/Write On The Fly: CPU keeps running. len 1..255.
  int read(uint32_t addr, uint8_t *dst, size_t len);
  int write(uint32_t addr, const uint8_t *src, size_t len);

  static const char *status_str(int status);

  // Diagnostics from the last entry()/line_reset(): how long the line took to
  // rise after release, and the length of the last low pulse seen (0 = none).
  int last_rise_ns() const { return this->last_rise_ns_; }
  int last_pulse_ns() const { return this->last_pulse_ns_; }
  // Where the last read()/write() stopped: 0 = command frame, 1..n = argument
  // byte n (count, address, data), 100+n = reading data byte n.
  int fail_stage() const { return this->fail_stage_; }
  bool fast_input() const { return this->fast_in_; }

 protected:
  int send_command_(uint8_t cmd, const uint8_t *data, size_t len);
  int write_frame_(uint32_t &next, uint32_t value, int nbits);
  int read_ack_(uint32_t &edge);
  int read_byte_(uint32_t &edge, uint32_t first_edge_timeout);
  void write_bit_(uint32_t next, bool prev_bit, bool bit);
  int wait_sync_(uint32_t edge_timeout);

  uint32_t mask_{0};   // GPIO bit, for writes
  uint32_t rmask_{0};  // bit to test on reads (dedicated-GPIO channel if fast_in_)
  bool fast_in_{false};
  int last_rise_ns_{0};
  int last_pulse_ns_{0};
  int fail_stage_{0};
  uint32_t cpu_mhz_{160};
  uint32_t clk_{20};         // cycles per SWIM clock (125 ns)
  uint32_t short_{53};       // cycles, short pulse
  uint32_t total_{440};      // cycles, full bit (22 clocks)
  uint32_t sample_{180};     // cycles from falling edge to sample point (9 clocks)
  uint32_t byte_gap_{400};   // cycles between host frames
  uint32_t bit_timeout_{0};  // cycles to wait for an edge inside a frame
  uint32_t resp_timeout_{0}; // cycles to wait for target's first response bit
};

}  // namespace stm8_dimmer
}  // namespace esphome
