# C0 Vulkan → WebGPU capability matrix

Source of truth for Vulkan usage: `engine/fefw-recomp/runtime/src/gfx/vk_device.cpp` (feature enablement,
lines ~900–1160), `runtime/src/gfx/nvn/*`, and the device functions in `runtime/src/gfx/nvn/nvn2_procs.tsv`.

WebGPU column reflects the Chrome 159 adapter observed on this machine through `web/c0/gpu_probe.html`
(headless Chrome 159, Intel Xe LPG / D3D12). A browser adapter's limits/features vary by GPU; the probe
should be rerun on target machines. "No" means no core WebGPU equivalent at the time of writing.

## Device features the runtime enables

| Vulkan feature / extension | Where used | WebGPU / Chrome status | Risk / port approach |
|---|---|---|---|
| Vulkan 1.3 `dynamicRendering`, `synchronization2` | required device selection (`vk_device.cpp` ~833) | WebGPU render passes and automatic resource tracking; no explicit barriers | Emulate: fixed attachment formats in pipelines; explicit render passes instead of dynamic rendering |
| `VK_KHR_swapchain` + surface | window present | WebGPU canvas context (`GPUCanvasContext`) | Rewrite present/swapchain path; browser owns presentation and vsync |
| `VK_EXT_external_memory_host` | guest heap pages imported as Vulkan memory / GPU-visible pools (`nvn_gpu_pool.cpp`, `vk_device.cpp` feature log) | **No** external host memory import into WebGPU buffers | Copy wasm linear memory (guest heap) into GPUBuffers with staging writes; audit zero-copy assumptions and pool aliasing |
| `VK_KHR_push_descriptor` | per-draw descriptor sets (`nvn_cmdq.cpp`) | No push descriptors. Chrome adapter reports `maxImmediateSize=64` (immediates/push constants, Chrome 149+) and `maxBindGroups=4`, `maxBindingsPerBindGroup=1000` | Rebuild descriptor model on WebGPU bind groups; up to 4 bind groups per pipeline layout; use immediates ≤64 B or uniform buffers |
| Descriptor indexing / non-uniform sampled image arrays (`Vulkan 1.2 descriptorIndexing`) | bindless-ish textures (`features_.descriptor_indexing`) | **No core WebGPU feature**; Chrome exposes `chromium-experimental-sampling-resource-table` (experimental, not stable) | Pack textures into atlas/texture arrays or per-draw bind groups; this is a major renderer rewrite |
| `VK_EXT_pipeline_robustness`, `VK_EXT_robustness_2`, core `robustBufferAccess` | translated shader UBO reads past declared block (`vk_device.cpp` ~975–1021) | WebGPU guarantees robust/bounds-checked buffer access by spec | Mostly free; verify out-of-bounds semantics (zero vs clamp) match the game |
| `VK_EXT_graphics_pipeline_library` + `VK_KHR_pipeline_library` | separately compiled pipeline parts (`nvn_gpl.cpp`) | **No** pipeline libraries | Monolithic `createRenderPipeline`/`createComputePipeline`; use `createRenderPipelineAsync` and pipeline cache to hide compile cost |
| `VK_KHR_timeline_semaphore` | cross-queue/GPU waits | No timeline semaphores; WebGPU queue ordering + `onSubmittedWorkDone` | Collapse to one queue where possible; emulate waits with buffer mapping/fences or compute sync |
| `VK_EXT_fragment_shader_interlock` | fragment ordering in shaders (`features_.fragment_shader_interlock`) | **No** | Must identify shaders using interlock; emulate with compute passes or ordered raster passes. High risk |
| `VK_EXT_shader_atomic_float` (float32 buffer atomic add) | SPIR-V native float add (`spirv_native_float_add`) | **No** core `atomic<f32>` | Emulate with integer CAS loop in WGSL (`atomic<i32/u32>`) or compute pass. Medium risk |
| `VK_EXT_custom_border_color` | custom sampler border colors (`nvn_sampler`) | **No** custom border color in WebGPU samplers | Emulate in shader (manual compare/clamp) or use texture + secondary pass. Medium risk |
| `VK_EXT_depth_clip_control`, `VK_EXT_depth_clip_enable` | clip-space depth convention | Chrome adapter exposes WebGPU `depth-clip-control` (`unclippedDepth`) | Map to WebGPU `depthClipControl`; spike the exact clip-space translation (Vulkan [0,1] vs WebGPU [0,1]) |
| `VK_EXT_extended_dynamic_state_3` | dynamic raster state (`vk_device.cpp` ~914) | **No** equivalent; most state is fixed at pipeline creation | Bake state into pipeline variants; cache pipelines |
| `VK_EXT_vertex_input_dynamic_state` | dynamic vertex input | **No** | Bake vertex layouts into pipelines |
| `VK_EXT_dynamic_rendering_unused_attachments` | unused attachments in render pass | Partial; WebGPU allows omitted/null attachments in some cases | Test; use dummy attachments or specialize pipelines where needed |
| `VK_EXT_transform_feedback` | optional (`features_.transform_feedback`) | **No** | Determine if any FE title shaders use it; otherwise drop |
| `VK_EXT_index_type_uint8` | optional 8-bit index buffers | **No** uint8 indices | Widen index buffers to uint16/uint32 at upload, or CPU-expand. Low/medium risk |
| `VK_KHR_present_id`, `VK_NV_low_latency_2`, `VK_AMD_anti_lag` | optional display latency modes | **No** browser API | Drop (use WebGPU presentation defaults) |
| `VK_EXT_memory_budget`, `VK_EXT_memory_priority`, `VK_EXT_pageable_device_local_memory`, `VK_AMD_memory_overallocation_behavior` | memory budget gauges and over-budget handling | **No** equivalent; WebGPU has allocation limits and device-loss | Replace budget gauge with estimates/`maxBufferSize`; handle device loss / `onSubmittedWorkDone`; drop pageable memory |
| `VK_EXT_pci_bus_info` | GPU diagnostics | Adapter info (`vendor`, `architecture`, `device`, `description`) | Show available adapter.info; no PCI bus ID |
| Core feature `geometryShader` | optional (`vk_device.cpp` ~1036) | **No** geometry shader stage in WebGPU | Port geometry-shader stages to vertex/compute expansion or confirm unused. High risk if used |
| Core features `shaderFloat64`, `shaderInt64` | optional | WGSL has no core f64/i64 (probe adapter exposes neither `shader-f64` nor int64) | Audit shader corpus; rewrite 64-bit math into 32-bit pairs if present |
| Core feature `dualSrcBlend` | optional, enabled if present | Chrome adapter exposes `dual-source-blending` (WebGPU feature) | Map to WebGPU optional feature; check adapter support |
| Core feature `logicOp` | optional | **No** logic ops in WebGPU blend state | Emulate in shader/copy pass if used |
| Core feature `multiViewport` | optional | One viewport/scissor at a time per pass | Split draw calls per viewport; acceptable overhead if rare |
| Core feature `depthBounds` | optional | **No** depth bounds test | Emulate in shader (`gl_FragDepth`/discard) or extra pass |
| Core features `wideLines`, `largePoints` | optional | WebGPU line width is fixed 1; point size fixed 1 | Expand lines/points to geometry in shaders/compute |
| Core feature `occlusionQuery` / `occlusionQueryPrecise`, `pipelineStatisticsQuery` | occlusion and stats queries | **No** occlusion queries in WebGPU; probe has `timestamp-query` only | **High risk**: find NVN occlusion-query use; emulate visibility with compute/readback or ignore where safe. Timestamp queries can map to `timestamp-query` |
| Core feature `sparseBinding`, `sparseResidencyImage2D/3D`, `sparseResidencyAliased` | optional sparse resources | **No** sparse residency/aliasing in WebGPU | Allocate full resources; emulate aliasing with copies. Memory pressure risk |
| Core feature `samplerMirrorClampToEdge` | sampler address mode | **No** mirror-clamp-to-edge in WebGPU sampler address modes | Emulate in shader or remap edge tiles |
| Core feature `imageCubeArray` | cube array views | Supported (WebGPU texture view dimension `cube-array`) | Direct map |
| `hostQueryReset` | query pool reset | Timestamp query API has resolveQuerySet; no host reset flag | Map to WebGPU query API |
| `shaderDrawParameters` | `VertexIndex`/`InstanceIndex` + base vertex | WebGPU has `vertex_index`/`instance_index`; indirect-first-instance is optional (Chrome adapter has `indirect-first-instance`) | Verify indirect draw base semantics; use optional feature if required |
| `VK_KHR_compute_shader_derivatives` / NV | enabled for FSR SDK | Not available to core WGSL; external FSR out of scope | Drop vendor upscalers in browser build |
| Subgroup size control / compute full subgroups | `VkPhysicalDeviceVulkan13Features` | Chrome adapter exposes `subgroups` + `subgroup-size-control` (observed), but WGSL subgroup feature set is narrower than Vulkan | Audit compute shaders; avoid required subgroup size where possible |
| Texture compression BC / ASTC_LDR / ETC2 | optional texture formats | Probe adapter: `texture-compression-bc` yes; **no ASTC/ETC2** on this desktop GPU | Use existing ASTC→BC/RGBA transcode; keep BC path; WebGPU requires feature request per format |

## Observed Chrome 159 WebGPU adapter (this PC, headless)

- `adapter.info`: `vendor=intel`, `architecture=xe-lpg`, `requestDevice=OK`
- Features: `bgra8unorm-storage`, `chromium-experimental-multi-draw-indirect`, `chromium-experimental-sampling-resource-table`,
  `chromium-experimental-timestamp-query-inside-passes`, `clip-distances`, `core-features-and-limits`, `depth-clip-control`,
  `depth32float-stencil8`, `dual-source-blending`, `float32-blendable`, `float32-filterable`, `indirect-first-instance`,
  `primitive-index`, `rg11b10ufloat-renderable`, `shader-f16`, `subgroup-size-control`, `subgroups`,
  `texture-component-swizzle`, `texture-compression-bc`, `texture-compression-bc-sliced-3d`, `texture-compression-unaligned`,
  `texture-formats-tier1`, `texture-formats-tier2`, `timestamp-query`.
- Limits of note: `maxTextureDimension2D=16384`, `maxBufferSize=2147483648` (2 GiB),
  `maxStorageBufferBindingSize=2147483644`, `maxBindGroups=4`, `maxSampledTexturesPerShaderStage=48`,
  `maxStorageBuffersPerShaderStage=16`, `maxStorageTexturesPerShaderStage=8`,
  `maxUniformBuffersPerShaderStage=12`, `maxUniformBufferBindingSize=65536`, `maxImmediateSize=64`,
  `maxComputeWorkgroupStorageSize=32768`, `maxComputeInvocationsPerWorkgroup=1024`.

## Shader path

The shipping engine translates NVN2 shaders through a .NET harness into patched SPIR-V and compiles SPIR-V in
Vulkan. WebGPU consumes **WGSL**, not SPIR-V. The WebGPU port therefore needs either:

1. a SPIR-V → WGSL translation stage (Naga / Tint) plus validation against `web/c0` corpus, or
2. a WGSL emitter in the translator.

The existing Linux validation corpus (`tools/shaders`, ~12,088 blocks → 12,009 SPIR-V modules, 79 unsupported compute
blocks) should be replayed through the WGSL path and the per-block failures classified before committing to the renderer
port. `VK_EXT_shader_atomic_float`, fragment interlock, int64/f64, geometry shaders and subgroups are the features most
likely to fail translation.

## Open questions to close in C0

1. Actual shader corpus coverage through SPIR-V → WGSL translation.
2. Which Vulkan features are on the critical path vs optional fallback (interlock, descriptor indexing, geometry shader,
   occlusion queries, transform feedback).
3. WebGPU bind-group packing plan for NVN descriptor sets (4 bind groups, 48 sampled textures/stage, 16 storage buffers/stage).
