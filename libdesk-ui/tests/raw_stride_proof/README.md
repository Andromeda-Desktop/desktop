# Raw image stride research fixture (not production)

Base: Andromeda Desktop f5bced67f3b3a7cab96e8c4ea3f8d187d5616356.
The original GlesTextureManager implementation comes from blob 1adc5608d02aecf4669f7a6a0f3ec45af2eb76f2, renamed so the candidate and control can run in one process. The candidate keeps the existing upload storage format; only padded RGBA/BGRA rows with complete storage, divisible stride and available GL unpack-row-length capability take the new scoped state path. No RGB8 change, no mip/filter policy change, no production files modified by this diagnostic branch. The test's logger sink handles synthetic data only.

Software GLES (llvmpipe) prior exact parity: 320 actual manager cases, 1,000 mip levels, all subsequent alpha-bearing RGBA subimage updates exact. Actual hardware proof and workload incidence are required. Most shared thumbnail-cache uploads are already tight, so this is not a thumbnail-wide speed claim. Mip-heavy timing and tight-path tails were noisy; no shipping claim.

Native authorized render-only HD520:
```sh
bash libdesk-ui/tests/raw_stride_proof/run_native.sh "$PWD" "$HOME/raw-stride-private" parity
bash libdesk-ui/tests/raw_stride_proof/run_native.sh "$PWD" "$HOME/raw-stride-private" timing
```
Run separately, only during confirmed quiet hardware intervals. No install, no active display/input/seat changes. Uses system Khronos headers and the existing core project headers, actual EGL/GLES with strict Intel HD520 renderer check. Timing is process thread CPU submit and wall finish per upload, alternating paired arms; not physical display latency or whole-app power.
