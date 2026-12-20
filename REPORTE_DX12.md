# Reporte Técnico DirectX 12 Nativo — Mendoza | GTA VI (`v0.11-dx12` — Cierre Pre-3D Validado en Vivo)

**Fecha:** 2026-12-20  
**Hito / Tag:** Cierre verificado **`v0.11-dx12`** (Rondas 1 → 3c.1 validadas en prueba manual en vivo, listas para abrir Ronda 4 — 3D)  
**Hardware de prueba:** AMD Ryzen 7 5700X · NVIDIA GeForce RTX 3070 Ti 8 GB (cap VRAM `7 054 MB`) · 24 GB RAM host (cap emulador `16 384 MB`) · Windows 11 x64  
**Build:** `build-relwithdebinfo` (`C++20`, `0` errores) · DirectX 12 Agility SDK `618` (`D3D12Core.dll 1.618.5.0`) · DXC `1.8.2505.32` (`dxc/dxcompiler.dll` + `dxc/dxil.dll`) · ABIs por etapa `VS/PS/GS=0x4D330008u`, `MS=0x4D330009u`, `CS=0x4D33000Au`  
**Evidencia consolidada:** `BLOQUEOS_SUPERADOS.md` (`#1..#33`) + validación Gate 1 `DEBUG=1` (`0/0` @ `62.1 FPS`), Gate 2B caliente (`ModeA=0`, `-BakePso` `0.26 s`, `RAM=14 958.4 MB`, `VRAM=4 907.0 MB`) y prueba manual en vivo del usuario (`2026-12-20`)

---

## 1. Resumen Evolutivo (M1 → M4 → `stable v0.10-dx12`)

| Etapa | Alcance verificado | Debug Layer / DRED | Shaders / PSOs / Bindless | UI Nativa / Bink2 4K / Mundo 3D | VRAM / RAM pico |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **M1–M2** | Base DX12 Agility SDK `618`, ABI D3D12.X, `DeviceSlot70`, `Dx12ResourceTracker`, detile GPU `SW_4KB_S` (`cs_6_6`) | `DebugLayer: 0/0`<br>`GBV: 0/0` | `detile_sw4kbs` (`cs_6_6`) | Bink2 4K + Audio (`~60 FPS`) | `1 713 MB` VRAM / `5 984 MB` priv |
| **M3–M4 + Rondas 1–9** | Lifter RDNA2→DXIL (`VS`/`PS`/`CS`/`MS`), `ID3D12PipelineLibrary1`, Lazy Promotion (`-4 GB` VRAM/RAM), Xbox VS ABI + `MTBUF` + `RECTLIST` GS, UI nativa visible en `ppResources[0]` | `DebugLayer: 0 err`<br>`DRED: 0` | `kLifterAbiHash=0x4D330007`<br>`InvDesc=0` · `mesh=2` | UI `SELECTOR DE PERFIL (Y)` y `COPYRIGHT`; Bink2 4K en `27.2 s` (`27.1 FPS`) | `1 944 MB` VRAM<br>`6 599 MB` priv |
| **`stable v0.10-dx12` (Rondas 1–13 nocturnas + Cierre Limpio)** | **Bink2 4K tiempo real exacto (`15.00 s`)**, **Alpha Blending RDNA2 (`CB_BLEND0..7_CONTROL`)**, **cruce autónomo Onboarding 13/13 + `XGameSave` + ~85 s carga + 4× Bink2 1440p Art Deco**, **entrada al Mundo 3D real (`f=6840`)**, **6 workers SJF**, **`0` sondas `[TEMP-DIAG-*]`** | **`DebugLayer: 0 err`**<br>**`DRED: 0`**<br>**`device_lost = 0`**<br>**`VEH-Breakpoint = 0`** | **`kLifterAbiHash=0x4D330007`**<br>**`InvDesc = 0`**<br>**3D (R13): `644` DXIL / `425` PSOs (`108` gfx / `310` cs / `92` mesh)**<br>`real/draws: 9.2% → 43.9%` | **Bink2 4K: `15.00 s` (`450/450` @ `54.5–62.0 FPS`)**<br>**3D R12: `f=6 840` (`16.4` avg / `29.6` max FPS), `exec_batch p50 = 59.60 ms` (`-39×`)**<br>**`305 926` `DispatchMesh` · `1 653 655` `ExecuteIndirect`**<br>**Créditos reales + minimapa `(N)`** | **Smoke `DEBUG=1`: `1 849 MB` VRAM / `6 596 MB` priv**<br>**Mundo 3D: `<= 4 853 MB` VRAM / `<= 10 269 MB` priv** |
| **`pre-v0.11-dx12` (Rondas 1–2b + Auditoría Forense)** | **Corte diagonal `BL→TR` eliminado** (`is_rectlist_vs` → GS `G3R2`), **Mesh PSOs desbloqueados** (`early_cs_only` vs stub `q[5]`/`q[13]`), **Lifter `SDWA`+`S_BFM_B32`+`v[1]` PS**, **filtro Bink2 in-world TV (`F2`)**, **`CopyResource` GPU→GPU**, **`rtv_cap=0`/`dsv_cap=0`/`ops_trunc=0`**, **`[RenderPassGraph]`** | **`DebugLayer: 0 err`**<br>**`DRED: 0`**<br>**`device_lost = 0`**<br>**`[TEMP-DIAG-*] = 0`** | **`kLifterAbiHash=0x4D330008`**<br>**`InvDesc = 0`**<br>**`687` DXIL (`914` en caché disco) / `428` PSOs (`115` gfx / `313` cs / `122` mesh, `mesh_stub=0`)**<br>Cola fría pendiente: `comp=1 265` | **Gate 1 `DEBUG=1`: `61.9 FPS`, Bink2 4K `15.00 s`**<br>**`ppResources[0]`: rectángulo completo `3840×1920` (0 corte diagonal)**<br>**Subtítulos 100% limpios sin ghosting**<br>**Corrida continua >11m 25s hasta control jugable de Lucía** | **Gate 1 `DEBUG=1`: `2 248 MB` VRAM / `6 586 MB` priv**<br>**Gate 2 3D: `5 507 MB` VRAM / `10 835 MB` priv** |
| **Ronda 2c–2d (`main`, `2026-12-16`)** | **Verde `(0,207,0)` erradicado (`0` frames)** (`bink_is_artdeco_closing_hold`), **`0` falsos vetos `2560×1440`**, **Fast-Path O(1) aislado (`DISPATCH` real `10.83% → 87.50%`)**, **promoción general 31 VS-only → `cs_6_6` (`0` `cs_hash=0`)**, **4-Stage Pipeline Inspector (`F3`/`F4`, SRV `R32_FLOAT_X8X24_TYPELESS`)**, **RPG `cap=32` + `128` `indirect_probes`** | **`DebugLayer: 0 err, 0 warn`**<br>**`DRED: 0`**<br>**`device_lost = 0`**<br>**`[TEMP-DIAG-*] = 0`** | **`kLifterAbiHash=0x4D330008`**<br>**`InvDesc = 0`**<br>**`1 034` DXIL en disco (`429 cs`, `217 ms`, `239 ps`, `146 vs`, `3 gs`)**<br>**`cs=428`, `mesh=217`, `gfx=180`, `fast=809`** | **Gate 1 `DEBUG=1`: `61.9 FPS`, Bink2 4K `15.0 s`**<br>**Gate 2 3D (`f=5400`): `0` verde, `0` falsos vetos, `ops_trunc=0`**<br>**`Depth`/`GBuf0`/`GBuf1`/`SceneColor`/`Post0`: `non_clear_pct = 0.00%` (bloqueo acotado a R2e)** | **Gate 1 `DEBUG=1`: `1 697 MB` VRAM / `6 658 MB` priv**<br>**Gate 2 3D: `5 135 MB` VRAM / `11 790 MB` priv** |
| **`v0.11-dx12` (Rondas 2e → 3 → 3b → 3c → 3c.1 + Limpieza/Ícono, `2026-12-20`)** | **Precompilador offline DXIL + `--bake-pso` DX12 headless (`0.26 s` caliente, `1 826/1 826` PSO hits, `0` MS FAIL)**, **`ModeA` one-shot (`ENTER=0` en caliente) + `[EN VIVO]` `-27%` asíncrono**, **UI Onboarding (`A8_UNORM` `_A8B1` + `SW_4KB_S v8` + `_TYPELESS` + `TEXTURE1D→2D` + deferred release)**, **brújula HUD Dinámico**, **telón Vice City + spinner**, **DRED one-shot sin spam + bombeo Win32**, **emblema Mendoza "M" × GTA VI (`16..1024 px`) + limpieza `4.37 GiB`** | **`DebugLayer: 0 err, 0 corrupt, 0 warn`**<br>**`Gate 1 DRED: 0`**<br>**`InvDesc = 0`**<br>**`[TEMP-DIAG-*] = 0`** | **ABIs `0x08/09/0A` (`4/4 PASS`)**<br>**`2 415/2 415` DXIL hits**<br>**`1 826/1 826` PSOs en `PipelineLibrary` (`348.2 MB`, cap `2 048 MB`)**<br>**Gate 2B: `lib_hit = 1 294 → 1 358`** | **Gate 1 `DEBUG=1`: `62.1 FPS`, Bink2 4K `15.0 s`, `0` popup**<br>**Gate 2B caliente + prueba manual en vivo: `ModeA=0`, `SavedLib=0`, telón+spinner hasta 3D (`f=6 295`), brújula HUD limpia, prólogo hasta `f=6 311` (`0x887A0001` objetivo R4)** | **Gate 1 `DEBUG=1`: `1 981 MB` VRAM / `8 760.4 MB` priv**<br>**Gate 2B caliente: `4 907.0 MB` VRAM / `14 958.4 MB` priv** |

---

## 2. Bloqueos Superados (Rondas 1–13 → `stable v0.10-dx12`)

1. **Bink2 4K en tiempo real exacto (`75.5 s → 15.00 s`, `450/450` @ `54.5–62.0 FPS`, `ops < 1 ms`):**
   - Validación estricta de descriptores GFX10 V# en `decode_raw_sq_buf_rsrc()` (`dx12_slot70.cpp`), bajando subidas redundantes `s70_vbuf` de `45–64 MB` a `199–265 KB/submit` sin omitir `Dispatch`, `Copy*`, barreras ni fences.
   - Fast-path `O(1)`/`O(dirty)` en `Dx12ResourceTracker` (`dx12_resource_tracker.cpp`) con contadores atómicos y lista de VAs sucios, escalando limpiamente más allá de `6 600+` recursos live.
   - Sondeo escalonado de `XInput` en `input_bridge.cpp` (máximo 1 slot desconectado por frame cada `2 000 ms`, `60 Hz` en slots conectados), reduciendo `xinput_ms` a `0.02–0.12 ms`.
2. **`DXGI_ERROR_INVALID_CALL (0x887A0001)`:**
   - Resuelto alineando a 16 bytes los offsets de buffer RAW en `write_raw_buffer_uav()` y `write_raw_buffer_srv()` (`dx12_descriptors.cpp`), eliminando `device_lost` en transición a carga y 3D (`device_lost = 0`).
3. **Crash `0xC0000005` en `t = 200.3 s` (`MendozaFenceX` con `vtbl[31:0] == 0`):**
   - Resuelto aislando cada `MendozaFenceX` en su propia página `VirtualAlloc(4096)` (`dx12_queue_fence_x.cpp`) más validación `[Dx12WviGuard]` y scratch inline en `MendozaCommandListX` (`0` crashes, `0` AVs).
4. **`[VEH-Breakpoint] ntdll.dll+0x7F3A` (UAF `+0x1A4` con 32 B de `MendozaPipelineStateX+0x10..+0x2F` en bloque `0x11A27`):**
   - **Estado honesto: mitigado silenciosamente, NO erradicado de raíz.** Se conserva el aislamiento de heap para bloques `[0x119C0..0x11A60]` en `src/diagnostics/blk11a40_guard.{h,cpp}` ya sin prefijos ni logs `[TEMP-DIAG-*]`, logrando `0` `[VEH-Breakpoint]` a lo largo de todas las rondas R8–R13 y la validación post-limpieza.
5. **Alpha Blending nativo en UI (eliminación de cajas negras detrás de textos):**
   - Decodificación real de `CB_BLEND0..7_CONTROL` (`+0xD0..+0xEC`) y `CB_TARGET_MASK` (`+0x78`) desde los blobs RDNA2 `0x4005D800` de Scarlett (`dx12_pipeline.cpp`), eliminando las cajas negras opacas detrás de los glifos de Scaleform/Onboarding con `0` errores en `DEBUG=1`.
6. **Aceleración 3D y entrada al Mundo 3D real (`M4`):**
   - `exec_batch` 3D recortado **~39×** (`2 319.77 ms → p50 59.60 ms` / `avg 74.83 ms` en R12).
   - Cruce completo y determinista de Onboarding `13/13` basado en `steady_clock` (`input_bridge.cpp`), guardado `XGameSave` (`S_OK` en RAM), carga de ~85 s del rombo, reproducción de los **4 clips Bink2 `2560×1440` Art Deco** y entrada al mundo 3D vivo: **`f=6 840`**, **`305 926` `DispatchMesh`**, **`1 653 655` `ExecuteIndirect`**, **`2 778 143` `Dispatch`**, **`644` DXIL / `425` PSOs (`92` Mesh PSOs)** (R13: 6 workers SJF + deduplicación de stages + variantes async), créditos iniciales reales + icono de minimapa `(N)`, `VRAM pico <= 4 853 MB` y `InvDesc = 0`.

---

## 3. Diagnóstico Visual y Técnico Exacto (Ronda 2d — `2026-12-16`)

Tras completar Rondas 2c y 2d (`render_pass_graph_f4840.json`, `stage_probe_f4840.json`, `stage_quad_2x2.png` + 5 PNGs de etapas y `128` readbacks GPU de `ExecuteIndirect`):

- **Visibilidad limpia confirmada (`0` diagonal, `0` verde, `0` falsos vetos, `0` ghosting):**
  - Corte diagonal `BL→TR` eliminado (`is_rectlist_vs` → GS `G3R2`, `3840×1920` completo); `PS_6553` validado en DXIL como upscaler 5-tap + blue-noise dither opaco (`blend=False`).
  - Fondo verde `(0,207,0)`/`(0,80,0)` erradicado al 100% (`bink_is_artdeco_closing_hold()` en ventana pausada `BinkPause(1) → BinkClose` de clips Art Deco `2560×1440`; `#3343` `Post0` ya ejecuta `2/2` real en negro puro).
  - `0` falsos vetos en FMVs `2560×1440` (`bink_is_authorized_fullscreen_fmv()`), manteniendo suprimidos los comerciales TV in-world `1920×1088` (`F2`).
- **Compute y Fast-Path DXIL (`87.50%` real, `0` `cs_hash=0`):**
  - El carril Fast-Path O(1) aislado (`2` workers sin work-stealing frío) elevó `DISPATCH` Compute real de **`10.83%` → `87.50%`** (`3 410 / 3 897`) y los `cs` PSOs de **`54` → `428`** (`1 034` DXIL ABI `0x4D330008` en disco).
  - La promoción general de 31 PSOs single-stage `VS-only` usados en `Dispatch()` a `cs_6_6` eliminó el 100% de los dispatches con `cs_hash = 0` (`0 / 3 897`).
  - Fix-forward en `process_job()` / `try_lock(lib_mtx_)` eliminó el stall bajo `D3D12SDKLayers`: Gate 1 `DEBUG=1` cierra con **`61.9 FPS`**, Bink2 4K **`15.0 s`**, **`0` errores y `0` warnings `[D3D12-DEBUG]`**, `VRAM = 1 697 MB`.
- **Estado honesto del cuello de botella 3D (aislado para Ronda 2e):**
  - El nuevo **4-Stage Pipeline Tap & Live Inspector** (`F3`/`F4`, `MENDOZA_STAGE_PROBE=1`, SRV `R32_FLOAT_X8X24_TYPELESS` validado con `0` errores en `DEBUG=1`) demostró con certeza matemática que las 5 etapas (`Depth`, `GBuf0`, `GBuf1`, `SceneColor`, `Post0`) salen en **`non_clear_pct = 0.00%`** (`min=0, max=0, nan=0, inf=0`).
  - Doble causa acotada para Ronda 2e: (1) `88` `DISPATCH_MESH` *directos* reales en `GBuf0` + `8` `DRAW`/`DRAW_INDEXED` directos reales en `SceneColor` (incl. `6 468` vértices) no rasterizan píxeles (auditar estado fijo Reverse-Z/`DepthStencilState`, viewport/scissor/cull, root bindings y prólogo Mesh `USER_SGPR` vs `s[12..14]`); y (2) en `125/128` probes `ExecuteIndirect`, `arg_dwords` llega con `ThreadGroupCountX = 0` (`[0,0,0,0]`/`[0,1,1,0]`).

---

## 4. Validación Post-Limpieza (`stable v0.10-dx12`)

1. **Retiro de sondas temporales (`src/`):** retirados al 100% `[TEMP-DIAG-R13DB]` (`r13db_*` + `%TEMP%\mendoza_r13_db_blobs.csv`), `g_com_id_table[262144]` (`ComIdRecord`, `record_com_object_creation`, `lookup_com_object_by_id`), `[Bink2-OpsDiag]`, `[TEMP-DIAG-R12]` (`r12_flight.h`, `R12GpuPhaseTelemetry`, volcado forense VEH) y prefijos/logs `[TEMP-DIAG-BLK11A40]` (conservando `blk11a40_guard` como mitigación silenciosa). Verificación exhaustiva en `src/`: **`0` coincidencias**.
2. **Build `RelWithDebInfo`:** compilación limpia con **`0` errores** y despliegue de `mendoza_gtavi.dll` (`3 018 752 B`). `kLifterAbiHash = 0x4D330007u` intacto.
3. **Micro-test DXIL (`build-relwithdebinfo/bin/mendoza_dxil_microtest.exe`):** **`4/4 PASS`** (`abi=0x4D330007`, `dxil_signer=true`):
   - `VS (vs_6_6) = 4 960 B`, `PS (ps_6_6) = 4 400 B`, `CS (cs_6_6) = 3 852 B`, `MS (ms_6_6) = 4 152 B` + 4 fallbacks firmados (`VS=2 880 B`, `PS=2 700 B`, `CS=3 376 B`, `MS=3 152 B`).
4. **Corrida de humo `DEBUG=1` (`--press-a --timeout 90`, `90.54 s`):**
   - Estatus: **`OK` (`0x00000000`)**, **`error_count = 0`**, **`0` errores `[D3D12-DEBUG]`** (`14` warnings benignos `id=971` de `PipelineLibrary` miss), **`0` DRED**, **`device_lost = 0`**, **`InvDesc = 0`**, **`0` `[VEH-Breakpoint]`**, **`0` líneas `[TEMP-DIAG-*]`**.
   - Rendimiento: `f=3 720`, **`62.0 FPS`** (`avg_last5 = 62.0`, `max = 62.0`), Bink2 4K **`450/450` en `15.00 s` exactos** (`07:33:24.743 → 07:33:39.740`, `video_rendering_verified = true`, `15/15` hashes distintos).
   - Pipelines y memoria: `dxil_ok = 65`, `dx12_pso = 48` (`gfx = 45`, `cs = 3`, `mesh = 2`, `mesh_stub = 0`), `64 893 / 64 970` draws reales (`99.88%`), `VRAM_total pico = 1 849.0 MB / 7 054 MB`, `Private RAM pico = 6 596.1 MB / 16 384 MB` (`RSS = 2 903.3 MB`, `delta30s = +6.3 MB`).

---

## 5. Siguiente Paso — Ronda 4 (`v0.12-dx12`: Encender 3D Real)

Hoja de ruta completa registrada en `.agent_bridge/plan_ronda4_pendiente.md`:

1. **Herramienta `--audit-3d` (antes de tocar ABIs):** barrido estático de opcodes RDNA2 en fallback sobre `Depth` (`op=45`), `GBuf0` (`op=723`, `0xc2c869457130551a`, `0xaa5d79faa9143dd1`) y `last_pso=0x4A444A01A5C399FD` antes de hacer un único bump global de ABI a `0x4D33000Bu`.
2. **4 Fixes Nucleares 3D + TDR `f=6 311`:** `V_MBCNT_LO/HI` (`lane = sv_gidx & 63u`, prohibido `WaveGetLaneIndex()`), `S_BITCMP0/1` + `S_CMPK_*`, Mesh Shaders de 128 hilos respetando el presupuesto de 32 KB, Indirecto NGG (`[47104/55296, 1, 0, 0]`) + causa raíz de `DEVICE_REMOVED 0x887A0001` en `f=6 311`, más las 4 pistas de logs (`BCPack mode=6`, `ID3D12DeviceX slot 71`, `Dx12ClrDrop` `fmt=86/115`, `Dx12CopySkip` `19→39`) y visor `MENDOZA_FORCE_3D_VIS=1`.
3. **4 detalles visuales menores dentro de Ronda 4:** candado `loading_backdrop_retired_`, rayas verticales blancas (`ps=0x8A9328353D388E99`), destello verde de 1 frame al cerrar logo Rockstar y `TEXTURE3D` LUT para ícono Rockstar en `4. BRILLO`.

---

## 6. Invariantes Intocables (NO Romper en Futuras Sesiones)

- **Dynamic Descriptor Ring en `[1..65 535]`:** obligatorio por `S_AND_B32 s9, s9, 0xC000FFFF` en shaders de RAGE.
- **`local_tbl` anti-Write-Combined:** nunca leer directamente tablas en memoria Write-Combined del Upload Ring.
- **Integridad de GPU durante Bink2:** nunca omitir `Dispatch` (compute), `Copy*`, barreras ni `WriteBufferImmediate`/fences durante la cinemática Bink2 (solo draws gráficos ocultos cuando el overlay fullscreen esté realmente activo y sustituyendo el blit).
- **Memoria del host:** nunca activar Page Heap global (`gflags`) sobre `game_scarlett_master.exe` (riesgo inmediato de OOM).
- **ABI del lifter:** mantener ABIs por etapa `VS/PS/GS=0x4D330008u`, `MS=0x4D330009u`, `CS=0x4D33000Au` intactos hasta el bump único de Ronda 4 (`0x4D33000Bu`, validando `mendoza_dxil_microtest` 100% PASS y regenerando DXIL + `--bake-pso` limpio).

---

## 7. Auditoría de Modularidad (`src/gpu_dx12/` y `src/shader_dxil/` — `v0.10-dx12`)

Recuento real de los `29` archivos `.cpp` tras la limpieza de `v0.10-dx12` (`22/29` bajo `950` líneas):

| Archivo | Líneas | Archivo | Líneas |
| :--- | :---: | :--- | :---: |
| `src/gpu_dx12/dx12_cmdlist_draw.cpp` *(dividir)* | 2 747 | `src/gpu_dx12/dx12_stubs.cpp` | 703 |
| `src/gpu_dx12/dx12_pipeline.cpp` *(dividir)* | 2 025 | `src/gpu_dx12/dx12_framedump.cpp` | 682 |
| `src/shader_dxil/hlsl_emitter.cpp` *(dividir)* | 1 119 | `src/gpu_dx12/dx12_device_x.cpp` | 676 |
| `src/shader_dxil/rdna2_ir.cpp` *(dividir)* | 1 071 | `src/gpu_dx12/dx12_context.cpp` | 671 |
| `src/gpu_dx12/dx12_slot70.cpp` *(revisar)* | 1 057 | `src/gpu_dx12/dx12_objects_x.cpp` | 591 |
| `src/gpu_dx12/dx12_dxgi_x.cpp` *(revisar)* | 1 036 | `src/gpu_dx12/dx12_queue_fence_x.cpp` | 576 |
| `src/gpu_dx12/dx12_bink_overlay.cpp` *(revisar)* | 963 | `src/gpu_dx12/dx12_cmdlist_record.cpp` | 562 |
| `src/gpu_dx12/dx12_memory.cpp` | 907 | `src/shader_dxil/dxil_compiler.cpp` | 404 |
| `src/gpu_dx12/dx12_descriptors.cpp` | 907 | `src/shader_dxil/dxil_translator.cpp` | 332 |
| `src/gpu_dx12/dx12_detile.cpp` | 799 | `src/gpu_dx12/dx12_guest_blit.cpp` | 209 |
| `src/gpu_dx12/dx12_pipeline_cache.cpp` | 794 | `src/shader_dxil/rdna2_cfg.cpp` | 202 |
| `src/gpu_dx12/dx12_swapchain.cpp` | 754 | `src/shader_dxil/hlsl_emitter_mesh.cpp` | 127 |
| `src/gpu_dx12/dx12_resource_tracker.cpp` | 752 | `src/gpu_dx12/d3d12_device_dx12.cpp` | 95 |
| `src/gpu_dx12/dx12_cmdlist_x.cpp` | 740 | `src/gpu_dx12/dx12_init.cpp` | 29 |
| | | `src/gpu_dx12/dx12_command_list.cpp` | 22 |
