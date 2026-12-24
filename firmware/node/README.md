# Battery sensor node

A small ESP32-C6 board that sits among 4 to 8 pots, reads their probes and
reports to the garden controller by ESP-NOW radio, then sleeps. It only
measures: every watering decision stays on the controller, and if a node
goes quiet its pots stop auto-watering once its last reading is 15 minutes
old.

| Part | State |
|---|---|
| `components/harvest_node` | Done: the whole wake, tested on the PC |
| `test/test_node.c` | Done: the wake against a fake board |
| `test/test_end_to_end.c` | Done: a wake's radio bytes into the controller's watering logic |
| `main/` | Builds for the ESP32-C6 with ESP-IDF 5.4.5, warnings as errors; not yet run on a board |

## Each wake

1. Read the battery. Below 3.5 V the report says low; below 3.3 V it says
   critical and the node wakes only every 6 hours until the cell is back
   above 3.45 V.
2. Start the DS18B20's conversion, switch the probes on, wait for them to
   settle (150 ms), and take 15 samples from each probe, round-robin.
3. Send each probe's median. A probe is flagged (not ok) when most reads
   failed, the median sits at a rail (unplugged or shorted), or the middle
   half of its samples spreads too far (a loose wire or a failing probe).
   The controller doesn't water on a flagged probe.
4. Send one report to the controller, 3 tries on the channel where it was
   last found. If none is acknowledged, one try on each other channel,
   since the controller's channel follows its Wi-Fi router. A found channel
   is kept for next time.
5. Sleep 5 minutes, less the time spent awake. After 6 missed reports in a
   row, 15 minutes, to save the cell; the next report tells the controller
   how many it missed.

Each report has a sequence number that only goes up, even across a battery
change: numbers are reserved 256 at a time in flash, so the flash is
written about once a day. The controller drops a report whose number isn't
newer, which stops both repeats and old reports played back.

## Wiring (Seeed XIAO ESP32-C6 defaults, all in menuconfig)

| Pin | To |
|---|---|
| GPIO 22, 23 | I2C SDA, SCL to the ADS1115s (0x48 for probes 1-4, 0x49 for 5-8), 4.7k pull-ups |
| GPIO 21 | Probe power: P-MOSFET high side, on when low, 100k gate pull-up so it stays off in deep sleep |
| GPIO 2 | DS18B20 data, 4.7k pull-up; DS18B20 on the always-on 3.3 V, not the switched rail |
| GPIO 0 | Battery through two equal 1M resistors |

Each v1.2 probe output also wants a 1M resistor to ground at the ADS1115
input: many v1.2 boards leave it off, and the reading then drifts.

## Setting up a node

`idf.py menuconfig`, under "Harvest sensor node": the controller's MAC
address, the shared ESP-NOW key, this node's own key, the probe count and
the channel to try first. The node refuses to send with the default keys or
an all-zero MAC. Keep `sdkconfig` out of git: it holds the keys.

On the controller, each node goes in the node table with the same MAC, its
own key and which sensor slot each probe feeds.

## Tests and build

```
make test        # node tests and the node-to-controller tests, on the PC
idf.py build     # the chip program (ESP-IDF 5.4.5); CI builds it too
```

## Not yet measured

Battery life. It depends on the cell, the board's sleep current and how
long a wake takes. A wake should take well under a second, so the deep-sleep
current will matter most. To be measured on the bench before promising a
number.
