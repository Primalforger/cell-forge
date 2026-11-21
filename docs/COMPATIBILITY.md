# CellForge Compatibility Matrix

This matrix records local evidence only. It is not a claim that commercial PS3
titles are playable. The canonical machine-readable data lives in
`tests/data/compatibility_matrix.tsv` and is verified by
`CompatibilityMatrix.*` tests.

## Status meanings

- `YES`: directly observed in local evidence.
- `PARTIAL`: some local evidence exists, but the coverage is not complete.
- `NO`: explicitly attempted and failed or explicitly unsupported.
- `UNKNOWN`: no local evidence is available.

## Matrix

| title | kind | boot | menu | gameplay | graphics | audio | input | save | performance | known_issues | evidence |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| gs_gcm_basic_triangle | local_homebrew | YES | UNKNOWN | UNKNOWN | PARTIAL | UNKNOWN | UNKNOWN | UNKNOWN | UNKNOWN | Graphics bounded to captured first frame; no guest audio, save, or benchmark evidence. | tests/emulator/gcm_sample_tests.cpp:36-100 |
| gs_gcm_cube | local_homebrew | YES | UNKNOWN | UNKNOWN | PARTIAL | UNKNOWN | UNKNOWN | UNKNOWN | UNKNOWN | Graphics bounded to captured first draw; no guest audio, save, or benchmark evidence. | tests/emulator/gcm_sample_tests.cpp:36-100 |
| gs_gcm_handle_system_cmd | local_homebrew | YES | UNKNOWN | UNKNOWN | PARTIAL | UNKNOWN | UNKNOWN | UNKNOWN | UNKNOWN | System-command callbacks reach guest code; no guest audio, input, save, or benchmark evidence. | tests/emulator/gcm_sample_tests.cpp:36-100 |
| gs_gcm_hello_world | local_homebrew | YES | UNKNOWN | UNKNOWN | PARTIAL | UNKNOWN | UNKNOWN | UNKNOWN | UNKNOWN | Graphics limited to frame flips; no draw calls, guest audio, save, or benchmark evidence. | tests/emulator/gcm_sample_tests.cpp:36-100 |
| gs_gcm_tetris | local_homebrew | YES | UNKNOWN | PARTIAL | PARTIAL | UNKNOWN | PARTIAL | UNKNOWN | UNKNOWN | Gameplay and input inferred from the two-frame loop; no persistence or benchmark evidence. | tests/emulator/gcm_sample_tests.cpp:36-100 |
| JoJo's Bizarre Adventure - All Star Battle.iso | commercial_local_iso | UNKNOWN | UNKNOWN | UNKNOWN | UNKNOWN | UNKNOWN | UNKNOWN | UNKNOWN | UNKNOWN | Local commercial ISO outside the repository; no title ID confirmed; no boot, menu, gameplay, graphics, audio, input, save, or performance evidence; no compatibility claim. | No local executable compatibility run. |

## Scope

The five local GCM samples are covered by the two-frame VAL-06 sweep. Their
`boot` status is `YES` because each ELF loads, resolves imports, executes without
faults, and stops cleanly. Their `graphics` status is `PARTIAL` because the
evidence is bounded to draws, flips, frames, or captures produced by the sweep,
not full rendering compatibility.

The commercial ISO row is inventory only. No title ID, menu, gameplay, audio,
input, save, performance, or successful boot evidence was collected, so every
compatibility field remains `UNKNOWN`.
