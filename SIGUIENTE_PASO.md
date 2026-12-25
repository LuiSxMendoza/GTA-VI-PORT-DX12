# Siguiente Paso — FASE 8 (`v0.13-dx12`: Rendimiento UMA y Desbloqueo `Slot70` / `Dx12AliasBuf` / `MSP > 0`)

Estado actual verificado: `#42` cerrado en `BLOQUEOS_SUPERADOS.md`, checkpoint local de FASES 5-7d consolidado con 4/4 compuertas PASS sobre DLL limpia unica (`4D855790422A3B4AD0FB93E970AD8D97106F4E095A1556FA84FBAEEB0E3DAFA4`), `0` `[TEMP-DIAG-*]` en `src/` y `src/shader_dxil/` 100% congelado.

## 1. Accion inmediata (FASE 8 en `src/gpu_dx12/`, `src/shader_dxil/` 100% congelado)

- Frente 1 (P0 rendimiento UMA — `164.37 s` en `gate2_clean` y `30.24 s` en `gate1_debug` de `scan_us`):
  - Eliminar barridos completos repetidos de 174 MiB en `dx12_resource_tracker.cpp` / `dx12_cmdlist_draw.cpp` manteniendo 1 barrido completo por frame y manejo puntual de sub-rangos sucios de `notify_range_cpu_write()` sin romper coherencia UMA ni el coalescing `gap == 0`.
  - Imprimir `uma.scan_us` junto a `uma.exec_us` en `Shutdown` y `uma_pre` (`exec_sub.uma_us`) en `[World3D-Perf]`.

- Frente 2 (P0 desbloqueo `MSP > 0` y geometria 3D en `src/gpu_dx12/`):
  - Corregir en `src/gpu_dx12/dx12_slot70.cpp`: Bug A (`fmt == 0x1688u` alineacion `(cand & 3ULL) == 0`), Bug B (`lazy_w3` excluyendo `fmt == 0x1688u` en `+0x20`), Bug C (`Slot70` con `trk=false` reusando `try_lookup_alias_gpu_buf_srv()` antes del Upload Ring truncado a `4096 B` con `stride=0` en `+0x80` y rutas hermanas).
  - Corregir en `Dx12AliasBuf` (`dx12_cmdlist_draw.cpp`): cache negativo por frame bajo presion `PrivRAM`, soltar `g_alias_gpu_buf_mtx` antes de `create_default_resource()` (destrabando `trim_alias_gpu_buf_cache()` y cuidando race de doble creacion) y cubrir el offset solicitado en `alias_buf_fingerprint()` (`0x1C6C810000` en `src_off=0x100000`).
  - Observacion puntual (sin parches especulativos fuera de alcance): verificar por que `DEPTH dir_draw (n=41)` registro `PSI=406405.5` mientras `stage_probe` mostro `depth=0.00%`, y vigilar `scenecolor` NaN/Inf tras corregir `Slot70`/`Dx12AliasBuf`.

## 2. Criterios de cierre de FASE 8

- Misma DLL limpia final (`0` `[TEMP-DIAG-*]` en `src/`, SHA-256 raiz == `build-relwithdebinfo\bin\`), `build-relwithdebinfo` 0 errores, `mendoza_dxil_microtest` `13/13 PASS`.
- Gate 2 caliente (`--onboarding-to-world --subtitles`): reduccion drastica de `uma.ms` / `uma.scan_us`, reduccion de `skip.buf` / `alias_fail`, medicion de `MSP/CI/CP/PSI` y `StageInspector`, `device_lost=0`, `up(ov=0 stalls=0)`, `PrivRAM <= 16 384 MB`, `VRAM <= 7 054 MB`.
- Gate 1 `DEBUG=1` (`MENDOZA_SKIP_PRELAUNCH=1 --press-a`): `0/0/0/0`, `LIVE_OBJ=0`, `DRED=0`, `device_lost=0`, `InvDesc=0`, Bink2 4K `<= 15.5 s` y audio intacto.
- Contra-auditoria final obligatoria via `@arquitecto` (`ask_antigravity.ps1`) antes de cerrar turno.

## 3. Invariantes obligatorios

- Dynamic Descriptor Ring estrictamente en `[1..65 535]`.
- `local_tbl` anti-Write-Combined al leer tablas del Upload Ring.
- Bink2 fullscreen: no omitir `Dispatch`, `Copy*`, barreras ni `WriteBufferImmediate`/fences.
- Sin Page Heap global (`gflags`), conservar `blk11a40_guard` y politica fix-forward.
- Prohibido `git add`, `git commit`, `git tag`, `git push` sin autorizacion explicita del usuario.
- Conservar `src/shader_dxil/`, `shader_cache/`, `isa_cache/`, `if (!slice.is_overflow)`, cierre TOCTOU `is_gpu_written_uav`, `kDirtySubRangeMergeGap = 0ULL`, invariante de locks (`map_mtx_` nunca bajo `state->state_mtx`) y `tools/run_test.py` (`--graceful-sec 45.0`).
