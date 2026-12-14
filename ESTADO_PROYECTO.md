# Estado del Proyecto — Mendoza | GTA VI (`stable v0.10-dx12` — DirectX 12 Nativo)

## Entorno y Especificaciones
- **CPU:** AMD Ryzen 7 5700X (8 núcleos / 16 hilos).
- **GPU:** NVIDIA GeForce RTX 3070 Ti 8 GB (cap estricto VRAM `7 054 MB`, DirectX 12 Agility SDK `618` / `D3D12Core.dll 1.618.5.0`, `ID3D12Device10`, `EnhancedBarriers=TRUE`, DRED 1.2, SM 6.6 `ResourceDescriptorHeap[]`, `MeshShaderTier=10`).
- **RAM:** 24 GB en host (cap emulador `16 384 MB`).
- **Almacenamiento:** SSD.
- **Stack:** Windows 11 x64, C++20, DirectX 12 nativo + DXC (`dxc/dxcompiler.dll` + `dxc/dxil.dll 1.8.2505.32`), SDL3, ImGui DX12, build `RelWithDebInfo` (`0` errores, `kLifterAbiHash = 0x4D330007u`).

## Hito y Alcance Actual (`stable v0.10-dx12`)
- **Hito verificado:** **Bink2 4K en tiempo real exacto (`15.00 s`, `450/450` @ `54.5–62.0 FPS`)**, **Alpha Blending nativo RDNA2 en UI** (`CB_BLEND0..7_CONTROL`), **cruce autónomo completo de Onboarding 13/13 + `XGameSave` (`S_OK` en RAM) + carga ~85 s + 4 cinemáticas Bink2 `2560×1440` Art Deco**, y **entrada al mundo 3D real (`M4`)** con créditos iniciales reales e icono de minimapa `(N)` sobre `ppResources[0]`, **`0` errores `[D3D12-DEBUG]` / `0` DRED / `device_lost = 0` / `InvDesc = 0`** y `0` sondas `[TEMP-DIAG-*]` en `src/`.
- **Evidencia visual consolidada:** [`logs/CONTACTO_NOCTURNO_DX12.png`](logs/CONTACTO_NOCTURNO_DX12.png) (`2560×1440`, mosaico 2×2 con Bink2 4K `15.00 s`, UI con Alpha Blending RDNA2, Mundo 3D `f=6840` y tarjeta de métricas reales de `v0.10-dx12`).
- **Estado visual verificado (sin regresiones ni confusiones):**
  - **UI (`r11_ui_blend.png`):** textos principales y botones limpios sin cajas negras detrás de glifos; persiste ruido de muestreo en texto pequeño, 2 cuadros negros en flechas y rayas diagonales RGB en `COPYRIGHT`.
  - **Mundo 3D R12 (`r12_world3d.png`, `90.8%` fallback):** créditos iniciales reales y minimapa `(N)` limpios sobre fondo verde sólido `RGB(0, 231, 0)`.
  - **Mundo 3D R13 (`r13_world3d.png`, `43.9%` shaders reales):** el texto de los créditos sigue recto/horizontal, pero un triángulo negro gigante diagonal fullscreen corta la mitad superior izquierda de la pantalla y aparecen dos capas de texto encimadas sobre el fondo `RGB(0, 231, 0)`.

## Sistemas Confirmados Funcionando
- **Runtime DX12 nativo y ABI Scarlett (`src/gpu_dx12/`):** Agility SDK `618`, `ID3D12Device10`, `EnhancedBarriers`, DRED 1.2, `DeviceSlot70` con Lazy Promotion y validación estricta GFX10 V# en `decode_raw_sq_buf_rsrc()`, `Dx12ResourceTracker` O(1)/O(dirty) escalando a `6 600+` recursos live, `Dx12MemoryManager`, `Dx12DescriptorManager` (SM 6.6 bindless + Dynamic Descriptor Ring 16-bit `[1..65 535]` + offsets RAW UAV/SRV alineados a 16 B), `Dx12Detile` (`SW_4KB_S` `cs_6_6`), `Dx12Swapchain` y `PresentX` con blit de `ppResources[0]`.
- **Estabilidad de memoria y objetos COM:** `MendozaFenceX` aislado en página `VirtualAlloc(4096)` + `[Dx12WviGuard]`, mitigación silenciosa de aislamiento de heap `0x11A27` (`blk11a40_guard`, `0` `[VEH-Breakpoint]` en R8–R13) y `VehHandler` con minidump con `EXCEPTION_POINTERS*` real.
- **Traductor RDNA2 → IR SSA → HLSL SM 6.6 → DXIL (`src/shader_dxil/`):** `rdna2_decoder`, `rdna2_cfg`, `rdna2_ir`, `hlsl_emitter` (`VS`/`PS`/`CS` + `RECTLIST` `gs_6_6`), `hlsl_emitter_mesh` (`ms_6_6`), `dxil_compiler` (`kLifterAbiHash = 0x4D330007u`) y `mendoza_dxil_microtest.exe` (`4/4 PASS`: `VS=4 960 B`, `PS=4 400 B`, `CS=3 852 B`, `MS=4 152 B` + 4 fallbacks firmados).
- **Compilación asíncrona de PSOs y ejecución GPU:** `Dx12PipelineManager` con 6 workers SJF + deduplicación de stages + variantes async (`dxil_ok=644`, `dx12_pso=425`, `92` Mesh PSOs en 3D), decodificación RDNA2 de `CB_BLEND0..7_CONTROL` (`+0xD0..+0xEC`) desde blobs `0x4005D800`, `ID3D12PipelineLibrary1` persistente y `Dx12CommandExecutor` (`Draw`, `Dispatch`, `DispatchMesh`, `ExecuteIndirect`, `local_tbl` anti-WC, `UploadedVbRange`, `ib_cache`).
- **Video, audio, entrada y VFS:** Bink2 4K (`15.00 s`) + 4 clips Bink2 `2560×1440` Art Deco, audio Windows Spatial + Opus (`xapu.dll`) + `chad.dll` + XMA2, `MendozaDStorageQueue` (`BCPack` rANS), `XGameSave` (`S_OK` en RAM) e `InputBridge` por `steady_clock` (`13/13` pasos + sondeo escalonado de `XInput`).

## Métricas Verificadas (`stable v0.10-dx12`)
- **Bink2 4K en tiempo real (`DEBUG=0` y `DEBUG=1`):** **`15.00 s`** exactos (`450/450` @ `54.5–62.0 FPS`, `ops < 1 ms`, `video_rendering_verified = true`, `0` drops).
- **Mundo 3D R12 (`DEBUG=0`, `--onboarding-to-world --timeout 300`):** `f=6 840` (`16.4 FPS` avg / `29.6` max), `exec_batch` 3D `p50 = 59.60 ms` (`-39×` vs `2 319.77 ms`), `305 926` `DispatchMesh`, `1 653 655` `ExecuteIndirect`, `2 778 143` `Dispatch`, `VRAM pico <= 4 853 MB / 7 054 MB`, `Private RAM pico <= 10 269 MB / 16 384 MB`, `InvDesc = 0`, `device_lost = 0`.
- **Compilación 3D R13 (`DEBUG=0`, 300 s):** `dxil_ok = 644` (`+6×`), `dx12_pso = 425` (`108` gfx / `310` cs / `92` mesh), `real/draws = 43.9%` (`+4.8×`), `VRAM pico = 4 731 MB`, `Private RAM pico = 10 123 MB`.
- **Smoke Post-Limpieza (`DEBUG=1`, `--press-a --timeout 90`, `90.54 s`):** `OK` (`0x00000000`), `error_count = 0`, **`0` errores `[D3D12-DEBUG]`**, **`0` DRED**, **`device_lost = 0`**, **`InvDesc = 0`**, **`0` `[VEH-Breakpoint]`**, **`0` líneas `[TEMP-DIAG-*]`**, `f=3 720`, **`62.0 FPS`** (`avg_last5 = 62.0`), Bink2 4K **`15.00 s`**, `dxil_ok = 65`, `dx12_pso = 48` (`mesh = 2`, `mesh_stub = 0`), `VRAM_total pico = 1 849.0 MB / 7 054 MB`, `Private RAM pico = 6 596.1 MB / 16 384 MB` (`RSS = 2 903.3 MB`, `delta30s = +6.3 MB`).

## Bloqueos Activos (Resumen — detalle en `SIGUIENTE_PASO.md`)
- **P1:** Fondo verde sólido `RGB(0, 231, 0)` + triángulo negro diagonal fullscreen de R13 (`43.9%` shaders reales) y costo `wait`/`ops` en 3D.
- **P2:** `DB_DEPTH_CONTROL` sin localizar de forma inequívoca en blobs RDNA2 `0x4005D800` (Depth/Stencil 3D aún desactivado en ruta de blobs).
- **P3:** Persistencia opcional en disco de `XGameSave` (`save_data`) para acelerar iteraciones 3D sin repetir Onboarding.
- **P4:** Pulido de UI menor (texto pequeño, 2 cuadros en flechas, rayas RGB en `COPYRIGHT`), erradicación raíz del UAF `+0x1A4` (actualmente mitigado silenciosamente), compilación de shaders en 3 fases y modularización de archivos `>950` líneas.
