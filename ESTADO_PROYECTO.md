# Estado del Proyecto — Mendoza | GTA VI (`pre-v0.11-dx12` — DirectX 12 Nativo)

## Entorno y Especificaciones
- **CPU:** AMD Ryzen 7 5700X (8 núcleos / 16 hilos).
- **GPU:** NVIDIA GeForce RTX 3070 Ti 8 GB (cap estricto VRAM `7 054 MB`, DirectX 12 Agility SDK `618` / `D3D12Core.dll 1.618.5.0`, `ID3D12Device10`, `EnhancedBarriers=TRUE`, DRED 1.2, SM 6.6 `ResourceDescriptorHeap[]`, `MeshShaderTier=10`).
- **RAM:** 24 GB en host (cap emulador `16 384 MB`).
- **Almacenamiento:** SSD.
- **Stack:** Windows 11 x64, C++20, DirectX 12 nativo + DXC (`dxc/dxcompiler.dll` + `dxc/dxil.dll 1.8.2505.32`), SDL3, ImGui DX12, build `RelWithDebInfo` (`0` errores, `kLifterAbiHash = 0x4D330008u`).

## Hito y Alcance Actual (`pre-v0.11-dx12`)
- **Hito verificado:** sobre `stable v0.10-dx12` (corrida continua de 11m 25s hasta el primer control jugable de Lucía `Muévete con [L]` / `Mira alrededor con [R]`), las Rondas 1–2b (`pre-v0.11-dx12`) consolidan:
  - **Corte diagonal `BL→TR` eliminado** en `ppResources[0]` (detección general `is_rectlist_vs` + GS `G3R2` restauran el rectángulo completo `3840×1920`).
  - **Lifter RDNA2→DXIL `kLifterAbiHash = 0x4D330008u`:** `SDWA` general, `S_BFM_B32` y prólogo `v[1]` en Pixel Shader (`mendoza_dxil_microtest` `4/4 PASS`; `914` DXIL cacheados en disco).
  - **Mesh PSOs desbloqueados (`12 → 122`, `mesh_stub = 0`):** corregido descarte `early_cs_only` del stage Mesh `q[13]` ante stubs vacíos `q[5]`, más scheduler 6 workers (`4 Graphics/Mesh + 2 Compute` con work-stealing).
  - **Visibilidad y clears:** discriminador multi-instancia Bink2 (8 handles, `hdr_flags` bit 0 + toggle `F2`) que suprime el secuestro fullscreen de TVs in-world, `CopyResource` GPU→GPU activo (`2 575` copias), `rtv_cap = 0`, `dsv_cap = 0`, `ops_trunc = 0`, subtítulos visualmente 100% limpios sin ghosting, y sonda quirúrgica de 1 frame `[RenderPassGraph]` (`0` overhead desactivada).
- **Estado visual verificado:**
  - **Bink2 4K y Art Deco `2560×1440`:** Bink2 4K `15.00 s` exactos (`61.9 FPS` en Gate 1 `DEBUG=1`); clips Art Deco `2560×1440` (`VI` neón y transiciones) limpios.
  - **UI y subtítulos:** Onboarding 13/13 con Alpha Blending real (`CB_BLEND0..7_CONTROL`); subtítulos de prólogo 100% limpios y legibles sin ghosting ni encime (`004937`, `005220`, `005263`).
  - **Mundo 3D (`ppResources[0]`):** corte diagonal `BL→TR` eliminado (`005008`, `005263`, `005443`); persiste fondo verde `(0,207,0)`/`(0,80,0)` proveniente de `Post0` (`0x1f56bf0000`) y G-Buffer/`SceneColor` vacíos por cola fría DXC (`comp = 1 265`).

## Sistemas Confirmados Funcionando
- **Runtime DX12 nativo y ABI Scarlett (`src/gpu_dx12/`):** Agility SDK `618`, `ID3D12Device10`, `EnhancedBarriers`, DRED 1.2, `DeviceSlot70` con Lazy Promotion y validación estricta GFX10 V# en `decode_raw_sq_buf_rsrc()`, `Dx12ResourceTracker` O(1)/O(dirty) escalando a `6 600+` recursos live, `Dx12MemoryManager`, `Dx12DescriptorManager` (SM 6.6 bindless + Dynamic Descriptor Ring 16-bit `[1..65 535]` + offsets RAW UAV/SRV alineados a 16 B), `Dx12Detile` (`SW_4KB_S` `cs_6_6`), `Dx12Swapchain` y `PresentX` con blit de `ppResources[0]`.
- **Estabilidad de memoria y objetos COM:** `MendozaFenceX` aislado en página `VirtualAlloc(4096)` + `[Dx12WviGuard]`, mitigación silenciosa de aislamiento de heap `0x11A27` (`blk11a40_guard`, `0` `[VEH-Breakpoint]` en R8–R13) y `VehHandler` con minidump con `EXCEPTION_POINTERS*` real.
- **Traductor RDNA2 → IR SSA → HLSL SM 6.6 → DXIL (`src/shader_dxil/`):** `rdna2_decoder` (incl. `SDWA`), `rdna2_cfg`, `rdna2_ir` (`S_BFM_B32`), `rdna2_pso_parser` (`is_rectlist_vs`, clasificación Mesh vs stub), `hlsl_emitter` (`VS`/`PS`/`CS` + `RECTLIST` `gs_6_6` `"G3R2"`, prólogo Pixel `v[1]`), `hlsl_emitter_mesh` (`ms_6_6`), `dxil_compiler` (`kLifterAbiHash = 0x4D330008u`) y `mendoza_dxil_microtest.exe` (`4/4 PASS`).
- **Compilación asíncrona de PSOs y ejecución GPU:** `Dx12PipelineManager` con 6 workers (`4 Graphics/Mesh + 2 Compute` con work-stealing) + deduplicación de stages + variantes async (`dxil_ok=687`, `dx12_pso=428`, `122` Mesh PSOs, `mesh_stub=0`), decodificación RDNA2 de `CB_BLEND0..7_CONTROL` (`+0xD0..+0xEC`), `ID3D12PipelineLibrary1` persistente, `Dx12CommandExecutor` (`Draw`, `Dispatch`, `DispatchMesh`, `ExecuteIndirect`, `CopyResource`/`CopyTextureRegion` GPU→GPU, `kMaxOpsPerCmdList=8192`, cachés intra-submit RTV/DSV, `R8_UINT` sin blend) y `Dx12RenderPassGraph`.
- **Video, audio, entrada y VFS:** Bink2 4K (`15.00 s`) + filtro multi-instancia (8 handles, `F2`) contra TVs in-world + clips Bink2 `2560×1440` Art Deco, audio Windows Spatial + Opus (`xapu.dll`) + `chad.dll` + XMA2, `MendozaDStorageQueue` (`BCPack` rANS), `XGameSave` (`S_OK` en RAM) e `InputBridge` por `steady_clock` (`13/13` pasos + `--subtitles`).

## Métricas Verificadas (`pre-v0.11-dx12`)
- **Gate 1 (`DEBUG=1`, `--press-a --timeout 90`, `90.73 s`):** `OK` (`0x00000000`), `error_count = 0`, **`0` errores `[D3D12-DEBUG]`**, **`0` DRED**, **`device_lost = 0`**, **`InvDesc = 0`**, **`0` líneas `[TEMP-DIAG-*]`**, `f=2 700`, **`61.9 FPS`** (`avg_last5 = 61.94`), Bink2 4K **`15.00 s`** (`t=54.7s→69.7s`, `video_rendering_verified = true`), `dxil_ok = 65`, `dx12_pso = 48`, `VRAM pico = 2 248 MB / 7 054 MB`, `Private RAM pico = 6 586 MB / 16 384 MB`.
- **Gate 2 (`DEBUG=0`, `--onboarding-to-world --subtitles`, `331.23 s`):** `OK` (`0x00000000`), `error_count = 0`, `device_lost = 0`, `InvDesc = 0`, `rtv_cap = 0`, `dsv_cap = 0`, `ops_trunc = 0`, `f=5 460` (`0.7–7.7 FPS`), `dxil_ok = 687` (`914` DXIL ABI `0x4D330008` en caché de disco), `dx12_pso = 428` (`gfx=115`, `cs=313`, `mesh=122`, `mesh_stub=0`, `comp=1 265`), `CopyResource GPU→GPU = 2 575`, `VRAM pico = 5 507 MB / 7 054 MB`, `Private RAM pico = 10 835 MB / 16 384 MB`.

## Bloqueos Activos (Resumen — detalle en `SIGUIENTE_PASO.md`)
- **P1:** Cola fría DXC (`comp = 1 265` pendientes en `f=5400`) impide poblar G-Buffer (`0x1f52d30000`) y `SceneColor` (`0x1c5a2a0000`), verde residual `(0,207,0)`/`(0,80,0)` proveniente de `Post0` (`0x1f56bf0000`, `#3343`) y veto 3D puntual sobre FMVs fullscreen `2560×1440` (`hdr=0x44452`).
- **P2:** `DB_DEPTH_CONTROL` sin localizar de forma inequívoca en blobs RDNA2 `0x4005D800` y costo `wait`/`ops` en `exec_batch` 3D.
- **P3:** Persistencia opcional en disco de `XGameSave` (`save_data`) para acelerar iteraciones 3D sin repetir Onboarding.
- **P4:** Pulido de UI menor (texto pequeño, 2 cuadros en flechas, rayas RGB en `COPYRIGHT`), erradicación raíz del UAF `+0x1A4` (actualmente mitigado silenciosamente), compilación de shaders en 3 fases y modularización de archivos `>950` líneas.
