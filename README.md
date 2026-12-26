# Open A-Light

ESP32-S3 controller for a 5 V SK6812 RGBW LED strip behind a TV, running [WLED](https://github.com/wled/WLED). The strip is switched by an eFuse, and hardware comparators cut it off on overheating, overvoltage or a collapsed rail, even if the ESP32 has crashed.

> **Status: design review. Not built, never measured.** Every number below comes from datasheets, calculations or simulation. Do not build this for real use yet.

![Top view](docs/images/3d-top.png)

## Specifications

| | |
|---|---|
| Input | 5 V only, 5.5 x 2.1 mm barrel jack, center positive. Intended supply: MEAN WELL GST60A05-P1J (5 V, 6 A) |
| Load | About 202 to 211 SK6812 RGBW LEDs, 60 LED/m |
| Strip current | 3 A software limit in WLED (provisional). Hardware limit 3.92 to 4.89 A |
| Outputs | A: 5 V, DATA, GND. B and C: 5 V, GND (power injection). One 5 A fuse each |
| MCU | ESP32-S3-WROOM-1U-N8R2, external antenna |
| USB-C | Programming and logic supply only, never powers the strip |
| Board | 85 x 68 mm, 4 layers, 1.6 mm, 1 oz on all layers, ENIG |
| Minimums | 0.15 mm track and clearance, 0.45 / 0.2 mm vias |

## Files

| Path | Content |
|---|---|
| [`docs/schematic.pdf`](docs/schematic.pdf) | Schematic, 6 sheets |
| [`docs/images/`](docs/images) | Schematic sheets, copper layers and reference designators as PNG |
| [`hardware/`](hardware) | KiCad 10 project |
| [`fabrication/`](fabrication) | Gerbers, drill files and BOM |
| [`firmware/`](firmware) | WLED 16.0.1 usermod and build settings. Comments and on-screen texts are still in French |

ERC and DRC (KiCad 10.0.9): 0 errors, 0 unconnected, 0 schematic parity issues, 2 warnings for silkscreen clipped at the board edge.

## How it works

1. **Input.** J101, 12 A fuse F101, P-MOSFET Q101 against reverse polarity, TVS D102, then the reservoir C109 and C121.
2. **Logic rail.** Taken before the eFuse, so Wi-Fi and the thermal safety stay on when the strip is off.
3. **Strip switch.** U101 (TPS259470A) limits current and handles short circuits. Q102 and Q103 (in parallel, gates grounded) isolate its OUT pin so that a cable short does not pull it below ground.
4. **Trip latch.** U106 (74AUP1G74) is set by a rising edge on GPIO7 and cleared by any fault:

| Fault | Threshold | Detected by |
|---|---|---|
| Input too high | 5.375 V | U104 |
| Input too low | 4.135 V | U104 |
| Strip rail collapsed while U101 is on | about 3.3 V | U104 |
| eFuse fault | FLT pin | U101 |
| Strip too hot, or probe missing | 65 °C | U401, external 10k B3950 NTC |
| Board too hot | 80 °C | U401, TH401 |
| Board probe open | | U104 |
| 3.3 V too low | 2.93 V | U302 |

5. **Restart.** After any fault or 5 V loss the strip stays off until someone holds the front button for 1 to 3 s. The firmware checks the press, not the hardware.

## What I would like reviewed

1. **Input and eFuse stage.** Is the Q102/Q103 arrangement after the TPS259470A sound? Any issue with the OVLO pin being driven through R119 by the latch?
2. **Trip latch.** Diode-OR onto VIN_OK and EFUSE_EN, edge rates into U106, power-up state.
3. **Heat.** U101 and the three AON7421 at 3 A in a closed plastic box. Calculated for 3 A and 35 °C ambient: U101 die about 93 °C nominal, 105 °C worst case, before the barrel jack was added. The jack adds about 5 °C near the board probe.
4. **High-current layout.** Copper, via count and return path from J101 to the strip terminals.
5. **USB-C, ESP32-S3 and ESD.** Wiring, decoupling and straps.
6. **Anything that would stop a first prototype from working.**

## Known limits

- Nothing has been measured: heat, Wi-Fi range, real strip current.
- In simulation, a 5 to 7 µs short circuit during the turn-on ramp may not be latched. From 10 µs up, all simulated cases trip.
- Some single component failures silently remove one protection. Examples: R115 open or R121 shorted (overvoltage), R123 open (short brief faults), Q102 or Q103 shorted (OUT isolation).
- The gap between the 5.375 V trip and a supply at the top of its tolerance is small. The supply must read 4.95 to 5.18 V with no load.
- Opening a shorted cable can cause a spike at the far end of the strip. Simulation shows up to 18 V for a few microseconds in the worst case.
- The strip probe watches a single point.
- At 3 A in a hot closed box, the thermal cutoff may trip without any fault.
- The jack and terminal footprints were checked against drawings, not against real parts.
- There are no reference designators on the silkscreen. Use [`pcb-5-references.png`](docs/images/pcb-5-references.png).

## Status LED

| LED | Meaning |
|---|---|
| Steady orange | Starting, or only USB is connected |
| Blinking orange | Ready: hold the button for about 2 s, release when green |
| Steady green | Strip allowed, Wi-Fi connected |
| Blinking green | Strip allowed, Wi-Fi lost |
| Green and orange alternating | Wi-Fi setup |
| Steady red | Fault present, or incompatible WLED setting |
| Blinking red | Fault gone: find the cause, then hold the button |

The LED is driven by software. It informs, it does not protect.

## AI disclosure

The schematic, layout, firmware and calculations were made with heavy help from an AI assistant (Claude). No qualified engineer has reviewed them yet. That is why this review is requested.

## License

Not chosen yet. Until a license is added, the files are published for review only.
