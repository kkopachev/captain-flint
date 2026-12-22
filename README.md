# stm8_dimmer: ESPHome control of the STM8S003 CC LED driver over SWIM

Controls the **stock** firmware (project "EN1427", see `../stm8s003_annotated.asm`)
without reflashing it. The ESP32 attaches to the STM8's SWIM debug pin and
reads/writes RAM while the STM8 keeps running ("read/write on the fly").

| Variable | Address | Meaning |
|---|---|---|
| target level | `$2C` (16-bit BE) | 0 = off, 110..2500 = brightness. Written by the light entity. |
| current level | `$30` (16-bit BE) | firmware's faded value moving toward target |
| DIP value | `$38` | current preset 0..11, 15 = calibration mode |

The push button keeps working; changes made with it show up in Home Assistant
on the next poll (`update_interval`, default 500 ms).

**Status (2026-12-16):** working on the bench. A classic ESP32 (WROOM-32) on
USB, through a BSS138 shifter, with the STM8 powered from USB 5 V via JP4 (no
48 V). Attach, the firmware check, polling, the push button showing up and
on/off/dim from Home Assistant are all verified. Not yet tested: a real LED on
48 V, running the ESP32 from the 48 V buck, and the XIAO ESP32-C6.

| Config | Use |
|---|---|
| `stm8-dimmer-esp32-test.yaml` | bench: classic ESP32 devkit, SWIM on GPIO4 |
| `stm8-dimmer-xiao-c6.yaml` | final: Seeed XIAO ESP32-C6, SWIM on D10 (GPIO18), networked over **Thread** (no Wi-Fi) |

## Hardware (FLOS EN1427 board)

The JP4 header on the dimmer PCB is, from the edge: `RST`, `0V`, `PR`, `5V`.
`PR` is the STM8's SWIM pin (PD1). The STM8 runs at **5 V**.

### Power: do not run the ESP32 from the board's 5 V

The board's only inductor (47 µH, marked `470`) belongs to the LED
constant-current buck (U4, D5, `R16` = 0.16 Ω sense resistor). The 5 V logic
rail is made *linearly* from 48 V (U1 marked `L250` plus the tabbed part near
R4) and is sized for the STM8 alone. TZ1 (`AE`) is an SMAJ5.0A, a 5 V TVS
clamp on that rail. An ESP32 draws about 100 mA on average and ~350 mA in
Wi-Fi TX bursts. Dropping 43 V at that current means about 4 W of heat in a
sealed housing, and the sagging rail would brown out the STM8 and the lamp
with it.

Instead, feed the ESP32 from its own **buck module rated for 60 V input**,
taken from the 48 V input terminals. It should output 3.3 V, or 5 V into the
ESP32 board's own LDO, at 500 mA or more. Mini-360-type modules (max ~23 V in)
are not suitable. Put 100–470 µF of bulk capacitance near the ESP32.

Optional check: with the lamp at full brightness, load the board's 5V pin with
100 Ω (50 mA) for a few seconds. If the voltage sags or the regulator heats up
quickly, that confirms the budget is only enough for the STM8.

### Signals

```
 48 V in ──► 60 V buck ──► 3.3 V ──► ESP32 3V3
                 │                     │
 JP4 0V ─────────┴──── common GND ─────┘

 JP4 5V ──► HV ref ┐                 ┌ LV ref ◄── ESP32 3.3 V
 JP4 PR ──► HV ────┤ BSS138 shifter  ├─ LV ──► ESP32 GPIO (XIAO D10)
  1 kΩ PR→5V ──────┘                 └─ 2.2–4.7 kΩ LV→3.3 V
 JP4 RST: not connected (the component never resets the STM8)
```

| Dimmer JP4 | Connect to |
|---|---|
| `PR` (SWIM) | level shifter HV side; LV side to the ESP32 GPIO (0..31) |
| `0V` | ESP32 GND and the buck module's output ground (common ground) |
| `5V` | level shifter HV reference only (draws microamps) |
| `RST` | not connected |

* **A level shifter is required.** The STM8 at 5 V needs VIH ≈ 0.7 × VDD =
  3.5 V, and ESP32 pins are not 5 V tolerant. A BSS138 bidirectional shifter
  works for SWIM's open-drain signalling at low speed.
* **The pull-up on the STM8 side is mandatory:** 680 Ω to 1 kΩ from `PR` to
  `5V`. Typical BSS138 modules only have 10 kΩ, which rises too slowly for
  SWIM, so add the 1 kΩ in parallel. On the ESP32 side, use 2.2–4.7 kΩ to 3.3 V.
* The ESP32 drives the line open-drain only, so it never pushes against the
  STM8.
* **Pick an output-capable GPIO in 0..31.** On a classic ESP32, GPIO34–39 are
  input-only and cannot drive SWIM. Avoid strapping pins (ESP32: 0, 2, 5, 12,
  15; ESP32-C6: 8, 9, 15) and the USB pins (C6: 12, 13). On the XIAO
  ESP32-C6, D10 = GPIO18.
* The shifter adds a little edge delay. If reads fail, see *Timing tuning*.
* The 2-pin `DIM` terminal is probably a wired remote push-button input.
  If SWIM fails, an optocoupler on it could be a fallback for on/off and ramp
  control, but it gives no state readback.

## Behaviour and safety

* **Attach without reset:** it first tries a SWIM line reset, then falls back
  to the full SWIM entry sequence. Neither one resets the STM8.
* **Firmware check:** on attach it reads the reset vector at 0x8000
  (`82 00 93 79`). If that doesn't match, all writes are refused.
* **ESP reboot leaves the lamp alone:** the light ignores ESPHome's
  restore/initial state until it has read the real state from the STM8.
* **No writes in calibration mode:** writes are refused while the DIP
  switches are at 15.
* **Errors:** a read or write error only logs a warning. After 3 in a row it
  re-attaches. Values outside the plausible range are never acted on.
* **Not saved in the STM8:** a level written over SWIM does not trigger the
  firmware's EEPROM save. After a power cycle the STM8 returns to the last
  level set with the button.
* **Interrupts masked during transfers:** each transfer runs with interrupts
  masked for about 0.1 to 0.5 ms. The entry sequence takes about 6 ms but only
  runs when (re)attaching.

## Bring-up

Do it in three stages, so 48 V is never on the bench until SWIM works:

1. **USB only.** The ESP32 runs from USB, and its 5V pin also feeds JP4 `5V`,
   which powers the STM8 (the LED stays dark). This is enough to test all of
   SWIM and Home Assistant.
2. **Dimmer on 48 V, ESP32 on USB.** Remove the ESP32-5V-to-JP4 link first:
   never connect USB 5 V and the dimmer's own 5 V together. JP4 `5V` then only
   feeds the shifter's HV reference. Check real brightness, especially the low
   end where the firmware switches to PWM.
3. **Final power.** Unplug USB and feed the ESP32 from the 48 V buck. Watch
   for brownouts and SWIM errors over a day.

Flash with `esphome run <config>.yaml` (edit `secrets.yaml` first). The
first serial upload needs the port free: close any other log session on it.

**ESPHome Device Builder (Home Assistant):** create a device, paste in
`stm8-dimmer-xiao-c6.yaml` (it pulls the component from this repo), and add
`thread_tlv` to the Builder's secrets. Then use Install > Wirelessly; the
Logs button gives the wireless log. The first install must be over USB (or
from a machine that can reach the device).

### Thread (XIAO C6 config)

The XIAO config uses `openthread:` instead of `wifi:`. It is still the
ESPHome API, carried over Thread, not Matter: the device works with Home
Assistant only. Requirements and notes:

- A Thread border router that Home Assistant uses (OpenThread Border Router
  add-on with a ZBT-1/ZBT-2/SkyConnect, or an Apple/Google hub shared to HA).
- `thread_tlv` in `secrets.yaml`: the network's active dataset as a hex
  string, from HA > Settings > Devices & services > Thread > your network >
  (i) > dataset TLVs. A wrong dataset means the device never joins, and
  only a USB reflash recovers it.
- `device_type: FTD`: it's mains powered, so it can also route for other
  Thread devices.
- OTA works over Thread but is slower than Wi-Fi. Any OTA can also switch the
  device back to a Wi-Fi build (`wifi:` in place of `openthread:`), with the
  same risk: if the new firmware can't join its network, recover over USB.

### Reading the log

Healthy:

```
[I][stm8_dimmer]: SWIM attached, sync pulse 16029 ns
[C][stm8_dimmer]:   Connected: YES, firmware recognized: YES
[D][stm8_dimmer]: STM8 state: target=2500 current=1094 dip=3
```

`STM8 state` is logged whenever the target level, the faded current level
or the DIP value changes.

Attach failures, `SWIM attach failed: <reason> (rise N ns, pulse N ns)`:

| Reason | Meaning |
|---|---|
| `no sync pulse` | the STM8 never answered: check JP4 `5V` power and the `PR` wire |
| `bad sync pulse` | something answered, but `pulse` is not ~16000 ns |
| `line stuck low` | the line never rose: shifter reference (LV/HV) or pull-up missing |

`rise` is how long the line takes to rise after the ESP32 releases it. On the
bench it measured ~105 ns with the extra 1 kΩ on the HV side. Several µs
means the pull-up is too weak.

Read failures, `... reading flash failed at stage N: <reason>`: stage 0 is
the command frame, 1..4 are the length and address bytes, 100+n is data byte
n. Failing at stage 0 points at host bit timing. Failing at 100 (command
accepted, no data) is what happened without SWIM_DM; see `swim_csr` below.

**Occasional glitches.** After the timing fixes below, about one transfer a
minute still fails on the bench. It is strikingly regular (every ~55 s), with
nobody touching the lamp or Home Assistant, and it happens while sending the
address bytes (stage 2 or 3, the STM8's ACK never arrives). The cause is not
known; something periodic on one side is the obvious suspect. Each transfer
retries once after a SWIM line reset, which resyncs both sides without
touching the STM8's CPU, so a glitch is only a debug line:

```
[D][stm8_dimmer]: Read 0x002C glitch at stage 3 (timeout), recovered after line reset
```

Only if the retry fails too does it log a warning and count toward the
re-attach after 3 errors.

### Lessons from the first bench run

* **Wait for the line to rise.** Through the shifter, the line needs ~100 ns
  to come back up after the ESP32 releases it. The code now waits for the
  rise before it looks for the target's sync pulse or ACK bit. Before this
  fix, it measured its own rising edge and reported `bad sync pulse`.
* **Listen as soon as the line is released.** The STM8 decides on each bit
  early and may start its ACK, or the next byte's header (both ~250 ns
  pulses), before the host's bit period is over. The first version waited out
  the full 2.75 µs, as esp-stlink does, and sometimes missed them. That gave
  `bad header` and timeouts several times a minute. Now it listens straight
  after releasing the line.
* **`swim_csr` defaults to 0x20 (SWIM_DM).** Without it, the STM8 ACKed the
  read command and all its bytes, then never sent the data. 0x20 does not
  stall the CPU. 0xA0 (what stm8flash writes) also sets SAFE_MASK, which
  masks the STM8's watchdog and other internal resets while attached. A hung
  lamp would then stay hung, so 0xA0 is not the default.
* **ESP32-C6: read the pin through dedicated GPIO.** Through the normal GPIO
  register one poll takes ~290 ns on the C6 (the log showed `rise 293 ns`
  every time), which can miss the target's ~250 ns `1` bits: attach worked
  but every flash read timed out at stage 100/101. On chips with dedicated
  GPIO the component now reads the pin with a single CPU instruction; the
  config dump shows `Pin reads: dedicated GPIO (fast)`. The classic ESP32
  has no dedicated GPIO and keeps the register read, which is fast enough at
  240 MHz.

### Timing tuning (only if needed)

Low-speed SWIM bit: 2.75 µs. A "1" is a ~250 ns low pulse, a "0" is ~2.5 µs
low. The default `short_pulse: 330ns` worked first time on the bench. If a
different board or shifter gives NACKs, parity errors or stage-0 failures,
put a logic analyzer on SWIM and adjust `short_pulse` (range 200 to 600 ns).

## License

`swim.cpp`/`swim.h` follow the protocol handling of
[rumpeltux/esp-stlink](https://github.com/rumpeltux/esp-stlink) (GPLv3+), so
this component is GPLv3+.
