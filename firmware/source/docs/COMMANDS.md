# OASIS Firmware Command Reference (v4)

This document covers the command interfaces implemented by the OASIS v4 ESP-IDF firmware.

## Compatibility

- SCPI is the primary v4 command interface.
- The full SCPI command set is available over USB CDC serial at `1000000` baud.
- TCP port `5025` supports the acquisition-oriented SCPI subset: `*IDN?`, `CONF:SPARAM?`, and `ACQ:SAMPLE?`.
- Legacy serial `OASIS.*` commands remain supported for existing API/TUI/GUI clients.
- The SD card must be formatted as **exFAT** and is exposed to the host as USB MSC mass storage.
- Stored acquisition files are retrieved from the USB MSC volume, not transferred over CDC serial.
- Firmware, `oasis-api`, `oasis-tui`, and `oasis-gui` major versions should match. The current major release line is `4`.

## 1) SCPI Commands

SCPI commands are ASCII, one command per line. USB CDC serial accepts the full command set below. Framed SCPI with protocol version and CRC is documented in [Versioned + CRC Framed SCPI](#3-versioned--crc-framed-scpi).

### Core Queries

- `*IDN?`
  - Returns board identity.
- `SYST:VERS?`
  - Returns firmware version.
- `SYST:PROTO?`
  - Returns framed-SCPI protocol version and CRC algorithm.
- `SYST:HELP?`
  - Returns a compact command list.
- `SYST:INFO?`
  - Prints formatted device information and returns `OK`.
- `SYST:RAWINFO?`
  - Prints raw device information and returns `OK`.
- `SYST:INFO <architecture_id>,<hw_major>,<hw_minor>,<adc_bits>,<teds>,<wss>,<device_name>`
  - Writes all device-information fields directly to NVS.

Device information parameters:

- `architecture_id`: `0` = Original OASIS, `1` = OASIS-UROS, `2` = OASIS-ERIS
- `hw_major`, `hw_minor`: hardware version bytes
- `adc_bits`: ADC resolution byte, normally `18`
- `teds`, `wss`: installed flags, `0` or `1`
- `device_name`: non-empty name, max. 24 characters, no comma

### Device and Network Control

- `SYST:MUTE`
- `SYST:UNMUTE`
- `SYST:IDENT`
- `SYST:REBOOT`
- `NET:WIFI?`
- `NET:WIFI ON`
- `NET:WIFI OFF`

`NET:WIFI 1` and `NET:WIFI 0` are also accepted.

### Configuration

- `CONF:SPARAM <t,f,trig_mode,trig_level,sync,overs,v1,v2,v3,v4,v5,v6,v7,v8>`
  - Stores default sampling parameters in NVS.
- `CONF:SPARAM?`
  - Returns the stored default sampling parameters as `SPARAM,<t>,<f>,<trig_mode>,<trig_level>,<sync>,<overs>,<v1>,...,<v8>`.
- `CONF:VOLT <v1,v2,v3,v4,v5,v6,v7,v8>`
  - Sets the active voltage range IDs.
- `CONF:VOLT?`
  - Returns current voltage range IDs as `VOLT,<v1>,...,<v8>`.
- `CONF:OVER <id>`
  - Sets the active oversampling ID.
- `CONF:OVER?`
  - Returns current oversampling as `OVER,<factor>`.

Voltage range IDs:

- `1`: +/-2.5 V
- `2`: +/-5 V
- `3`: +/-6.25 V
- `4`: +/-10 V
- `5`: +/-12.5 V

Oversampling IDs:

- `0`: x1
- `1`: x2
- `2`: x4
- `3`: x8
- `4`: x16
- `5`: x32
- `6`: x64
- `7`: x128
- `8`: x256

### Acquisition and Storage

- `ACQ:ABOR`
  - Requests abort of the active live stream.
- `ACQ:LIVE <duration_s>,<sample_rate_hz>[,<refresh_ms>]`
  - Starts CDC live preview streaming. Live preview is bandwidth-limited and is not the stored-acquisition transfer path.
- `ACQ:SAMPLE`
  - Runs stored acquisition with device defaults.
- `ACQ:SAMPLE <duration_s>,<sample_rate_hz>,<trigger_level_v>,<sync_mode>,<filename>`
  - Runs stored acquisition and saves `.OASISraw`/`.OASISmeta` files on the exFAT SD card.
- `ACQ:SAMPLE?`
  - On USB CDC serial, behaves like `ACQ:SAMPLE`; retrieve files via USB MSC.
  - On TCP, returns the sampled raw payload as an SCPI binary block for compatibility.
- `ACQ:SAMPLE? <duration_s>,<sample_rate_hz>,<trigger_level_v>,<sync_mode>,<v1>,<v2>,<v3>,<v4>,<v5>,<v6>,<v7>,<v8>,<oversampling>[,<filename>]`
  - TCP acquisition query with explicit sampling parameters.
- `DATA:SEND <filename>`
  - Compatibility command. It returns an error because stored measurement transfer over CDC is disabled; use USB MSC.
- `STOR:DELETE <filename>`
  - Deletes matching `.OASISmeta`, `.OASISraw`, and pretrigger raw files from the SD card.

### TCP SCPI Subset

TCP server settings:

- Wi-Fi AP: generated from device information
- Password: `Vibration`
- Device IP: `192.168.4.1`
- Port: `5025`

Supported TCP commands:

- `*IDN?`
- `CONF:SPARAM?`
- `ACQ:SAMPLE?`
- `ACQ:SAMPLE? <duration_s>,<sample_rate_hz>,<trigger_level_v>,<sync_mode>,<v1>,<v2>,<v3>,<v4>,<v5>,<v6>,<v7>,<v8>,<oversampling>[,<filename>]`

The TCP `ACQ:SAMPLE?` response uses an SCPI binary block. Stored serial acquisitions should still be retrieved through the USB MSC volume.

## 2) Legacy Serial Commands (`OASIS.*`)

Legacy commands are line-based commands over USB CDC serial. They remain available for compatibility, but new v4 documentation and clients should prefer SCPI.

- `OASIS.SetSamplingParams(t,f,trig_mode,trig_level,sync,overs,v1,v2,v3,v4,v5,v6,v7,v8)`
- `OASIS.GetSamplingParams()` prints the stored default sampling parameters as `[OASIS] SPARAM,<t>,<f>,<trig_mode>,<trig_level>,<sync>,<overs>,<v1>,...,<v8>`.
- `OASIS.LiveStream(t,f[,refresh_ms])`
- `OASIS.Abort()`
- `OASIS.Sample()`
- `OASIS.Sample(t,f,trig_level,sync,filename)`
- `OASIS.SendData(filename)` returns an error and instructs the host to use USB MSC.
- `OASIS.DeleteData(filename)`
- `OASIS.SetVoltageRange(v1,v2,v3,v4,v5,v6,v7,v8)`
- `OASIS.GetVoltageRange()`
- `OASIS.SetOversampling(id)`
- `OASIS.Mute()`
- `OASIS.Unmute()`
- `OASIS.Identify()`
- `OASIS.Reboot()`
- `OASIS.EnableWiFi()`
- `OASIS.DisableWiFi()`
- `OASIS.SetDeviceInfo(architecture_id,hw_major,hw_minor,adc_bits,teds,wss,device_name)`
- `OASIS.Info()`
- `OASIS.RawInfo()`

`OASIS.SetDeviceInfo(...)` uses the same parameter order as `SYST:INFO ...`. The former interactive serial menu is no longer used.

Factory-default sampling parameters are `t=1.0s`, `f=1000Hz`, trigger disabled, `sync=0`, oversampling ID `0` (x1), and voltage range ID `2` (+/-5 V) on all channels.

## 3) Versioned + CRC Framed SCPI

For robust serial transport, the firmware supports framed messages with protocol version and CRC16.

### Frame Format

`PV<version>|<scpi_payload>|<crc16_hex>`

- `PV<version>`: protocol version field, currently `PV1`
- `<scpi_payload>`: SCPI command string, for example `*IDN?`
- `<crc16_hex>`: uppercase 4-hex CRC16-CCITT-FALSE over `PV<version>|<scpi_payload>|`

### CRC Details

- Algorithm: CRC16-CCITT-FALSE
- Polynomial: `0x1021`
- Initial value: `0xFFFF`
- Input/output reflection: no
- Final XOR: `0x0000`

Example request:

`PV1|*IDN?|<CRC>`

When a framed SCPI request is received, SCPI replies are emitted in framed format as well.

## 4) Distributed 1-Wire Acquisition Behavior

- Triggered automatically by any acquire command (`ACQ:SAMPLE`, `ACQ:SAMPLE?`, or `OASIS.Sample`).
- Command is sent to the master board over serial or TCP as usual.
- Master broadcasts the acquisition request over GPIO13 one-wire to listening boards.
- Payload includes acquisition duration, sampling rate, and sample filename base.
- All listening boards run acquisition and save to their SD cards.
- Clients use their own locally configured default voltage ranges and oversampling.
- If trigger mode is configured on the master, the master remains trigger-driven.
- Slave boards do not run local trigger detection; they record while master CONVST is active and finalize when the external CONVST stream ends.
