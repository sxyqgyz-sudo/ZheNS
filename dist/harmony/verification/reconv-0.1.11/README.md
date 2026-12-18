# 0.1.11-reconv verification

This directory records offline analysis of the supplied 0.1.10 phone export and host/SDK checks of the 0.1.11
candidate. It is not a successful 0.1.11 phone run. The Maleoon workaround remains a narrowly scoped candidate.

- `PHONE_LOG_ANALYSIS_ZH.md`, `log-analysis.json`: current-session facts, input digest, limitations, and next phone checks.
- `pipeline/`: real extension-ban parser tests, exact driver/vendor/device/system matching, explicit setting overrides,
  unchanged historical rule behavior, ASan/UBSan with leak detection disabled in this executor, and interface audit.
  The OHOS-preprocessor run is a host test, not execution of a phone binary.
- `spirv/`: actual captured-module validation summary and the full host shader regression run. Only the two synthetic
  reconvergence fixtures are distributed. The CPU evaluator tests 32 divergent lane results with fixed input texels;
  it does not evaluate Maleoon driver behavior or real texture derivatives.
- `cache-key/`: a regression linked to the actual production key generator and real disk cache. The unfixed source
  fails when only the reconvergence feature changes; the fixed source retranslates source records in both directions,
  does not load stale SPIR-V, and permits subsequent warm-cache loads.
- `extractor-*`: nine extraction regressions and a recheck of the actual supplied export. The two old
  `incomplete_markers` were policy text, not missing capture inputs. The fix preserves all 105 shader blobs / 23 unique modules.
- `lifecycle-syntax/`: complete modified translation units checked with the actual OHOS ARM64 compiler command and
  `-Werror=format`; the final native build independently compiles the merged source.
- `toolchain/`: reproducible HAP packaging/staging recipes. The actual native and package checks are generated after
  the clean source commit and included under the delivered DevEco project's `verification/reconv-0.1.11/native-build/`.

The HAP preserves the prior ArkTS ABC/resources and recompiles the native runtime. A successful SDK compile or HAP
payload check does not prove that the game reaches a correctly rendered image on the phone.
