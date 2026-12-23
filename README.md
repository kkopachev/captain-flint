# captain-flint

An ESPHome component (`stm8_dimmer`) that puts a FLOS **EN1427** 48 V
constant-current LED dimmer into Home Assistant.

The dimmer's STM8S003 keeps running its **stock firmware**: nothing is
reflashed. An ESP32 connects to the STM8's SWIM debug pin and reads and writes
the firmware's RAM variables while the CPU keeps running.

![System overview](docs/overview.svg)

| Variable | Address | Meaning |
|---|---|---|
| target level | `$2C` (16-bit, big-endian) | 0 = off, 110–2500 = brightness. Written by the light entity. |
| current level | `$30` (16-bit, big-endian) | the firmware's faded value, moving toward the target |
| DIP value | `$38` | DIP-switch preset 0–11; 15 = calibration mode |

The lamp's push button keeps working. Changes made with it show up in Home
Assistant on the next poll (`update_interval`, default 500 ms).

## Status

Installed and working in the lamp since 2026-12-22. A Seeed XIAO ESP32-C6
sits on top of the dimmer board. A BSS138 level shifter and a Pololu D36V6F5
48 V→5 V regulator are mounted underneath. The XIAO talks to Home Assistant
over Thread.

| Config | Use |
|---|---|
| `stm8-dimmer-xiao-c6.yaml` | final build: XIAO ESP32-C6, SWIM on D10 (GPIO18), Thread instead of Wi-Fi; pulls the component from this repo |
| `stm8-dimmer-esp32-test.yaml` | bench build: classic ESP32 dev board, SWIM on GPIO4, Wi-Fi; uses the local `components/` folder |

Still to check: long-term stability (Uptime, Reset reason and the glitch rate
over several days) and how the low end of the brightness range looks.

## Hardware

### Wiring

![Wiring diagram](docs/wiring.svg)

JP4 on the dimmer PCB is the SWIM header. Its pins, from the board edge, are
`RST`, `0V`, `PR`, `5V`. `PR` is the STM8's SWIM pin (PD1). The STM8 runs at
**5 V**.

| From | To | Notes |
|---|---|---|
| 48 V input `+` | Pololu `VIN` | the D36V6F5 is rated for 50 V max; measure your supply |
| 48 V input `−` | Pololu `GND`, common ground | |
| Pololu `VOUT` (5 V) | XIAO `5V` | the XIAO's own regulator makes 3.3 V |
| Pololu `SHDN` | nothing | pulled up internally; never connect it to a GPIO |
| JP4 `0V` | shifter `GND`, XIAO `GND` | two thin wires in one XIAO GND hole are fine |
| JP4 `PR` | shifter `HV1` | add **1 kΩ** from `HV1` to `HV` |
| JP4 `5V` | shifter `HV` | reference only, draws microamps |
| XIAO `3V3` | shifter `LV` | |
| XIAO `D10` (GPIO18) | shifter `LV1` | SWIM |
| JP4 `RST` | nothing | the component never resets the STM8 |

* **The level shifter is required.** At 5 V the STM8 needs about 3.5 V
  (0.7 × VDD) to see a high, and ESP32 pins are not 5 V tolerant. A BSS138
  bidirectional shifter handles SWIM's open-drain signalling at low speed.
* **Add the 1 kΩ pull-up on the 5 V side** (680 Ω to 1 kΩ from `PR` to `5V`).
  Typical BSS138 modules have only 10 kΩ, which rises too slowly for SWIM. On
  the 3.3 V side the module's own pull-up is enough; use 2.2–4.7 kΩ when
  building a shifter from parts.
* The ESP32 only drives the line open-drain, so it never fights the STM8.
* **Choosing a SWIM GPIO:** it must be output-capable and in GPIO0–31. On a
  classic ESP32, GPIO34–39 are input-only. Avoid strapping pins (ESP32: 0, 2,
  5, 12, 15; ESP32-C6: 8, 9, 15) and the C6's USB pins (12, 13).
* The 2-pin `DIM` terminal is probably an input for a wired remote push
  button. If SWIM ever fails, an optocoupler on it could still give on/off
  and ramp control, but no state readback.

### Power: don't run the ESP32 from the board's 5 V

The board's only inductor (47 µH, marked `470`) belongs to the LED
constant-current buck: U4, D5, and `R16`, a 0.16 Ω sense resistor. The 5 V
logic rail is made *linearly* from 48 V by U1 (marked `L250`) and the tabbed
part near R4, and it is sized for the STM8 alone. TZ1 (marked `AE`) is an
SMAJ5.0A, a 5 V TVS clamp on that rail.

An ESP32 averages about 100 mA, with peaks of a few hundred mA when it
transmits. Dropping 43 V at that current means watts of heat in a sealed
housing, and the sagging rail would brown out the STM8, taking the lamp with
it.

So the ESP32 gets its own step-down regulator, fed from the 48 V input
terminals. Choose one rated above your supply voltage that can deliver 5 V
at 500 mA or more into the ESP32 board's 5V pin. Mini-360-style modules
(about 23 V max input) are not suitable.

## Behaviour and safety

* **Attaching does not reset the STM8.** The component first tries a SWIM
  line reset, then falls back to the full SWIM entry sequence. Neither resets
  the CPU.
* **Firmware check:** on attach it reads the reset vector at 0x8000 and
  expects `82 00 93 79`. If that doesn't match, every write is refused.
* **An ESP32 reboot leaves the lamp alone.** The light ignores ESPHome's
  restore and initial state until it has read the real state from the STM8.
* **No writes in calibration mode:** writes are refused while the DIP
  switches are set to 15.
* **Errors:** a failed read or write only logs a warning. After 3 in a row,
  the component re-attaches. Values outside the plausible range are never
  acted on.
* **Levels set from Home Assistant aren't saved by the STM8.** A level
  written over SWIM does not trigger the firmware's EEPROM save. After a power
  cycle, the lamp returns to the last level set with the button.
* **Interrupts are masked during transfers,** for about 0.1–0.5 ms each. The
  entry sequence takes about 6 ms, but only runs when attaching.

## Building and flashing

### ESPHome Device Builder (Home Assistant)

1. Create a new device and paste in `stm8-dimmer-xiao-c6.yaml`. It pulls the
   component from this repo, so nothing else needs copying.
2. Add `thread_tlv` to the Builder's secrets (see below).
3. Do the first install over USB, or from a machine that can reach the
   device. After that, use **Install → Wirelessly**. The **Logs** button shows
   the live log over the network.

### Command line

```bash
esphome run stm8-dimmer-xiao-c6.yaml
```

Create `secrets.yaml` next to the config first. For a serial upload, close
any other program that has the port open.

**Disconnect 48 V before plugging in USB** once the XIAO is wired to the
Pololu. Otherwise the two 5 V sources meet at the XIAO's 5V pin.

### Thread

The XIAO config uses `openthread:` instead of `wifi:`. It's still the
ESPHome native API, carried over Thread rather than Matter, so the device
works with Home Assistant only.

* You need a Thread border router that Home Assistant uses: the OpenThread
  Border Router add-on with a ZBT-1, ZBT-2 or SkyConnect, or an Apple or
  Google hub shared with HA.
* `thread_tlv` is the network's active dataset as a hex string. Find it in
  HA under **Settings → Devices & services → Thread →** your network **→ (i)**.
  With a wrong dataset the device never joins, and only a USB flash recovers
  it.
* `device_type: FTD`: the lamp is mains-powered, so it can also route for
  other Thread devices.
* OTA works over Thread, just more slowly than over Wi-Fi. An OTA update can
  also switch the device back to a Wi-Fi build (`wifi:` in place of
  `openthread:`). The same caveat applies: if the new firmware can't join its
  network, you have to recover over USB.
* The config exposes Thread diagnostics: role, RLOC16, IP address, parent
  RSSI and link quality, and counters for attach attempts, parent changes,
  partition changes and TX retries. Line these up with any dropouts in the HA
  history.

### First bring-up on the bench

Bring the hardware up in three stages, so 48 V stays off until SWIM works:

1. **USB only.** The ESP32 runs from USB, and its 5V pin also feeds JP4
   `5V`, which powers the STM8 (the LED stays dark). That is enough to test
   SWIM and Home Assistant end to end.
2. **Dimmer on 48 V, ESP32 on USB.** Remove the link from the ESP32's 5V to
   JP4 first, so USB 5 V and the dimmer's own 5 V are never connected. JP4
   `5V` then only feeds the shifter's HV reference. Check the real
   brightness, especially at the low end, where the firmware switches to PWM.
3. **Final power.** Unplug USB and power the ESP32 from its 48 V regulator.
   Watch for brownouts and SWIM errors over a day.

## Troubleshooting

### Reading the log

A healthy start looks like this:

```
[C][stm8_dimmer]:   Pin reads: dedicated GPIO (fast)
[I][stm8_dimmer]: SWIM attached, sync pulse 15993 ns
[C][stm8_dimmer]:   Connected: YES, firmware recognized: YES
[D][stm8_dimmer]: STM8 state: target=2500 current=1094 dip=3
```

`STM8 state` is logged whenever the target level, the current level or the
DIP value changes.

**Attach failures** are logged as
`SWIM attach failed: <reason> (rise N ns, pulse N ns)`:

| Reason | Meaning |
|---|---|
| `no sync pulse` | the STM8 never answered: check that it has power (JP4 `5V`) and the `PR` wire |
| `bad sync pulse` | something answered, but `pulse` is not about 16000 ns |
| `line stuck low` | the line never rose: a shifter reference (LV or HV) or the pull-up is missing |

`rise` is how long the line takes to go high after the ESP32 releases it. On
the bench it was about 105 ns with the extra 1 kΩ on the HV side. Several µs
means the pull-up is too weak.

**Read failures** are logged as
`... reading flash failed at stage N: <reason>`. Stage 0 is the command
frame, 1–4 are the length and address bytes, and 100+n is data byte n.
Failures at stage 0 point to host bit timing. Failures at stage 100 (command
accepted, but no data) mean the pin is sampled too slowly, or SWIM_DM is not
set; see the implementation notes below.

### Occasional glitches

About one transfer a minute fails, very regularly (every ~55 s), even with
nobody touching the lamp or Home Assistant. It happens while the address
bytes are being sent: at stage 2 or 3, the STM8's ACK never arrives. The
cause is unknown; something periodic on one side is the obvious suspect.

Each transfer is retried once after a SWIM line reset. That resyncs both
sides without touching the STM8's CPU, so a glitch is just a debug line:

```
[D][stm8_dimmer]: Read 0x002C glitch at stage 3 (timeout), recovered after line reset
```

Only if the retry also fails does it log a warning and count toward the
re-attach after 3 errors.

### Timing tuning (only if needed)

A low-speed SWIM bit lasts 2.75 µs. A `1` is a short low pulse and a `0` is a
long one:

![SWIM bit timing](docs/swim-bits.svg)

The default `short_pulse: 330ns` worked first time. If a different board or
shifter gives NACKs, parity errors or stage-0 failures, put a logic analyzer
on the SWIM line and adjust `short_pulse` (200–600 ns).

## Implementation notes

What it took to get SWIM reliable through a level shifter:

* **Wait for the line to rise.** Through the shifter, the line takes about
  100 ns to go high after the ESP32 releases it. The code waits for that rise
  before looking for the target's sync pulse or ACK bit. Without this, it
  measured its own rising edge and reported `bad sync pulse`.
* **Listen as soon as the line is released.** The STM8 decides on each bit
  early. It may start its ACK, or the next byte's header (both ~250 ns
  pulses), before the host's bit period is over. The first version waited out
  the full 2.75 µs, as esp-stlink does, and sometimes missed them. That
  caused `bad header` errors and timeouts several times a minute.
* **`swim_csr` defaults to 0x20 (SWIM_DM).** Without it, the STM8
  acknowledged the read command and all its bytes, then never sent the data.
  0x20 does not stall the CPU. 0xA0, which stm8flash writes, also sets
  SAFE_MASK. That masks the STM8's watchdog and other internal resets while
  attached, so a hung lamp would stay hung; that's why 0xA0 is not the
  default.
* **ESP32-C6: read the pin through dedicated GPIO.** Reading the normal GPIO
  register takes about 290 ns on the C6 (the log showed `rise 293 ns` every
  time). That can miss the target's ~250 ns `1` bits: attach worked, but
  every flash read timed out at stage 100/101. On chips with dedicated GPIO,
  the component now reads the pin with a single CPU instruction, and the
  config dump shows `Pin reads: dedicated GPIO (fast)`. The classic ESP32 has
  no dedicated GPIO and keeps the register read, which is fast enough at
  240 MHz.

## License

`swim.cpp` and `swim.h` follow the protocol handling of
[rumpeltux/esp-stlink](https://github.com/rumpeltux/esp-stlink) (GPLv3+), so
this component is licensed GPLv3+.
