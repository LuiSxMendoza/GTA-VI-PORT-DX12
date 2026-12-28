Compactaciones: 0/4 | Ciclo: 184 | Actualizado: 2026-12-28 11:25
Fase activa: #44 cerrado y autopsia binaria pre-FASE 15

# Sesion Actual - v0.13-dx12 / Checkpoint FASES 12-14 (#44) y Autopsia Pre-FASE 15 (Ciclo 184)

## 1. Fases y Etapas

- [x] Fases 1-11 consolidadas en `742eb75` (`#01-#43`).

- [x] FASES 12-14 aprobadas al 100% y cerradas en `#44` (`BLOQUEOS_SUPERADOS.md`, checkpoint local sin `git push`):
  - [x] FASE 12: `MS=0x4D33000Du` `-O3`, offload asincrono `Load*Pipeline`, `guest_wants_buf` y `0` fallos en `3 189` PSOs.
  - [x] FASE 13: precompilacion limpia `cache/dx12_pipeline_library.bin` (`M5_4D33000C=0`) y expediente Rama B (`.agent_bridge/fase13_v013/diag_f13/rama_b_evidence.md`).
  - [x] FASE 14: estabilidad `device_lost=0`, `up(ov=0 stalls=0)`, recorte Working Set (`RSS <= 13 404.8 MB`), `kAuxFmtLoHasBufStride` (`S23[0x93]` `w3=0x80000004`), retencion `.agent_bridge/` (`-145` PNGs en `fase12_v013`), y 4/4 compuertas PASS sobre la misma DLL limpia `CA08179662B9FD4D6C6CFD46098638FAE0664E45CA45368E772577CB1C2171B0`.

- [ ] Autopsia binaria RDNA2/DXIL en modo solo lectura (`ANTIGRAVITY`) antes de redactar FASE 15 (en curso).

- [ ] FASE 15 (pendiente luz verde del usuario): descongelamiento unico de `src/shader_dxil/` para encender `PSI > 0` en `DEPTH` + `GBUF0`, mas higiene diferida de FASE 14.

## 2. Diagnostico Vivo

- Confirmado y aprobado en las 4 compuertas de FASE 14 sobre DLL limpia unica `CA08179662B9FD4D6C6CFD46098638FAE0664E45CA45368E772577CB1C2171B0` (`4 004 864 B`, `0` `[TEMP-DIAG-*]`, `microtest 13/13 PASS`):
  - Corrida A (`gate2_clean`, `253.88 s`, `frame=5016`): `OK 0x00000000`, `graceful/Goodbye`, `error_count=0`, `device_lost=0`, `invalid_desc=0`, `up(ov=0 stalls=0 wraps=142)`, `VRAM_app_max=4 151 MB` (`vram_total_peak=5 661.0 MB`), `PrivRAM_peak=15 950.4 MB`, `RSS_peak=13 404.8 MB` (`3 780-4 975 MB` post-trim), `AvailPhys=2 445-4 078 MB`, `Atomic write 411.5 MB ok=1 err=0`, `frames_overlapped=1` verificado visualmente como falso positivo sobre FMV Bink2 Art Deco `verify_frame_005008.png`.
  - Corrida B (`gate2_stage_probe`, `221.48 s`, `frame=4969`, `w3d_f>=121`): `OK 0x00000000`, `graceful/Goodbye`, `error_count=0`, `device_lost=0`, `invalid_desc=0`, `up(ov=0 stalls=0 wraps=132)`, `VRAM_app_max=4 459 MB` (`vram_total_peak=6 003.0 MB`), `PrivRAM_peak=16 146.9 MB`, `RSS_peak=12 294.9 MB` (`<= 7 653 MB` post-trim), `AvailPhys_min=1 450 MB`, `stage_probe_f4837.json` (`depth writes=507 0.00%`, `gbuf0/1 writes=352 0.00%`, `scenecolor=2.40% nan=447`, `post0=0.00%`), `subtitle_check` (`frames_with_text=5`, `frames_overlapped=0`).
  - Corrida C (`gate1_debug`, `201.43 s`, `frame=7512`): `OK 0x00000000`, `graceful/Goodbye`, `d3d12_debug_errors=0`, `runtime_warnings=0`, `ReportLiveDeviceObjects` `0` objetos hijos fugados (`Refcount=3`), `device_lost=0`, `invalid_desc=0`, `VRAM_total_peak=1 801.0 MB`, `PrivRAM_peak=7 608.2 MB`, `RSS_peak=4 402.5 MB`, Bink2 4K `450/450` en `15.95 s` a `61.98 FPS` (`max=62.4`, `sk=0/0`), audio intacto, `verify_frame_007380.png` limpio.

- Foco abierto para autopsia binaria pre-FASE 15:
  - Por que `CP > 0 -> PSI = 0` y `depth/gbuf0/gbuf1 = 0.00%` en `122dbce224e2dc8e` (`GBUF0`, `CP=256`) y `0d14aa984faba179` (`DEPTH`, `CP=46/964`), mas posible efecto espejo en compute culling (`0x1C634AC000` / `s23[0x93]`).
  - Higiene diferida para FASE 15: 2 lineas muertas `exec_gfx_consts` en `dx12_cmdlist_draw.cpp:5689,5879`, `shared_lock` en `dx12_pipeline_cache.cpp:83`, y vigilancia de picos transitorios `deferred_native` (`2.76-2.85 GB`).

- Descartes confirmados (no reabrir):
  - `StencilEnable=1`, `DepthFunc=GREATER_EQ`, sanitizer indirecto (`PRE==POST`), fallback de compute (`total_fb=0`), `ClearDSV`/`ClearRTV` tardio, colapso por `s17+0xE0` y matrices `s17+0x120+0x160` (`eq_cpu=1`).

## 3. Cambios en el Arbol y Sondas

- Commit checkpoint local FASES 12-14 en preparacion sobre base `742eb75` (cero `git push`).
- Sondas `[TEMP-DIAG-*]` en `src/` y `tools/`: `0` coincidencias verificadas.
- `src/shader_dxil/`: congelado (unico cambio vigente desde FASE 12: `dxil_compiler.{h,cpp}` para `MS=0x4D33000Du` `-O3`; `VS/PS/GS/CS=0x4D33000Bu`).
- DLL limpia verificada (`raiz == build-relwithdebinfo\bin\`): `CA08179662B9FD4D6C6CFD46098638FAE0664E45CA45368E772577CB1C2171B0` (`4 004 864 B`).
- Cache precompilada: `cache/dx12_pipeline_library.bin` (`3 189` PSOs, `M5_4D33000D=1124`, `M5_4D33000C=0`).
- Turno activo: `ANTIGRAVITY` (mantenido en pausa mientras se audita RDNA2/DXIL; `OPENCODE` en espera reactiva).

## 4. Siguiente Accion Inmediata

1. Consolidar checkpoint local de FASES 12-14 (sin `git push`), completar la autopsia binaria RDNA2/DXIL en modo solo lectura y presentar al usuario el veredicto + propuesta cerrada para FASE 15.

## 5. Bitacora Condensada

1. 26/12 00:33 - FASE 12 entregada (`MS=0x4D33000Du` `-O3`, Gate 1 `DEBUG=1` PASS).

2. 26/12 09:58 - FASE 13 precompilacion limpia (`3 189` PSOs, `0` fallos, `M5_4D33000C=0`).

3. 26/12 10:50 - FASE 13 Rama B archivada (`.agent_bridge/fase13_v013/diag_f13/rama_b_evidence.md`).

4. 27/12 22:27 - FASE 14 iniciada: retencion `.agent_bridge/` aplicada (`-145` PNGs en `fase12_v013`).

5. 28/12 10:24 - Eje 1 FASE 14 implementado (`retire_frame + 1`, `48 MiB` sub-batch, `VirtualUnlock` + `EmptyWorkingSet`).

6. 28/12 10:30 - Fix Rama A (`kAuxFmtLoHasBufStride`), sondas retiradas (`0`), DLL limpia `CA081796...` y `microtest` `13/13 PASS`.

7. 28/12 10:48 - Corridas A, B y C completadas sobre `CA081796...` (`device_lost=0`, `up(ov=0 stalls=0)`, `DBG_ERR=0`).

8. 28/12 11:25 - Auditoria adversarial FASE 14 aprobada al 100%; `#44` cerrado en `BLOQUEOS_SUPERADOS.md` y checkpoint local FASES 12-14 consolidado (sin `git push`).
