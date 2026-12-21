# Estado del Proyecto — Mendoza | GTA VI (`v0.12-dx12` — Fases 1–3 Cerradas y Auditadas)

## Entorno y Especificaciones
- **CPU:** AMD Ryzen 7 5700X (8 núcleos / 16 hilos).
- **GPU:** NVIDIA GeForce RTX 3070 Ti 8 GB (cap estricto VRAM `7 054 MB`, DirectX 12 Agility SDK `618` / `D3D12Core.dll 1.618.5.0`, `ID3D12Device10`, `EnhancedBarriers=TRUE`, DRED 1.2, SM 6.6 `ResourceDescriptorHeap[]`, `MeshShaderTier=10`).
- **RAM:** 24 GB en host (cap emulador `16 384 MB`).
- **Almacenamiento:** SSD.
- **Stack:** Windows 11 x64, C++20, DirectX 12 nativo + DXC (`dxc/dxcompiler.dll` + `dxc/dxil.dll 1.8.2505.32`), SDL3, ImGui DX12, build `RelWithDebInfo` (`0` errores), ABI único global: `0x4D33000Bu` (VS/PS/GS/MS/CS).

## Hito y Alcance Actual (`v0.12-dx12` — Fases 1–3 Auditadas, Checkpoint Local)
- **FASE 1 (validada en vivo, `BLOQUEOS_SUPERADOS.md #34`):** guardado atómico (`atomic_write_file_w` con `FlushFileBuffers` + `MoveFileExW`), cierre ordenado fuera de `DllMain` (`WM_CLOSE` + evento `Local\MendozaGracefulShutdown_<pid>` + heartbeat), Watchdog Adaptativo por progreso en `tools/run_test.py`, ABI unificado `0x4D33000Bu`, `-BakePso` frío/caliente (`2 420/2 420` DXIL, `1 836/1 836` PSOs, `0` FAIL), `0` destello verde post-Rockstar, `0` rayas UI.
- **FASE 2 (validada en vivo, `BLOQUEOS_SUPERADOS.md #35`):** `DEVICE_REMOVED 0x887A0001` eliminado (`is_compatible_typeless_view()` para los 22 `*_TYPELESS` en `dx12_descriptors.cpp`), Gate 1 `DEBUG=1` `0/0/0/0` @ `62.1 FPS`, 3D vivo hasta créditos (~06:50).
- **FASE 3 (auditada por `ANTIGRAVITY`, `BLOQUEOS_SUPERADOS.md #36`, `src/shader_dxil/` congelado en `0x4D33000Bu`):**
  - **Bloque 1:** Espejo User SGPRs `MS+PS` (`s[8..15]` + `s[16..31]`) en `dx12_cmdlist_draw.cpp` + fix `w2/w3` en `dx12_slot70.cpp`; dictamen `2560×1440` (`probe_2560_analysis.txt`) demuestra que `DRAW`/`DRAW_IDX` rasterizan (`PSI = 5 529 600` / `32`) mientras `MESH` (`CI=CP=8704 -> PSI=0`) depende de `src/shader_dxil/`.
  - **Bloque 2 (Candados 1–2):** Claves `_S<hash>` (Blend+DS sanitizados), fallbacks `FB_*` sin clave de librería (`0` `FB_`), prohibido guardar librería con `DebugLayer=ON` o `device_lost > 0`, `cache/runtime_pso_variants.bin` (`855` variantes) y `.stamp v=2`; `-BakePso` caliente `0.839 s` pared (`0.30 s` interno, `2 609` PSOs, **`0` FAIL**, **`0` MS FAIL**); `StorePipeline_fail = 0` y `2 815` claves limpias (`347.4 MB`).
  - **Bloque 3:** Eliminada inanición global `proc_priv_mb >= 15360u`, piso `>= 2` workers Fast-Path para `[EN VIVO]` (`verify_frame_004749.png`), gates DXC frío (`>14 500` / `>15 600 MB`, `dxc_us n=0`) y cierre `graceful` rápido (`Goodbye.` en `0.31 s` en `world3d_run_v2`).
  - **Bloque 4:** Retiro irreversible `loading_backdrop_shown_` → `loading_backdrop_retired_ = true` en `dx12_guest_blit.cpp` (`0` reapariciones del telón).
  - **Gate 1 `DEBUG=1` (`gate1_debug_v2`):** `OK (0x00000000)`, `graceful` (`6.42 s`), **`ERROR=0 CORRUPTION=0 WARNING=0 LIVE_OBJECT=0 StorePipeline_fail=0 device_lost=0`**, `62.1 FPS`, Bink2 4K `13.91 s`, `AUDIBLE_START=3`, `RAM = 8 661.1 MB`, `VRAM = 1 793.0 MB`.

## Sistemas Confirmados Funcionando
- **Runtime DX12 nativo y ABI Scarlett (`src/gpu_dx12/`):** Agility SDK `618`, `ID3D12Device10`, `EnhancedBarriers`, DRED 1.2 (one-shot), `DeviceSlot70` con Lazy Promotion + `TEXTURE1D→2D` + deferred release seguro, `Dx12ResourceTracker` O(1)/O(dirty), `Dx12MemoryManager`, `Dx12DescriptorManager` (SM 6.6 bindless + Dynamic Descriptor Ring `[1..65 535]` + alineación RAW 16 B), `Dx12Detile` (`SW_4KB_S v8` `cs_6_6`), `Dx12Swapchain` (SDL3 + ícono nativo `64×64` + `wait_event_pumping_hwnd`) y `PresentX`.
- **Estabilidad de memoria y objetos COM:** `MendozaFenceX` en página `VirtualAlloc(4096)` + `[Dx12WviGuard]`, mitigación silenciosa `blk11a40_guard` (`0` `[VEH-Breakpoint]`), rate-limit de First-Chance exceptions en `launcher_main.cpp` y `VehHandler`, `raw_get_file_attributes_w()` en sondeos centinela.
- **Traductor RDNA2 → IR SSA → HLSL SM 6.6 → DXIL (`src/shader_dxil/`):** `rdna2_decoder`, `rdna2_cfg`, `rdna2_ir`, `rdna2_pso_parser`, `hlsl_emitter`, `hlsl_emitter_mesh`, `isa_cache`, `dxil_compiler` (ABI `0x4D33000Bu`) y `mendoza_dxil_microtest.exe` (`100% PASS`).
- **Compilación de PSOs, Prelaunch y UI (`src/gpu_dx12/` + `tools/`):** `mendoza_shader_precompile.exe` (`--bake-pso` multi-hilo headless), `tools/Mendoza_GTAVI_Prelaunch.ps1`, `Jugar_Mendoza_GTAVI.bat`, `dx12_pso_shared.h`, `ID3D12PipelineLibrary1` (`2 048 MB` cap), `Dx12PrecompileUI` (emblema Art Deco, telón + spinner, popup `-27%`), `Dx12StageInspector` (`F3`/`F4`) y `Dx12RenderPassGraph`.
- **Video, audio, entrada y VFS:** Bink2 4K (`15.0 s`, `0` popup) + filtro multi-instancia (`F2`), audio Windows Spatial + Opus (`xapu.dll`) + `chad.dll` + XMA2 (`AudioTelemetry` verificado post-carga), `MendozaDStorageQueue` (`BCPack` rANS), `XGameSave` (`S_OK` en RAM) e `InputBridge` (`13/13` pasos + `--subtitles`).

## Bloqueos Activos (Resumen — Objetivo de FASE 4 `v0.13-dx12`)
- **P0 3D (`PSI = 0` en Mesh Shaders `2560×1440`):** `src/shader_dxil/hlsl_emitter_mesh.cpp` / `rdna2_ir.cpp` (`v_cmpx_gt_i32_e32` deja `_exec = -1`, `exp prim` sin `storePrimitiveOutput` en DXIL).
- **P0 GPU TDR (`0x887A0006` `DXGI_ERROR_DEVICE_HUNG`):** `world3d_run_v2` `f=4751`, DRED `BreadcrumbNode[7] op[29] = 42 (D3D12_AUTO_BREADCRUMB_OP_DISPATCHMESH)`, `PageFaultVA = 0x0`.
- **P1 Presión RAM en 3D:** `Private RAM pico = 18 030.6 MB` (`> 16 384 MB` por streaming 3D con `dxc_us n=0`).
- **P1 Verificación persistencia post-fix `_S<hash>`:** prueba de 2 arranques consecutivos (`ModeA ~0 s`).
- **P4 Diferidos:** brillo/tonemap PS (Fase 5), persistencia opt-in de `XGameSave`, erradicación raíz UAF `+0x1A4`, modularización de archivos `>950` líneas.
