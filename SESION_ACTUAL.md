# Sesión Actual — Ronda 2d Integrada (`v0.11-dx12`)
Compactaciones: 2/4 | Ciclo: 10 | Última actualización: 14:30 | Fase activa: **RONDA 2d — CERRADA (Esperando auditoría `ANTIGRAVITY` / Ronda 2e)**

## 1. Fases
- [x] **Rondas 1–2c (`v0.11-dx12`):** Base verificada en `ESTADO_PROYECTO.md` (`kLifterAbiHash = 0x4D330008u`, `0` verde `(0,207,0)`, `0` falsos vetos `2560×1440`, Gate 1 `62.0 FPS` / `15.0 s`).
- [x] **Ronda 2d Bloques 1–4:** Fast-Path 2 workers aislados sin work-stealing frío, promoción general VS-only a `cs_6_6` (`31` PSOs), Stage Inspector `F3`/`F4` (`DEBUG=1` `0` errores), `RenderPassGraph` `rt_samples=32` (`present_src_va`) + `indirect_probes=128` (`96` en `GBuf0`), `kMaxOpsPerCmdList=32768u` (`ops_trunc=0`).
- [x] **Ronda 2d Bloque 5 (Validación Final sobre Binario Único):** Microtest `4/4 PASS` (`abi=0x4D330008`), Stage Inspector `DEBUG=1` `0` errores, Gate 1 `DEBUG=1` (`90.68 s`, `61.9 FPS`, Bink2 4K `15.0 s`, `0` errors/warnings, `VRAM=1697 MB`) y Gate 2 `DEBUG=0` (`360.80 s`, `DISPATCH` real `87.50%`, `cs_hash=0x0` = `0`, Bloque 2 `100%` real, `ind_gbuf0=84/96`, `VRAM=5135 MB`, `RAM=11790 MB`).
- [ ] **Ronda 2e (Pendiente de orden `ANTIGRAVITY`):** Trazar y corregir el llenado en cero de `arg_dwords` (`[0,0,0,0]` / `[0,1,1,0]`) en los buffers de argumentos `ExecuteIndirect` de `GBuf0` y `Depth`.

## 2. Diagnóstico Vivo
- **Bloqueos abiertos:** Pantalla negra 3D en mundo abierto (causa raíz acotada para Ronda 2e: `indirect_probes` en `GBuf0` `0x1f52d30000` y `Depth` muestran `gpu_count=1` en `84/96` + `32/32`, pero `arg_dwords=[0,0,0,0]` en 113 probes GPU y `[0,1,1,0]` en 12 CPU -> `ThreadGroupCountX=0`, dejando `Depth`/`GBuf0`/`GBuf1`/`SceneColor`/`Post0` en `non_clear_pct=0.00%`).
- **Confirmado (causa raíz):**
  - Fast-Path aislado + promoción general `VS-only -> cs_6_6` + fix-forward `process_job`/`try_lock` bajo `D3D12SDKLayers` -> `PARCHADO` y validado en Gate 1 `DEBUG=1` y Gate 2 `DEBUG=0`.
  - `dx12_render_pass_graph.cpp` (`detected_gbuf0_va` estricto sobre MRT `num_rtvs>=2`) -> `PARCHADO` y validado (`gbuf0_va=0x1f52d30000`, `ind_gbuf0=84/96`).
- **Hipótesis activas (para Ronda 2e):** Algún Compute shader productor de indirect-args escribe a otro offset/recurso o pierde bind UAV/root-descriptor/barrera al poblar `D3D12_DISPATCH_MESH_ARGUMENTS`.
- **Descartado (NO reabrir):** `kLifterAbiHash = 0x4D330008u` intacto; `0` NaN/Inf; `0` `DISPATCH` con `cs_hash=0x0`.

## 3. Cambios en el Árbol y Sondas
- **Archivos modificados/creados (sin commit, compilados y desplegados en `.\mendoza_gtavi.dll`):** `CMakeLists.txt`, `src/gpu_dx12/dx12_stage_inspector.{h,cpp}`, `src/gpu_dx12/dx12_pipeline.{h,cpp}`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `src/gpu_dx12/dx12_render_pass_graph.{h,cpp}`, `src/gpu_dx12/dx12_cmdlist_record.h`, `src/gpu_dx12/dx12_cmdlist_draw.{h,cpp}`, `src/gpu_dx12/dx12_bink_overlay.cpp`, `src/gpu_dx12/dx12_guest_blit.cpp`, `src/gpu_dx12/dx12_queue_fence_x.cpp`, `src/gpu_dx12/d3d12_device_dx12.cpp`, `src/audio/xaudio2_shim.cpp`.
- **Sondas `[TEMP-DIAG-*]` activas:** Ninguna (`0` en `src/`).

## 4. Siguiente Acción Inmediata
1. `BLOQUEOS_SUPERADOS.md` reconstruido y blindado (25 entradas cronológicas `M1 → Ronda 2d` + regla permanente *append-only* obligatoria en todo cierre de ronda y todo `git commit`/`git push`).
2. Pausa esperando validación del usuario antes del `git push` o de redactar `.agent_bridge/orden_antigravity.md` de Ronda 2e (incluyendo verificación obligatoria de `BLOQUEOS_SUPERADOS.md`).

## 5. Bitácora Condensada (máx. 10 hitos)
1. **11:36 — Stage Inspector `DEBUG=1` (`17.65 s`):** `OK`, `0` D3D12 errors, `stage_probe_debug_f45.json` archivado.
2. **13:58–14:15 — Fix-forward Gate 1 `DEBUG=1`:** Eliminado stall `27.7–30+ s` en `lib_mtx_` / `LoadComputePipeline` bajo `D3D12SDKLayers` (`process_job` sin prebuild especulativo bajo `debug_layer_on`/`>=256 KB` + `try_lock` en ejecutor).
3. **14:19 — Gate 1 `DEBUG=1` binario final (`90.68 s`) PASS:** `f=3360`, `61.9 FPS`, Bink2 4K `15.0 s`, `video_rendering_verified=true`, `0` D3D12 errors/warnings, `VRAM=1697 MB`.
4. **14:26 — Gate 2 `DEBUG=0` binario final (`360.80 s`) PASS:** `f=5400`, `0` errores, `ops_trunc=0`, `DISPATCH` real `87.50%` (`3410/3897`), `cs_hash=0x0` = `0`, Bloque 2 `100%` real (`405/405` + `227/227`), `rt_samples=32`, `ind_gbuf0=84/96` (`arg_dwords` en cero aislado para R2e), `VRAM=5135 MB`.
5. **14:30 — Cierre Ronda 2d (`Comp 2/4`):** Artefactos archivados en `.agent_bridge/r2d_v011/`, `.agent_bridge/resultado_opencode.md` redactado y turno devuelto a `ANTIGRAVITY`.
