# NFC routing identity v2 (ESP32 ↔ App)

The STM32 public I²C register `0x0C` exposes six raw serial bytes. The ESP32
reads them only in normal I²C measurement mode, outside BLE callbacks and after
measurement work. Read failure, six zero bytes, or six `FF` bytes disables the
NFC identity extension only; existing measurement advertising and manual BLE
connection remain available. This read does not prove manufacturing acceptance:
the separate STM32 registration bit and comparison with its computed BDSN48
are not exposed by this register.

The ESP32 makes at most one serial-register read per detected STM32 I²C
measurement session. It waits until the report transfer/cleanup has no optional
I²C operation in flight. A failed or invalid read is not periodically retried;
manual BLE connection remains available. Leaving I²C measurement mode, entering
command/bridge mode, changing source, or losing STM32 detection clears any
previously advertised NFC route. A temporary loss of detection does not rearm
an already consumed read; leaving and re-entering I²C measurement mode does.
The route also clears if the existing I²C client's read-error counter increases
after SN publication, because detection may lag an unplugged STM32. Successful
measurement polls do not clear it. Neither event re-arms the SN read; ordinary
measurement ticks do not reset this one-shot state.

The standard Device Information Service Serial Number String (`0x2A25`) is
read-only and contains exactly 12 uppercase hexadecimal ASCII characters for
the six raw bytes. It is empty while no usable serial candidate is available.

The v2 routing value is the same six raw product-serial bytes, with no hash,
truncation, byte-order reversal, or secret derivation. For raw bytes
`12 34 56 78 90 AB`, the NFC URL fragment is
`#nfc=v2-1234567890ab` (lowercase hex) and `0x2A25` is
`1234567890AB` (uppercase hex). The serial is printed on the package and
product; it is public identity data, not an authentication secret.

The original 14 application service-data bytes remain unchanged at offsets
`0..13`. When a usable serial is available, its raw six bytes are appended at
`14..19`; otherwise the original 14-byte payload is advertised. The NimBLE
library prepends a second 16-bit Environmental Sensing UUID to AD type `0x16`.
With NFC, the actual legacy advertisement is exactly 31 bytes: flags (3),
16-bit service UUID list (4), and service-data AD overhead (2) + UUID (2) +
application payload (20). The device name is carried by scan response. If the
controller rejects the 31-byte advertisement, the firmware clears NFC
identity and retries the 14-byte legacy payload.

The serial is a discovery hint, not an authentication credential or proof of
manufacturing registration. A client should compare the six advertised bytes
with the v2 fragment and then connect and verify `0x2A25` before attributing
the device to the NFC tag. A v1 tag carrying the old hashed routing ID is not
interchangeable with v2; it must be rewritten to use this direct-SN fragment.
