# cJSON (third-party)

- Upstream: https://github.com/DaveGamble/cJSON, tag v1.7.18
- Files: cJSON.c, cJSON.h, LICENSE, copied unmodified.
- License: MIT (see LICENSE).
- Used by: src/hub.c, only to parse each datagram. The reading contract
  checks are ours and live in src/hub.c, not here.

SHA-256 of the copied files:

```
75c51de8fa40ac9d7a99319c6330719bd692eb81c0a869265f3d4c682533f9b9  cJSON.c
0578cc29132912edbc88f83207a8fc76e5db3db0605497e909a9384ef3cc474b  cJSON.h
a36dda207c36db5818729c54e7ad4e8b0c6fba847491ba64f372c1a2037b6d5c  LICENSE
```
