# Sesión Actual — Cierre `stable v0.10-dx12` y Arranque Limpio `v0.11-dx12`
Compactaciones: 3/4 | Última actualización: 07:38 | Fase activa: **CIERRE `stable v0.10-dx12` — Listo para ciclo `v0.11-dx12`**

## 1. Fases
- [x] **Rondas 1–5 (Estabilidad y Bink2 4K):** VEH con stack walk + símbolos + `.dmp` (cap 2), `XInput` escalonado, `InputBridge` por `steady_clock` (13/13 + `XGameSave` `S_OK`), validación GFX10 V# (`s70_vbuf` `45–64 MB → 199–265 KB/submit`), Bink2 4K **`15.05 s → 15.00 s`** (`450/450` @ `54.5–62.0 FPS`).
- [x] **Rondas 6–11 (Fijación de estabilidad y Alpha Blending UI):** `Dx12ResourceTracker` O(1)/O(dirty) (`6 600+` live), mitigación silenciosa heap `0x11A27` (`0` `[VEH-Breakpoint]` en R8–R13), alineación 16 B en RAW UAV/SRV (`0x887A0001` resuelto), `MendozaFenceX` en página `VirtualAlloc(4096)` + `[Dx12WviGuard]` (`0xC0000005` `t=200.3 s` resuelto), y Alpha Blending RDNA2 (`CB_BLEND0..7_CONTROL` `+0xD0..+0xEC` en blobs `0x4005D800`, cajas negras eliminadas).
- [x] **Rondas 12–13 (Entrada al Mundo 3D real M4):** `exec_batch` 3D recortado ~39× (`2 319.77 ms → p50 59.60 ms`), cruce de 4× Bink2 `2560×1440` Art Deco hacia mundo 3D (`f=6 840`, `305 926` `DispatchMesh`, `1 653 655` `ExecuteIndirect`, créditos reales + minimapa `(N)`), y 6 workers SJF + dedupe de stages + variantes async (`644` DXIL / `425` PSOs / `92` Mesh PSOs, `real/draws` `9.2% → 43.9%`, `VRAM <= 4.85 GB`, `InvDesc = 0`).
- [x] **Cierre Limpio `stable v0.10-dx12`:** 100% sondas `[TEMP-DIAG-*]`, `g_com_id_table[262144]` y `[Bink2-OpsDiag]` retiradas (`0` coincidencias en `src/`), `blk11a40_guard` conservado silencioso, build `RelWithDebInfo` (`0` err), `mendoza_dxil_microtest` `4/4 PASS` (`abi=0x4D330007`), smoke `DEBUG=1` `90.54 s` (`62.0 FPS`, Bink2 `15.00 s`, `0` err `[D3D12-DEBUG]`, `0` DRED, `device_lost=0`, `InvDesc=0`), [`logs/CONTACTO_NOCTURNO_DX12.png`](logs/CONTACTO_NOCTURNO_DX12.png) generado y docs actualizados.
- [ ] **PRÓXIMO CICLO (`v0.11-dx12`):** Fondo verde `RGB(0, 231, 0)` + triángulo negro diagonal fullscreen de R13 + `DB_DEPTH_CONTROL` + `XGameSave` en disco + pulido UI y modularización.

## 2. Diagnóstico Vivo
- **Bloqueos abiertos para `v0.11-dx12`:**
  - **P1 — Fondo verde `RGB(0, 231, 0)` + triángulo negro diagonal fullscreen R13 + costo `wait`/`ops` en 3D:** en R12 (`90.8%` fallback) los créditos + minimapa `(N)` salen limpios sobre fondo verde sólido `RGB(0, 231, 0)`; en R13 (`43.9%` shaders reales) el texto sigue recto/horizontal pero un triángulo negro gigante diagonal fullscreen corta la mitad superior izquierda y aparecen dos capas de texto encimadas sobre `RGB(0, 231, 0)`, con caída de `16.4 → 4.4 FPS` (`wait ≈ 100 ms` GPU + `ops ≈ 160 ms` CPU).
  - **P2 — `DB_DEPTH_CONTROL` en blobs RDNA2 `0x4005D800`:** análisis de `1 057` filas sin offset inequívoco → `has_ds_desc = false` para blobs (la ruta `GRAPHICS_PIPELINE_STATE_DESC` estándar sí activa profundidad con `3` PSOs `dsv_fmt=20`).
  - **P3 — Persistencia opcional en disco de `XGameSave` (`save_data`):** actualmente devuelve `S_OK` solo en RAM; persistirlo (opt-in) evitará repetir Onboarding en pruebas 3D.
  - **P4 — Pulido UI / UAF raíz / 3 fases / modularidad:** ruido de muestreo en texto pequeño UI, 2 cuadros negros en flechas, rayas diagonales RGB en `COPYRIGHT`; UAF `+0x1A4` (32 B de `MendozaPipelineStateX+0x10..+0x2F` en bloque `0x11A27`) está **mitigado silenciosamente** vía `blk11a40_guard` (`0` crashes R8–R13) pero no erradicado de raíz; compilación de shaders en 3 fases y división de archivos `>950` líneas.
- **Confirmado (causa raíz resuelta en `v0.10-dx12`):**
  - `dx12_slot70.cpp`:`decode_raw_sq_buf_rsrc` (V# GFX10) + `dx12_resource_tracker.cpp` O(1)/O(dirty) + `input_bridge.cpp` (`XInput` escalonado) → `PARCHADO` (Bink2 4K `15.00 s` exactos).
  - `dx12_descriptors.cpp`:`write_raw_buffer_uav/srv` alineación 16 B → `PARCHADO` (`0x887A0001` resuelto).
  - `dx12_queue_fence_x.cpp`:`create_mendoza_fence_x` página `VirtualAlloc(4096)` + `[Dx12WviGuard]` → `PARCHADO` (`0xC0000005` en `t=200.3 s` resuelto).
  - `dx12_pipeline.cpp`: decodificación RDNA2 `CB_BLEND0..7_CONTROL` (`+0xD0..+0xEC`) + 6 workers SJF + dedupe de stages + variantes async → `PARCHADO`.
- **Invariantes intocables para la próxima sesión:**
  - Dynamic Descriptor Ring dentro de **`[1..65 535]`** (inmune a `S_AND_B32 s9, s9, 0xC000FFFF`).
  - **`local_tbl`** obligatorio para evitar lecturas Write-Combined del Upload Ring.
  - **NO omitir** `Dispatch`, `Copy*`, barreras ni `WriteBufferImmediate`/fences durante Bink2.
  - **NO activar** Page Heap global (`gflags`) sobre `game_scarlett_master.exe`.
  - Mantener **`kLifterAbiHash = 0x4D330007u`** salvo cambio intencional del lifter (validar `mendoza_dxil_microtest` `4/4 PASS` y regenerar caché limpio).

## 3. Cambios en el Árbol y Sondas
- **Estado del árbol (`v0.10-dx12`):** limpio, compilando (`build-relwithdebinfo`, `0` errores), `mendoza_gtavi.dll` (`3 018 752 B`) desplegada, `.agent_bridge/turno.txt = USUARIO`.
- **`src/shader_dxil/` intacto** (`kLifterAbiHash = 0x4D330007u`).
- **Excepción de estabilidad activa (silenciosa):** `src/diagnostics/blk11a40_guard.{h,cpp}` (aislamiento de bloques `[0x119C0..0x11A60]`, sin logs ni etiquetas `TEMP-DIAG`).
- **Sondas `[TEMP-DIAG-*]` activas:** **Ninguna (`0` coincidencias en `src/`)**.

## 4. Siguiente Acción Inmediata (Arranque `v0.11-dx12`)
1. Capturar un FrameDump / inspección de pases del frame 3D con shaders reales (`r13`) para aislar (a) qué pase deja el fondo verde sólido `RGB(0, 231, 0)` (YUV vs RT destino/clear/compositor), (b) qué draw/PSO genera el triángulo negro gigante diagonal fullscreen (`RECTLIST`, `CullMode` o constantes VS) y (c) qué provoca las dos capas de texto encimadas.
2. Perfilar el desglose de `wait`/`ops` en 3D una vez corregida la geometría degenerada fullscreen, y abordar `DB_DEPTH_CONTROL` en blobs RDNA2 `0x4005D800`.

## 5. Bitácora Condensada (máx. 10 hitos)
1. **R1–R3:** VEH con stack/símbolos/`.dmp`, `XInput` escalonado (`39.0 → 18.73 s`), `InputBridge` `steady_clock` (`13/13` + `XGameSave` `S_OK`).
2. **R4:** Validación GFX10 V# en `decode_raw_sq_buf_rsrc()` (`s70_vbuf` `45–64 MB → 199–265 KB/submit`) → Bink2 4K **`15.05 s`** en tiempo real.
3. **R6–R8:** `Dx12ResourceTracker` O(1)/O(dirty) (`6 600+` live) y aislamiento de heap `0x11A27` (`0` `[VEH-Breakpoint]` desde R8).
4. **R10:** Fix `DXGI_ERROR_INVALID_CALL (0x887A0001)` alineando a 16 B `write_raw_buffer_uav/srv()` → `device_lost = 0`.
5. **R11:** `MendozaFenceX` en página `VirtualAlloc(4096)` (0 crashes `0xC0000005`) + Alpha Blending RDNA2 `CB_BLEND0..7_CONTROL` (UI sin cajas negras).
6. **R12:** `exec_batch` 3D `-39×` (`2 319.77 → 59.60 ms` p50), 4× Bink2 `1440p` Art Deco y entrada a 3D (`f=6 840`, `305k+` `DispatchMesh`, `1.65M+` `ExecuteIndirect`, créditos + minimapa `(N)`).
7. **R13:** 6 workers SJF + dedupe de stages + variantes async → `644` DXIL / `425` PSOs (`92` Mesh), `real/draws 43.9%`, Bink2 `15.00 s`, `VRAM 4 731 MB`.
8. **07:32 — Cierre Limpio `v0.10-dx12`:** retiradas al 100% todas las sondas (`0` hits `TEMP-DIAG`), `RelWithDebInfo` `0` err, `mendoza_dxil_microtest` `4/4 PASS` (`abi=0x4D330007`).
9. **07:34 — Smoke `DEBUG=1` post-limpieza (`90.54 s`):** `OK`, `62.0 FPS`, Bink2 `15.00 s`, `0` err `[D3D12-DEBUG]`, `0` DRED, `device_lost=0`, `InvDesc=0`, `VRAM 1 849 MB`, `Priv 6 596 MB`.
10. **07:38 — Evidencia y documentación:** generado [`logs/CONTACTO_NOCTURNO_DX12.png`](logs/CONTACTO_NOCTURNO_DX12.png) (`2560×1440`), borrados `37` temporales y actualizados todos los `.md` previos al tag `v0.10-dx12`.
