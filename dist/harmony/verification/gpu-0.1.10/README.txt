ScarletNX HarmonyOS 0.1.10 verification

Host tests and synthetic Vulkan inputs; no HarmonyOS phone execution.
BC: concrete format/shape support, signed/HDR paths, conversion statistics, shader CPU evaluation and spirv-val.
GPU: SULD raw64 real translation/evaluation and capture lifecycle/filesystem tests.
Logs: 113 actual exporter checks under ASan/UBSan; extraction: 7 cases.
LeakSanitizer is not included because the executor is under ptrace.
The native build and HAP payload validation are supplied with the packaged DevEco project after the final build.
All source hash references and full commands are in the JSON records.
