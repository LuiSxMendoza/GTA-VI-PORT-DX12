# Sesión Actual — `v0.13-dx12` / FASE 4b-1 AUDITADA (`device_lost = 0`, `f=6115`) — EN PAUSA PARA FASE 4b-2
Compactaciones: 0/4 | Ciclo: 131 | Última actualización: 21:18 | Fase activa: **`v0.13-dx12` FASE 4b-1 APROBADA (`device_lost = 0`) — ESPERANDO LUZ VERDE DEL USUARIO PARA FASE 4b-2**

## 1. Fases
- [x] **Fases 1–3 (`v0.12-dx12`, checkpoint local `97e5814`, `BLOQUEOS_SUPERADOS.md #34–#36`):** Consolidadas en `ESTADO_PROYECTO.md` y `BLOQUEOS_SUPERADOS.md`.
- [x] **Fase 4 Bloques 1–3 (`v0.13-dx12`, ABI granular MS `0x4D33000Cu` + menús `BLOQUEOS_SUPERADOS.md #37`):** `618` `ms_6_6_*_4d33000c.dxil` (`VS/PS/CS` congelados en `0x4D33000Bu`), `.stamp v=3`, `13/13` microtests PASS, `-BakePso` caliente `0.20 s`/`0` FAIL, menús restaurados (`88.24%–88.81%`, `persist=0..7/458752`).
- [x] **FASE 4b-1 (`v0.13-dx12`, estabilidad `device_lost = 0`, `BLOQUEOS_SUPERADOS.md #38` — AUDITADA POR `ANTIGRAVITY`):** UAF LRU erradicado (`touch_va_lru`, `dx12_slot70_on_resource_evicted` en 5 rutas sin inversión de locks, `write_null_slot`, `g_persist_evict_epoch`, `out_keep_refs` en `slot_refs_[slot]`, `kDeferredRetireLatencyFrames=6`), sub-lotes `kMaxOpsPerSubBatch=1024u` (`flush_sub_batch()` verificado en batch `9 195` ops con `close_exec=2.61 ms`), triple guard `DispatchMesh on compute PSO`. Evidencia primaria: `world3d_run` llegó a `f=6115` con **`device_lost=0`** tras `33` `LRU deferred-evicted` (`evict=365`), `0` `DispatchMesh on compute PSO`, `PrivRAM=16 358.3 MB`, `VRAM=4 927.0 MB`, menús `88.24%–88.81%`, Bink2 4K OK (`verify_frame_006096.png`), `AUDIBLE_START=28`.
- [ ] **FASE 4b-2 (pendiente de luz verde del usuario — Bloque 3D + cierre Bloque 4):**
  1. Resolver paradoja `0x1D1D110000` (`174 MiB`, `NARG_NONAT=1 406..1 922`): promoción solo-UAV hasta `256 MiB` (`want_uav`) + sync dirty por sub-rango (sin sobrescribir offsets UAV ni descartar escrituras CPU).
  2. Destrabar `World3D` (`5.86%` HUD negro en `f=5861..6056`): desbloquear `[Dx12AliasBuf]` (`s19:s20`) manteniendo `PrivRAM <= 16 384 MB` y vigilando `RSS` (`20 688.5 MB`), revisar `UAV_UNRES` (`0x1C74xxxx`), y capturar `StageInspector` (`MENDOZA_STAGE_PROBE=1`, `MENDOZA_FORCE_3D_VIS=1`) + `CI/CP/PSI` para lograr **`PSI > 0` / geometría 3D visible**.
  3. Corregir `shutdown_mode="forced"` en `world3d_run` (tras `Goodbye.` en `2.18 s`, `ExitProcess(0)` en `dx12_bink_overlay.cpp:1669` cuelga `>20 s` en teardown de DLLs/OS impidiendo que `mendoza_launcher.exe` cierre a tiempo) + defecto menor `Aligned RAW UAV byte_offset` (`dx12_descriptors.cpp:700-724`).
  4. Retirar las `36` sondas `[TEMP-DIAG-IND]` y cerrar compuertas completas de Bloque 4 (`world3d_run` `graceful`, `persistence_2boots`, Gate 1 `MENDOZA_DX12_DEBUG=1` `0/0/0/0`).

## 2. Diagnóstico Vivo y Descartes Activos
- **Línea base verificada FASE 4b-1 (`.agent_bridge/fase4b1_v013/`):**
  - `test_summary.json` / `mendoza_runtime.log`: `frame=6115` (`metrics.frame=6096`), `exit_code=0x0`, `error_count=0`, **`device_lost=0`**, `33` `LRU deferred-evicted` (`evict=365`), `0` `DispatchMesh on compute PSO`, `StorePipeline_fail=0`, `inv_desc=0`, `persist=7/458752`, `D3D12-DEBUG ERROR/WARNING=0`, `PrivRAM=16 358.3 MB` (`<= 16 384 MB`), `VRAM=4 927.0 MB` (`Dx12M2 peak=3 535 MB <= 7 054 MB`), menús `88.24%–88.81%`, Bink2 4K `34` frames (`max=99.97%`), `AUDIBLE_START=28`.
  - **Banderas rojas abiertas para FASE 4b-2 (verificadas en evidencia primaria):**
    1. **`World3D` sigue negro (`5.86%` HUD en `verify_frame_005861.png`; `NARG_NONAT=1 406..1 922` / `dim0=1 058..1 769` en `f=5856`):** esperando desbloqueo de `0x1D1D110000`, `[Dx12AliasBuf]` (`kPrivRamHardPromoteMb=14800`) y `UAV_UNRES`.
    2. **`shutdown_mode="forced"` en `test_summary.json` (`duration=501.97 s` vs `timeout=480 s`, `--graceful-sec 20`):** internamente el shutdown fue limpio y completo en `2.18 s` (`21:12:44.638` → `dx12_pipeline_library.bin` `448 507 988 B` + `1 106` variantes + `IsaCache +15/+45` + `Goodbye.` `21:12:46.814` → `DllMain(process_exit=true)` `21:12:48.257`), pero el proceso quedó colgado >18 s en `LdrShutdownProcess()` tras `ExitProcess(0)` (`dx12_bink_overlay.cpp:1669`) antes de que `mendoza_launcher.exe` recibiera `EXIT_PROCESS_DEBUG_EVENT`.
    3. **Presupuesto de memoria ajustado:** `PrivRAM=16 358.3 MB` (margen `-25.7 MB` sobre `16 384 MB`) y **`RSS=20 688.5 MB`** (subió `+770 MB` desde `fix4` en host de 24 GB).
    4. **Defecto menor abierto:** `Aligned RAW UAV byte_offset 0x8->0x0` (`dx12_descriptors.cpp:700-724`) desplaza `FirstElement` hasta `12 B` abajo.
- **Zonas congeladas (NO tocar en FASE 4b-2):** `src/shader_dxil/` (ABI `MS=0x4D33000Cu`, `VS/PS/GS/CS=0x4D33000Bu`), `shader_cache/`, `isa_cache/`, compositor `[EN VIVO]` (`dx12_bink_overlay.cpp` excepto salida `ExitProcess`/`TerminateProcess` si se aprueba, `dx12_guest_blit.cpp`), `create_native_mesh_pso`, `ind_san_pso_`, `alloc_dynamic_slot()`, `local_tbl`, `blk11a40_guard`, `.stamp v=3`, `make_lib_key_w()`, `std::shared_mutex lib_mtx_`, guardias UAF/LRU + sub-lotes `kMaxOpsPerSubBatch=1024u` + triple guard `DispatchMesh on compute PSO` (FASE 4b-1).
- **Descartes activos (NO reabrir):** agotamiento `persist` como causa de menús negros; `kIndirectSanitizerHlsl` poniendo a cero `indirect_probes`; `[EN VIVO]` tapando artes Bink2; bug `RowPitch`/`fmt=27` en `StageInspector`; `ClearRenderTargetView`/ImGui fullscreen en `InGameToastB`; corrupción de tamaño en `0x1D1D110000`; `slot=11` por ring dinámico; `Aligned RAW UAV byte_offset` como causa de TDR; `0x10607079BEE6FD27`/`5bf76b399addb32a`/`e850fe38f71a3c02`; `storePrimitiveOutput`/`null_prim`; `CullMode=NONE`/`DepthClipEnable=FALSE`; `lib_mtx_` en `resolve_mesh_pso()`; inversión en `isa_persist_mtx_`.

## 3. Cambios en el Árbol y Sondas
- **Base Git:** commit local **`97e5814`** (`ahead of 'origin/main' by 1`, **SIN `git push`**).
- **Modificados (sin commit):** `35` archivos rastreados (`src/gpu_dx12/*` incluyendo los `10` de FASE 4b-1, `src/input/input_bridge.cpp`, `src/os_vfs/memory_emulation.cpp`, `src/shader_dxil/*` congelado desde `07:32`, `tools/dxil_microtest.cpp`, `tools/shader_precompile_main.cpp`, docs `#37–#38`); `0` archivos sin rastrear.
- **DLL desplegada:** `mendoza_gtavi.dll` (`3 792 384 B`, paridad byte-a-byte verificada con `build-relwithdebinfo\bin\mendoza_gtavi.dll`).
- **Turno:** **`ANTIGRAVITY`** (pausa post-auditoría FASE 4b-1 y reconciliación `4/4 -> 0/4`, esperando luz verde del usuario).
- **Sondas `[TEMP-DIAG-*]` en `src/`:** **`36` referencias `[TEMP-DIAG-IND]`** en `dx12_cmdlist_draw.cpp` y `dx12_resource_tracker.cpp` (pendientes de retiro obligatorio al cierre de FASE 4b-2).
- **Limpieza:** `tmp_root=0`, `cache_tmp=0`, `active_procs=0`.

## 4. Siguiente Acción Inmediata
1. Esperar retroalimentación y luz verde del usuario tras la auditoría de FASE 4b-1 (y pausa `4/4 -> 0/4`) para redactar `.agent_bridge/orden_antigravity.md` de **FASE 4b-2** (desbloqueo 3D `PSI > 0` + `0x1D1D110000` + `shutdown_mode="graceful"` + retiro de `36` `[TEMP-DIAG-IND]` + compuertas completas Bloque 4) y ceder turno a `OPENCODE`.

## 5. Bitácora Condensada (máx. 10 hitos)
1. **21/12 14:08 — Hotfix `PrivRAM`/`graceful`:** `exit=0x0`, `graceful 1.66 s`, `PrivRAM=15 774.4 MB`, `VRAM=5 088.0 MB`.
2. **21/12 15:40 — Diagnóstico `0x1D1D110000` + DRED:** identificado `kSlot70MaxPromoteBytes=128 MiB` y corregido reporte DRED.
3. **21/12 16:12–17:20 — `fix1`–`fix3`:** aislaron agotamiento `persist` y menús negros (`4.17%`), confirmando `0x1D1D110000` como pool mixto CPU+GPU.
4. **21/12 17:35 — `world3d_run_fix4` (`#37`, `3 518 464 B`):** menús restaurados (`87.55%–88.84%`), `persist=0..2`, pero crash `0x887A0005` en `f=5706`.
5. **21/12 17:47 — Auditoría Adversarial Fase 4:** ABI granular MS (`618` `.dxil` `4d33000c`, `dxc -dumpbin` Wave64→Warp32 OK) validado; 6 bloqueos aislados → división en FASE 4b-1 + 4b-2.
6. **21/12 20:45 — Orden FASE 4b-1 (alcance cerrado 3 puntos):** UAF LRU (`0x887A0005`) + sub-lotes `kMaxOpsPerSubBatch=1024u` (`0x887A0006`) + guard `DispatchMesh on compute PSO`.
7. **21/12 21:14 — Entrega FASE 4b-1 (`#38`, `3 792 384 B`):** `world3d_run` `f=6115`, `device_lost=0`, `33` `LRU deferred-evicted` (`evict=365`), `0` `DispatchMesh on compute PSO`, `PrivRAM=16 358.3 MB`, `VRAM=4 927.0 MB`.
8. **21/12 21:18 — Auditoría Adversarial FASE 4b-1 + Reconciliación `4/4 -> 0/4 (Ciclo 131)`:** 3 puntos verificados en código/logs/PNGs (`verify_frame_005861/006096.png`, batch `9 195` ops en 9 sub-lotes, 0 inversión de locks); detectada causa de `shutdown_mode="forced"` (`ExitProcess(0)` vs teardown `LdrShutdownProcess`); en pausa esperando luz verde para FASE 4b-2.
