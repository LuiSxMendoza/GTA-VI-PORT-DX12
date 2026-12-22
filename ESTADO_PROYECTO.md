# Estado del Proyecto — Mendoza | GTA VI (`v0.13-dx12` — FASE 4b-2 Cerrada y Auditada, Bloque 4 PASS)

## Entorno y Especificaciones
- **CPU:** AMD Ryzen 7 5700X (8 núcleos / 16 hilos).
- **GPU:** NVIDIA GeForce RTX 3070 Ti 8 GB (cap estricto VRAM `7 054 MB`, DirectX 12 Agility SDK `618` / `D3D12Core.dll 1.618.5.0`, `ID3D12Device10`, `EnhancedBarriers=TRUE`, DRED 1.2, SM 6.6 `ResourceDescriptorHeap[]`, `MeshShaderTier=10`).
- **RAM:** 24 GB en host (cap emulador `16 384 MB`).
- **Almacenamiento:** SSD.
- **Stack:** Windows 11 x64, C++20, DirectX 12 nativo + DXC (`dxc/dxcompiler.dll` + `dxc/dxil.dll 1.8.2505.32`), SDL3, ImGui DX12, build `RelWithDebInfo` (`0` errores), ABIs granulares: `MS=0x4D33000Cu`, `VS/PS/GS/CS=0x4D33000Bu`.

## Hito y Alcance Actual (`v0.13-dx12` — Checkpoint Local FASE 4b-2, sin push)
- **Fases 1–3 (`v0.12-dx12`, `97e5814`, `BLOQUEOS_SUPERADOS.md #34–#36`):** guardado atómico, cierre ordenado, Watchdog Adaptativo, `is_compatible_typeless_view()`, claves `_S<hash>` (Blend+DS sanitizados), `FB_*` fuera de librería, `.stamp`, retiro irreversible del telón, Gate 1 `DEBUG=1` `0/0/0/0` @ `62.1 FPS`.
- **Fase 4 + FASE 4b-1 (`v0.13-dx12`, `fed9c5c`, `BLOQUEOS_SUPERADOS.md #37–#38`):**
  - ABI granular MS `0x4D33000Cu` (`618` `.dxil` `ms_6_6`, `VS/PS/GS/CS=0x4D33000Bu`, `.stamp v=3`, `make_lib_key_w()`).
  - Menús restaurados (`88.24%–88.81%`) y `persist=7/458752` al limitar promoción SRV prematura de `0x1D1D110000` (`174 MiB`).
  - Estabilidad `world3d_run` con `device_lost=0`: invalidación LRU/UAF (`touch_va_lru`, `dx12_slot70_on_resource_evicted`, `write_null_slot`, `g_persist_evict_epoch`, `out_keep_refs`, `kDeferredRetireLatencyFrames=6`), sub-lotes `kMaxOpsPerSubBatch=1024u`, triple guard `DispatchMesh on compute PSO` (`0`).
- **FASE 4b-2 (`v0.13-dx12`, `BLOQUEOS_SUPERADOS.md #39`, `src/shader_dxil/` congelado, 4/4 compuertas PASS):**
  - **Indirectos GPU y UAV (`0x1D1D110000`):** `kSlot70MaxUavPromoteBytes=256 MiB` solo para `want_uav==true`, sync dirty CPU→GPU por sub-rango coalescente (`CopyBufferRegion`), resolución alias en `RecordedRootKind::Uav` y barreras UAV en `hit_slot`/tablas. En `world3d_run` (`f=6171..6234`): `gpu=3 048 / cpu=0 / narg=0 / dim0=0`, `Reclassifying ExecuteIndirect=8`, `DispatchMesh on compute PSO=0`, menús `88.11%–88.87%`.
  - **Presupuesto RAM/RSS/VRAM:** `mapped-ro` para `dx12_pipeline_library.bin`, liberación + `shrink_to_fit()` de `*_dxil` (`-732.7 MB`), dedup `slot_ref_sets_` (`Release()` en duplicados), `kMaxDefaultSlabCount=4`, `kMaxAliasGpuTotalBytes=192 MiB`. Medido en `world3d_run`: **`PrivRAM=16 205.9 MB <= 16 384 MB`**, **`RSS=15 189.3 MB`** (`-5.50 GB` vs 4b-1), **`VRAM=5 342.0 MB <= 7 054 MB`**.
  - **Cierre `graceful` real (4/4 compuertas):** `fast_exit_after_shutdown_` antes de `save_pipeline_library()` cuando `!debug_layer_on`, `FILE_FLAG_SEQUENTIAL_SCAN` y `TerminateProcess(GetCurrentProcess(), 0)` tras flush y `[Mendoza] Goodbye.`.
  - **Compuertas Bloque 4 verificadas:** `mendoza_dxil_microtest` `13/13 PASS`, `-BakePso` `EXIT=0` (`3 106` PSOs, `0` FAIL), `world3d_run` (`f=6234`, `device_lost=0`, `graceful`, Bink2 `14.70 s`, subtítulos `present=true/overlapped=0`, `AUDIBLE_START=22`), `persistence_2boots` (`ModeA=0`, `lib_hits=2125`, `StorePipeline_fail=0`, `dxc_us=n:0` en boot2), **Gate 1 `DEBUG=1`** (`0/0/0/0`, `LIVE_OBJECT=0`, `StorePipeline_fail=0`, `VFS_SPAM=0`, `device_lost=0`, `inv_desc=0`, `61.96 FPS`, Bink2 `14.69 s`).

## Sistemas Confirmados Funcionando
- **Runtime DX12 nativo y ABI Scarlett (`src/gpu_dx12/`):** Agility SDK `618`, `ID3D12Device10`, `EnhancedBarriers`, DRED 1.2 (one-shot), `DeviceSlot70` con Lazy Promotion + `TEXTURE1D→2D` + invalidación LRU/UAF y deferred release seguro, `Dx12ResourceTracker` O(1)/O(dirty) + dirty sub-ranges UAV, `Dx12MemoryManager`, `Dx12DescriptorManager` (SM 6.6 bindless + Dynamic Descriptor Ring `[1..65 535]` + alineación RAW 16 B), `Dx12Detile` (`SW_4KB_S v8` `cs_6_6`), `Dx12Swapchain` (SDL3 + ícono nativo `64×64` + `wait_event_pumping_hwnd`) y `PresentX`.
- **Estabilidad de memoria y objetos COM:** `MendozaFenceX` en página `VirtualAlloc(4096)` + `[Dx12WviGuard]`, mitigación silenciosa `blk11a40_guard` (`0` `[VEH-Breakpoint]`), rate-limit de First-Chance exceptions en `launcher_main.cpp` y `VehHandler`, `raw_get_file_attributes_w()` en sondeos centinela.
- **Traductor RDNA2 → IR SSA → HLSL SM 6.6 → DXIL (`src/shader_dxil/`):** `rdna2_decoder`, `rdna2_cfg`, `rdna2_ir`, `rdna2_pso_parser`, `hlsl_emitter`, `hlsl_emitter_mesh`, `isa_cache`, `dxil_compiler` (`MS=0x4D33000Cu`, `VS/PS/GS/CS=0x4D33000Bu`) y `mendoza_dxil_microtest.exe` (`13/13 PASS`).
- **Compilación de PSOs, Prelaunch y UI (`src/gpu_dx12/` + `tools/`):** `mendoza_shader_precompile.exe` (`--bake-pso` multi-hilo headless), `tools/Mendoza_GTAVI_Prelaunch.ps1`, `Jugar_Mendoza_GTAVI.bat`, `dx12_pso_shared.h`, `ID3D12PipelineLibrary1` (`mapped-ro`, `2 048 MB` cap), `Dx12PrecompileUI` (emblema Art Deco, telón + spinner, popup `-27%`), `Dx12StageInspector` (`F3`/`F4`) y `Dx12RenderPassGraph`.
- **Video, audio, entrada y VFS:** Bink2 4K (`14.69–14.70 s`, `0` popup) + filtro multi-instancia (`F2`), audio Windows Spatial + Opus (`xapu.dll`) + `chad.dll` + XMA2 (`AudioTelemetry` verificado post-carga), `MendozaDStorageQueue` (`BCPack` rANS), `XGameSave` (`S_OK` en RAM) e `InputBridge` (`13/13` pasos + `--subtitles`).

## Bloqueos Activos (Resumen — Objetivo de FASE 5 `v0.13-dx12`)
- **P0 Geometría 3D bloqueada por `kPrivRamHardPromoteMb = 14800`:** `12x Skipping promotion` (`PrivRAM 14 880..14 887 / 14 800 MB`, `VRAM 3 332 MB`) y `8x Dx12AliasBuf CREATE FAILED` (`0x15E8xxxxxx`, `2.2–4.0 MB` truncadas a `16 KiB` en Upload Ring) al entrar a 3D en `f=6171..6172`.
- **P0 `World3D` negro (`StageInspector non_clear_pct = 0%`, `PSI = 0%`):** `depth` (`0x1EB1BD0000`, `w=2001`), `gbuf0` (`0x1F52D30000`, `w=834`), `gbuf1`, `scenecolor` y `post0` siguen en clear pese a `gpu=3 048` indirectos (`real_pct=100%`); pendiente dictamen de `{gx, gy, gz}` en `0x1D1D110000` y `CI/CP/PSI` tras desbloquear `Dx12AliasBuf`.
- **P2 Higiene de cierre y latencia de escritura:** `Atomic write` de `432.5 MB` toma `22.59 s` (exige ajustar `--graceful-sec` default `15 s` / escritura de librería) y 2 `#include` sobrantes en `dx12_queue_fence_x.cpp`.
- **P4 Diferidos:** brillo/tonemap PS, persistencia opt-in de `XGameSave`, erradicación raíz UAF `+0x1A4`, modularización de archivos `>950` líneas.
