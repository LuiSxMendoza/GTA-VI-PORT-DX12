# Reporte Técnico DirectX 12 Nativo — Mendoza | GTA VI (`stable v0.10-dx12`)

**Fecha:** 2026-12-14  
**Hito / Tag:** `stable v0.10-dx12`  
**Hardware de prueba:** AMD Ryzen 7 5700X · NVIDIA GeForce RTX 3070 Ti 8 GB (cap VRAM `7 054 MB`) · 24 GB RAM host (cap emulador `16 384 MB`) · Windows 11 x64  
**Build:** `build-relwithdebinfo` (`C++20`, `0` errores, `mendoza_gtavi.dll = 3 018 752 B`) · DirectX 12 Agility SDK `618` (`D3D12Core.dll 1.618.5.0`) · DXC `1.8.2505.32` (`dxc/dxcompiler.dll` + `dxc/dxil.dll`) · `kLifterAbiHash = 0x4D330007u`  
**Evidencia visual consolidada:** [`logs/CONTACTO_NOCTURNO_DX12.png`](logs/CONTACTO_NOCTURNO_DX12.png) (`2560×1440`, `1 637 560 B`)

---

## 1. Resumen Evolutivo (M1 → M4 → `stable v0.10-dx12`)

| Etapa | Alcance verificado | Debug Layer / DRED | Shaders / PSOs / Bindless | UI Nativa / Bink2 4K / Mundo 3D | VRAM / RAM pico |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **M1–M2** | Base DX12 Agility SDK `618`, ABI D3D12.X, `DeviceSlot70`, `Dx12ResourceTracker`, detile GPU `SW_4KB_S` (`cs_6_6`) | `DebugLayer: 0/0`<br>`GBV: 0/0` | `detile_sw4kbs` (`cs_6_6`) | Bink2 4K + Audio (`~60 FPS`) | `1 713 MB` VRAM / `5 984 MB` priv |
| **M3–M4 + Rondas 1–9** | Lifter RDNA2→DXIL (`VS`/`PS`/`CS`/`MS`), `ID3D12PipelineLibrary1`, Lazy Promotion (`-4 GB` VRAM/RAM), Xbox VS ABI + `MTBUF` + `RECTLIST` GS, UI nativa visible en `ppResources[0]` | `DebugLayer: 0 err`<br>`DRED: 0` | `kLifterAbiHash=0x4D330007`<br>`InvDesc=0` · `mesh=2` | UI `SELECTOR DE PERFIL (Y)` y `COPYRIGHT`; Bink2 4K en `27.2 s` (`27.1 FPS`) | `1 944 MB` VRAM<br>`6 599 MB` priv |
| **`stable v0.10-dx12` (Rondas 1–13 nocturnas + Cierre Limpio)** | **Bink2 4K tiempo real exacto (`15.00 s`)**, **Alpha Blending RDNA2 (`CB_BLEND0..7_CONTROL`)**, **cruce autónomo Onboarding 13/13 + `XGameSave` + ~85 s carga + 4× Bink2 1440p Art Deco**, **entrada al Mundo 3D real (`f=6840`)**, **6 workers SJF**, **`0` sondas `[TEMP-DIAG-*]`** | **`DebugLayer: 0 err`**<br>**`DRED: 0`**<br>**`device_lost = 0`**<br>**`VEH-Breakpoint = 0`** | **`kLifterAbiHash=0x4D330007`**<br>**`InvDesc = 0`**<br>**3D (R13): `644` DXIL / `425` PSOs (`108` gfx / `310` cs / `92` mesh)**<br>`real/draws: 9.2% → 43.9%` | **Bink2 4K: `15.00 s` (`450/450` @ `54.5–62.0 FPS`)**<br>**3D R12: `f=6 840` (`16.4` avg / `29.6` max FPS), `exec_batch p50 = 59.60 ms` (`-39×`)**<br>**`305 926` `DispatchMesh` · `1 653 655` `ExecuteIndirect`**<br>**Créditos reales + minimapa `(N)`** | **Smoke `DEBUG=1`: `1 849 MB` VRAM / `6 596 MB` priv**<br>**Mundo 3D: `<= 4 853 MB` VRAM / `<= 10 269 MB` priv** |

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

## 3. Diagnóstico Visual Exacto (`stable v0.10-dx12`)

Para evitar cualquier falsa interpretación en sesiones futuras, el estado visual verificado es:

- **Mundo 3D R12 (`r12_world3d.png`, `90.8%` fallback, `16.4 FPS`):** créditos iniciales reales y minimapa `(N)` renderizados limpios y legibles sobre fondo verde sólido `RGB(0, 231, 0)`.
- **Mundo 3D R13 (`r13_world3d.png`, `43.9%` shaders reales, `4.4 FPS`):** el texto de los créditos sigue **recto/horizontal**, pero un **triángulo negro gigante diagonal fullscreen** corta la mitad superior izquierda de la pantalla y se observan **dos capas de texto encimadas** sobre el fondo `RGB(0, 231, 0)`. Además, el tiempo por frame sube a `wait ≈ 100 ms` (GPU) + `ops ≈ 160 ms` (CPU) al ejecutar el 43.9% de los draws con shaders reales.
- **UI con Alpha Blending (`r11_ui_blend.png`):** títulos y botones principales limpios sin cajas negras; persisten ruido de muestreo en texto pequeño, 2 cuadros negros en flechas direccionales y rayas diagonales RGB en la pantalla `COPYRIGHT`.
- **Depth/Stencil en blobs RDNA2:** la ruta estándar `D3D12_GRAPHICS_PIPELINE_STATE_DESC` activa profundidad correctamente (`3` PSOs `dsv_fmt=20`), pero el análisis de `1 057` filas de blobs RDNA2 `0x4005D800` no arrojó un offset inequívoco para `DB_DEPTH_CONTROL`, por lo que `has_ds_desc` permanece en `false` para blobs sin adivinar.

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

## 5. Siguiente Paso Recomendado (`v0.11-dx12`)

1. **Fondo verde `RGB(0, 231, 0)` + triángulo negro diagonal fullscreen de R13 + costo `wait`/`ops`:** auditar el pase fullscreen (`RECTLIST`, `CullMode`, composición YUV o RT destino) que produce el fondo verde y el triángulo negro diagonal al subir shaders reales a `43.9%`, y reducir `wait`/`ops` en 3D.
2. **`DB_DEPTH_CONTROL` en blobs RDNA2 `0x4005D800`:** identificar con precisión el registro/offset de Depth/Stencil en blobs Scarlett (p. ej. cruzando contra PSOs conocidos de sombra/Z-prepass) para activar profundidad 3D real.
3. **Persistencia opcional de `XGameSave` (`save_data`):** guardar y recargar en disco el contenedor `SettingsProfileSettings` (opt-in) para saltar Onboarding en iteraciones de desarrollo 3D.
4. **Pulido UI, compilación en 3 fases y modularidad:** corregir texto pequeño UI / 2 cuadros en flechas / rayas RGB en `COPYRIGHT`, erradicar de raíz el UAF `+0x1A4`, implementar la compilación de shaders en 3 fases y dividir los archivos `>950` líneas (`dx12_cmdlist_draw.cpp`, `dx12_pipeline.cpp`, `hlsl_emitter.cpp`, `rdna2_ir.cpp`, más los recién excedidos `dx12_slot70.cpp`, `dx12_dxgi_x.cpp` y `dx12_bink_overlay.cpp`).

---

## 6. Invariantes Intocables (NO Romper en Futuras Sesiones)

- **Dynamic Descriptor Ring en `[1..65 535]`:** obligatorio por `S_AND_B32 s9, s9, 0xC000FFFF` en shaders de RAGE.
- **`local_tbl` anti-Write-Combined:** nunca leer directamente tablas en memoria Write-Combined del Upload Ring.
- **Integridad de GPU durante Bink2:** nunca omitir `Dispatch` (compute), `Copy*`, barreras ni `WriteBufferImmediate`/fences durante la cinemática Bink2 (solo draws gráficos ocultos cuando `!guest_blitted`).
- **Memoria del host:** nunca activar Page Heap global (`gflags`) sobre `game_scarlett_master.exe` (riesgo inmediato de OOM).
- **ABI del lifter:** mantener `kLifterAbiHash = 0x4D330007u` intacto salvo cambio intencional en `src/shader_dxil/` (en cuyo caso validar `mendoza_dxil_microtest` `4/4 PASS` y regenerar caché limpio).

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
