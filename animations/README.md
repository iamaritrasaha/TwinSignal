# Gatling 6-second animation package

TwinSignal animation package v1 (TSAN), 180 bytes, sequence ID 0x4741544C.
This repository stores the package as whitespace-separated hexadecimal bytes in
`Gatling_6s.tsan.hex`. Convert the hex byte stream to a binary `.tsan` file before
uploading through a compatible TwinSignal animation uploader.

## Timeline
- 0–300 ms: wait
- 300–3900 ms: six progressively faster red PULSE stages
- 3900–4600 ms: fade to hot red/orange
- 4600–4700 ms: white flash
- 4700–6000 ms: fade to dim red (128,0,0)

Total one-pass duration: 6000 ms. Uses both channels (mask 0x03), ONCE playback,
required capability mask 0x000F, and initial brightness 255.

Safety note: the documented firmware suppresses/pauses autonomous decorative
animation while brake, either indicator, hazard, startup, or hardware preview has
priority. This package is a decorative effect only; it does not replace the
existing safety lighting renderers.

## Convert HEX to binary

Python:
```python
from pathlib import Path
data = bytes.fromhex(Path("Gatling_6s.tsan.hex").read_text())
Path("Gatling_6s.tsan").write_bytes(data)
```

The CRC-32/ISO-HDLC is stored in the final four bytes, little-endian.
