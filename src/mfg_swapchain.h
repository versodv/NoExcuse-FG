// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Multi-Frame Generation (DFG / 2x-6x) SwapChain & Synthesis Engine (Lock-Step FIFO + Zero-Stall Ring)
// Key Guarantees:
//   1. Strict FIFO phase lock between ffxSC->Present() and realSC->Present(): NEVER swaps Generated vs Real frames
//      even under mid-frame 2x-6x / DFG switching or deep GPU pipelining!
//   2. 8-slot GPU texture ring (extraRing[8][4]) so Game Thread ffxDispatch(N) NEVER overwrites textures being read
//      by Present Thread for frame N-1 (and deep-FIFO titles with 3+ buffered frames stay 1:1 locked)!
//   3. 48-slot CommandAllocator ring on presentQueue: ZERO synchronous CPU<->GPU stalls during Present!
//   4. Base frame time measured strictly on Game Thread (ffxSC->Present) so 3x-6x pacing can NEVER enter a feedback spiral!

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <mutex>
#include <atomic>
#include <string>
#include <deque>
#include <vector>
#include <memory>
#include <unordered_map>
#include <algorithm>

#include "mfg_pass190_shaders.h"
#include "mfg_overlay.h"
#include "mfg_telemetry.h"
#include "noexcuse_qc.h"
#include "intel_xmx_handoff.h"
#include "fsr31_mfg.h"

namespace mfg {

#include "mfg_state.h"
#include "mfg_pacer_al2.h"
#include "mfg_engine_init.h"
#include "mfg_hudfix_blit.h"
#include "mfg_pass190_dispatch.h"
#include "mfg_proxy_present.h"
#include "mfg_real_present.h"
#include "mfg_direct_swapchain.h"
#include "mfg_dispatch.h"
#include "mfg_trace_capture.h"

} // namespace mfg
