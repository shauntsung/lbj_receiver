# LBJ Receiver for Flipper Zero

Listens to the China Railway train approach warning channel (列车接近预警, "LBJ",
TB/T 3504) and lists the trains it hears. Locomotives broadcast on 821.2375 MHz,
2-FSK, POCSAG 1200 Bd; each transmission carries the train number, direction,
speed and kilometre mark, and newer equipment adds the class letter, locomotive
number, route name and position.

Receive only: the app contains no transmit code.

**Status: built and tested on a computer only.** The decoder passes its tests on
generated signals and the app builds for firmware 1.5.1 (API 88.2). It has not
yet been run on a Flipper, and it has not yet heard a real LBJ transmission.
See [What is tested](#what-is-tested).

## Screens

**List** – one row per train, newest on top (16 at most):

    ▲ K1462      116   235.5   8s
    ▼ 41021       64   240.1  32s

arrow = 上行 (up) / 下行 (down), train, speed in km/h, kilometre mark, time
since it was last heard. A train that sent no train number is shown by its
locomotive. The header shows the signal strength right now. While nothing has
been heard the screen shows the receiver's counters instead (POCSAG sync words
and good codewords), which tell a dead receiver from a quiet line.

| Key | |
|---|---|
| Up / Down | select |
| OK | details of the selected train |
| Left | settings |
| Back | leave the app |

**Details** – train and route name (in Chinese), direction, speed, kilometre
mark, locomotive type and road number, position in degrees, signal strength,
how often and since when the train was heard. Up / Down step through the trains,
Back returns to the list.

**Settings**

| Setting | | |
|---|---|---|
| Bandwidth | 58 kHz (default), 102 kHz, 270 kHz | receiver filter. Narrow gives the best range; try a wider one if sync words are counted but no trains appear |
| Freq trim | −10 … +10 kHz | shifts the receive frequency, for a Flipper whose crystal is off |
| Sound | on / off | one beep for a new down train, two for an up train |
| Vibro | on / off | |
| Log to SD | on / off | |

A new train lights the display and blinks green; every further message blinks
blue.

## Log

With logging on, every received message is appended to
`/ext/apps_data/lbj_receiver/lbj_YYYY-MM-DD.csv` (date and time from the
Flipper's clock):

    date,time,direction,train,class,speed_kmh,km,loco,loco_type,loco_end,route,
    route_gb2312,longitude,latitude,rssi_dbm,fixed_bits,bad_codewords,rail_time,
    raw_info,raw_info2

`route` is UTF-8, `route_gb2312` the eight bytes as sent. Longitude and latitude
are in decimal degrees exactly as the locomotive sent them. `fixed_bits` and
`bad_codewords` say how clean the reception was. `rail_time` is the time
broadcast (address 1234008) when the message was one. `raw_info` / `raw_info2`
are the message digits as a pager would print them.

## External radio

An external CC1101 module on the GPIO header is used when one is found at
start; the header then shows `ext`. The internal radio receives 821 MHz through
its 868 MHz path, so the antenna is not ideal for it – expect less range than on
868 MHz.

## Build and install

    ufbt                # builds dist/lbj_receiver.fap
    ufbt launch         # installs and starts it on a Flipper connected by USB

The route name font (`files/gb2312_12.bin`, all of GB2312 at 12 px) is packed
into the .fap and unpacked to the SD card the first time the app starts. It is
made from Fusion Pixel Font with `tools/make_font.py`.

## What is tested

    make -C test          # decoder and train list
    make -C test render   # screens, font file and log; needs the u8g2 sources

- `make -C test`: the POCSAG and LBJ decoding and the train list, on generated
  pulse trains: both polarities, timing jitter, noise between and inside
  transmissions, bit errors up to what the code can repair, lost codewords,
  cut-off transmissions; an hour of pure noise must give no train.
- `make -C test render` draws the two screens with the firmware's fonts into
  `test/build/screens/*.png` and runs the font file and log code. It builds;
  **it has not been run yet**, so the screen layout is so far checked only by
  calculation.
- Not tested: everything that needs the device and a signal – the CC1101
  settings, sensitivity at 821 MHz, the choice of default bandwidth, the keys,
  SD card access.

## Protocol notes

| Address | Function | Content |
|---|---|---|
| 1234000 | 1 = down, 3 = up | `TTTTT SSS KKKKK`: train number, speed (km/h), kilometre mark (0.1 km), numeric |
| 1234002 | | 50 digits: class letters, locomotive type and number, cab end, route name (GB2312), longitude `dddmm.mmmm`, latitude `ddmm.mmmm` |
| 1234008 | | time `hhmm` |

Sources: `protocol/pocsag.c` (bit recovery, sync, BCH(31,21) with two-bit
repair), `protocol/lbj.c` (messages), `lbj_store.c` (train list), `lbj_radio.c`
(CC1101), `views/` (screens).

## Licence and credits

GPL-3.0, see `LICENSE`.

- The message layout follows what these receivers document:
  [SX1276_Receive_LBJ](https://github.com/livequr/SX1276_Receive_LBJ),
  [CC1101_Rx_LBJ](https://github.com/killeder/CC1101_Rx_LBJ),
  [LBJReceiver](https://github.com/Scorpio-yzy/LBJReceiver).
- CC1101 register set and radio selection after
  [flipper-pager](https://github.com/xMasterX/flipper-pager) (GPL-3.0).
- Route names are drawn with
  [Fusion Pixel Font](https://github.com/TakWolf/fusion-pixel-font), SIL Open
  Font License 1.1 (`files/gb2312_12.OFL.txt`).

Radio rules differ between countries; check what applies to you before
listening to railway channels.
