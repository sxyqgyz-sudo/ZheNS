GPU verification for ScarletNX Harmony 0.1.10

Full host shader regression binary compiled from 36 source translation units; exit 0.
Six synthetic raw32/raw64 (2D, 2D array, 3D) SPIR-V modules validated for Vulkan 1.3; every exit 0.
CPU SPIR-V evaluator checks distinct 32-bit payloads (including NaN/Inf-looking bit patterns), unchanged texel coordinates and array layer, two destination registers for raw64, and raw32 preserving the following register. Three exact SULD instruction encodings from the phone log translate. Raw64 buffer surfaces remain refused.
Pipeline capture regression passes normal and ASan/UBSan builds. LeakSanitizer was disabled. The search-only ancestor check actually dropped root to uid65534; it was not skipped.

No phone/device-driver validation was performed. This does not establish that the observed driver SIGSEGV is fixed. The .spv fixtures are synthetic test modules, not user game binaries.
See results.json for commands, source hashes, fixture hashes and stdout/stderr files.
