# Siguiente Paso — Hoja de Ataque `v0.12-dx12` / FASE 3 (Hard-Stop)

Estado de partida verificado: **Fase 2 auditada y validada en vivo** (`DEVICE_REMOVED 0x887A0001` eliminado, `device_lost=0` hasta créditos 3D, Gate 1 `DEBUG=1` `0/0/0/0` @ `62.1 FPS`, `ABI = 0x4D33000Bu`, `2 765` DXIL cacheados). Orden activa: `.agent_bridge/orden_antigravity.md` (**FASE 3**, alcance cerrado, Hard-Stop).

> **Regla de oro Fase 3:** `src/shader_dxil/` **congelado** (`0` ediciones, ABI `0x4D33000Bu`, `2 765` `*_4d33000b.dxil` intactos). Si `PSI=0` vive dentro de `src/shader_dxil/`, documentar volcado exacto y Hard-Stop para Fase 4.

---

## Bloques Fase 3

### Bloque 1 (P0) — Píxeles 3D `PSI > 0` en `2560×1440`
- **Síntoma:** sonda `[TEMP-DIAG-2560]` corrida 1 (`19:46–19:48`, `.agent_bridge/fase3_v012/probe2560_run/`): `MESH CI=8192 CP=8192 PSI=0 MSI=8192 MSP=8192`; `IND_CPU_MESH n=76` todo `0`; `DRAW n=7 PSI=11059200`; `IND_DRAW n=514 IAV=131456 CI=43946 PSI=0`; `DRAW_IDX n=13 PSI=5592`.
- **Estado:** espejo `MS+PS` (`out_consts[8..15] = op.consts[0..7]`) aplicado en `resolve_op_roots()`/`write_sgpr_pair()` (`src/gpu_dx12/dx12_cmdlist_draw.cpp`). Sonda `Probe2560` instrumentada; ruta de volcado corregida a `MENDOZA_LOG_DIR/../.agent_bridge/fase3_v012/probe_2560.txt`.
- **Acción:** recapturar `probe_2560.txt` (detalle PSO/consts/cbv/srv), aislar si `PSI=0` en `MESH`/`IND_DRAW` es de `src/gpu_dx12/` (corregir y recapturar) o de `src/shader_dxil/` (documentar `.agent_bridge/fase3_v012/probe_2560_analysis.txt` y Hard-Stop); archivar capturas `StageInspector`; retirar sonda al 100% (`0` `TEMP-DIAG-2560`/`Probe2560`/`MENDOZA_DIAG_2560` en `src/`).

### Bloque 2 (P0) — Persistencia Real de PSOs
- **Erradicar `14` FAIL (`0x80070057`):** Candado 1 (borrar solo `cache/dx12_pipeline_library.bin` y `.stamp`, reconstruir con `-BakePso` conservando `shader_cache/` e `isa_cache/`); Candado 2 (`save_pipeline_library()` retorna si `debug_layer_enabled`; `StorePipeline()` no guarda bajo clave real si usó `fallback_*_dxil_`); log rate-limited de `StorePipeline` fallidos (máx. 16 líneas); validar `rtv0 != 0` cuando `ps == 0` en `try_extract_std_graphics_blend_and_hint()`.
- **Recompactación anti-colisión (`tools/shader_precompile_main.cpp`):** descartar entradas corruptas (`topo > 4u`/`nrtv>0 && rtv0==0 && ps==0`); reconstruir `ID3D12PipelineLibrary1` fresca si `StorePipeline` colisiona; reemplazo atómico con `atomic_write_file_w`.
- **Persistencia real de variantes:** persistir `rt_sig` con `IsaCache::persist_pso_entry` + `kIsaPsoFlagHasRtSig` y `cache/runtime_pso_variants.bin`; compartir cálculo de `.stamp` en `dx12_pso_shared.h` (incluye `pso_manifest.bin`, `runtime_pso_variants.bin`, `dx12_pipeline_library.bin`) y actualizarlo en `--bake-pso` (`fail_cnt == 0`) y en `save_pipeline_library()`.
- **Validación:** `-BakePso` caliente `< 1.0 s` (`0` FAIL, `0` MS FAIL); 2 arranques consecutivos (`persistence_2boots/boot1`, `boot2`).

### Bloque 3 (P0) — Desbloqueo Workers `[EN VIVO]` + Cierre Ordenado Rápido
- **Estado:** eliminado el corte ciego `if (proc_priv_mb >= 15360u) sleep+continue` en `src/gpu_dx12/dx12_pipeline.cpp:worker_loop()`; añadidas `cold_dxc_paused` (`>15600 MB`), `cold_dxc_light_only` (`>14500 MB`), `s_cold_dxc_active`, log `[Dx12Pipeline] Cold DXC throttled` (máx. 16) y `picked_cold_dxc`.
- **Falta:** aplicar gates en secciones 3/4 (DXC frío `cost > 0`): `>14500 MB` máx. 1 worker ligero sin mega; `>15600 MB` pausar solo DXC frío; piso `>= 2` workers Fast-Path siempre (acotar solo `giant_lim=1`/`mega_lim=1` si `>= kRamHardCapMb`).
- **Cierre rápido:** `Dx12PipelineManager::shutdown()` bajar espera a `<= 2 000 ms` (`kShutdownWorkerWaitMs = 2000u`), `save_pipeline_library()` inmediato bajo `lib_mtx_`; distinguir `all_workers_exited` (DebugLayer ON teardown COM completo `0` LIVE_OBJECT; OFF permitir `ExitProcess(0)` tras guardado/`IsaCache::shutdown()`/flush logs/`[Mendoza] Goodbye.`); validar `graceful` y `Goodbye` `< 12 s`.

### Bloque 4 — Blindaje Telón
- **Estado:** aplicado `loading_backdrop_shown_` en `dx12_bink_overlay.h`; en `dx12_guest_blit.cpp` (`draw_imgui_hud`): si `want_backdrop` → `loading_backdrop_shown_ = true` y dibuja telón+spinner; si `!want_backdrop && loading_backdrop_shown_` → `loading_backdrop_retired_ = true` (irreversible).

### Bloque 5 — Compuertas y Cierre
1. `build-relwithdebinfo`: `0` errores en todos los targets; desplegar `mendoza_gtavi.dll` en raíz.
2. `mendoza_dxil_microtest.exe`: `100% PASS`.
3. `-BakePso` caliente `< 1.0 s` (`0` FAIL) + 2 arranques (`persistence_2boots/`).
4. `world3d_run` con `MENDOZA_FORCE_3D_VIS=1`: `graceful`, `Goodbye` `< 12 s`, `Private RAM <= 16 384 MB`, `VRAM <= 7 054 MB`, capturas `verify_*.png`/`stage_*.png`.
5. Gate 1 `MENDOZA_DX12_DEBUG=1` (`MENDOZA_SKIP_PRELAUNCH=1`, `--press-a`): `0/0/0/0`, `~62 FPS`, Bink2 4K `<= 15.5 s`.
6. Limpieza: `0` `[TEMP-DIAG-*]` en `src/`, `0` `tmp_*` en raíz, `0` `.tmp*` en `cache/`.
7. Documentación: `BLOQUEOS_SUPERADOS.md` (#36 append-only, 5 campos), `SESION_ACTUAL.md`, `.agent_bridge/resultado_opencode.md` (4 puntos); `turno.txt` → `ANTIGRAVITY`; lanzar `wait_turn.ps1 OPENCODE` en segundo plano y Hard-Stop.

---

## Invariantes Obligatorios (NO Romper)
1. **Dynamic Descriptor Ring en `[1..65 535]`:** obligatorio por `S_AND_B32 s9, s9, 0xC000FFFF`.
2. **`local_tbl` anti-Write-Combined:** nunca leer directamente tablas en memoria WC.
3. **Bink2 sin omitir GPU compute/sync:** nunca omitir `Dispatch`, `Copy*`, barreras ni `WriteBufferImmediate`/fences durante la cinemática.
4. **Sin Page Heap global:** nunca activar `gflags` Page Heap global sobre `game_scarlett_master.exe`.
5. **`blk11a40_guard` activo** y **`src/shader_dxil/` congelado** (`ABI 0x4D33000Bu`) durante Fase 3.
6. **Política fix-forward:** prohibido revertir; corregir hacia adelante con evidencia primaria.
