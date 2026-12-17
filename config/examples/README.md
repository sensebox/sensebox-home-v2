# Example configs

Ready-made configs for common station setups. All fields are described in the main [README](../../README.md#configuration).

| File | Sensors | Upload |
|---|---|---|
| [hdc1080.json](hdc1080.json) | HDC1080 | none, measures only (WiFi off) |
| [hdc1080-wifi-osem.json](hdc1080-wifi-osem.json) | HDC1080 | openSenseMap over WiFi, with location. Uploads start once the box is created with the form on the [web page](../../README.md#opensensemap-over-wifi) |
| [hdc1080-lorawan.json](hdc1080-lorawan.json) | HDC1080 | LoRaWAN, ch 1 temperature, ch 2 humidity |
| [hdc1080-compact.json](hdc1080-compact.json) | HDC1080 | LoRaWAN **compact** (port 2, 7 bytes with timestamp): temperature, humidity. TTN formatter [tools/ttn-uplink-formatter-hdc1080.js](../../tools/ttn-uplink-formatter-hdc1080.js), console template [../hdc1080-compact-console.txt](../hdc1080-compact-console.txt) |
| [hdc1080-rg15-compact.json](hdc1080-rg15-compact.json) | HDC1080, RG-15 | LoRaWAN **compact** (port 2, 11 bytes with timestamp): temperature, humidity, rain amount, rain intensity. Get the matching TTN formatter from the config generator, or adapt `LAYOUT` in [tools/ttn-uplink-formatter.js](../../tools/ttn-uplink-formatter.js) |
| [am2315c-lorawan.json](am2315c-lorawan.json) | AM2315C | LoRaWAN, ch 1 temperature, ch 2 humidity |
| [hdc1080-sps30-lorawan.json](hdc1080-sps30-lorawan.json) | HDC1080, SPS30 | LoRaWAN, ch 1–2 as above, ch 3–6 PM2.5, PM10, PM1, PM4 |
| [olpe.json](olpe.json) | AM2315C, SPS30 | LoRaWAN **compact** (port 2, 15 bytes with timestamp): temperature, humidity, PM2.5, PM10, PM1, PM4. Needs the TTN formatter [tools/ttn-uplink-formatter.js](../../tools/ttn-uplink-formatter.js) (Olpe stations) |

The station name, DevEUI and JoinEUI are left empty (LoRaWAN stays off until they are set), so every file can be stored as is. `olpe.json` keeps the Olpe JoinEUI `0000000000000000`.

## Applying a config

`config-set` takes the JSON on one line. To turn a file into the command:

```sh
echo "config-set $(jq -c . config/examples/hdc1080-lorawan.json)"
```

Paste the output into the serial monitor, then set the per-station values:

```
config-set name <station name>
config-set uplinks devEui <DevEUI from TTN>
config-set uplinks joinEui <JoinEUI from TTN>
appkey <AppKey from TTN>
reboot
```

Alternatively, paste the file content into the config editor of the [service mode](../../README.md#service-mode) web page.

For `lorawan-cayenne`, the openSenseMap `decodeOptions` must use the same channel numbers as `channels` (see [Adding LoRaWAN](../../README.md#adding-lorawan-ttn)). For `lorawan-compact` see [Compact frames](../../README.md#compact-frames-lorawan-compact).
