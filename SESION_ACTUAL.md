# Sesión Actual — `v0.12-dx12` / FASE 3: AUDITADA POR `ANTIGRAVITY` (EN PAUSA POR DECISIÓN DEL USUARIO)
Compactaciones: 1/4 | Ciclo: 84 | Última actualización: 23:28 | Fase activa: **`v0.12-dx12` FASE 3 — AUDITORÍA ADVERSARIAL COMPLETADA (ESPERANDO DECISIÓN DEL USUARIO)**

## 1. Fases
- [x] **Rondas 1–3c.1 (`v0.11-dx12`, commit `7166297`):** Precompilación offline DXIL + `--bake-pso`, `ModeA=0`, telón Vice City + spinner, Gate 1 `DEBUG=1` `0/0/0` @ `62.1 FPS`.
- [x] **FASE 1 (`v0.12-dx12`, `BLOQUEOS_SUPERADOS.md #34`):** Guardado atómico, cierre ordenado, Watchdog Adaptativo, ABI `0x4D33000Bu`, `-BakePso` frío/caliente.
- [x] **FASE 2 (`v0.12-dx12`, `BLOQUEOS_SUPERADOS.md #35`):** `DEVICE_REMOVED 0x887A0001` eliminado (`is_compatible_typeless_view`), `device_lost=0`, Gate 1 `DEBUG=1` `0/0/0/0`.
- [x] **FASE 3 (`v0.12-dx12`, `BLOQUEOS_SUPERADOS.md #36` — `src/shader_dxil/` CONGELADO, ABI `0x4D33000Bu`):**
  - [x] **Bloque 1 (P0):** Espejo `MS+PS`, fix `w2/w3`, dictamen `2560×1440` cerrado (`.agent_bridge/fase3_v012/probe_2560_analysis.txt`); sonda `[TEMP-DIAG-2560]` retirada (`0` hits).
  - [x] **Bloque 2 (P0):** Fix `_S<hash>` (Blend+DS) + fallbacks `FB_*` sin clave + `.stamp v=2`; `-BakePso` caliente `0.839 s` (`0.30 s` interno, `2609` PSOs, `0` FAIL) y `StorePipeline_fail=0` / `WARNING=0` en runtime.
  - [x] **Bloque 3 (P0):** Gates DXC frío (`>14500`/`>15600 MB`, `dxc_us n=0`) y `shutdown()` rápido (`Goodbye.` `0.31 s` en `world3d_run_v2`, `6.42 s` en Gate 1 `DEBUG=1`).
  - [x] **Bloque 4:** Blindaje irreversible `loading_backdrop_shown_` + `loading_backdrop_retired_` (confirmado visualmente en `verify_frame_004661.png`).
  - [x] **Bloque 5 (Hard-Stop):** Evidencia archivada en `.agent_bridge/fase3_v012/`, `#36` añadido en `BLOQUEOS_SUPERADOS.md`, `resultado_opencode.md` entregado y turno devuelto a `ANTIGRAVITY`.

## 2. Diagnóstico Vivo
- **ABI activo único (CONGELADO en Fase 3):** `0x4D33000Bu` (`0` ediciones en `src/shader_dxil/`, `max_mtime=2026-12-20 09:45:40`).
- **Build y caché vigentes:** `mendoza_gtavi.dll` (`3 442 688 B`), `mendoza_shader_precompile.exe` (`617 984 B`), `mendoza_dxil_microtest.exe` (`100% PASS`, `8/8` + `4` fallbacks); `cache/dx12_pipeline_library.bin` (`347 466 340 B`), `runtime_pso_variants.bin` (`389 896 B`, `855` variantes), `.stamp v=2`, `.abi = 4d33000b`.
- **Resultados finales post-fix `_S<hash>`:**
  - `-BakePso` caliente: `0.839 s` pared / `0.30 s` interno, `PRECOMPILE_PSO_DONE|0|2609|0|0.02|306.2` (`0` FAIL, `0` MS FAIL).
  - `persistence_2boots`: `boot1` `OK`/`graceful` (`1.08 s`, `RAM=15301.2 MB`, `VRAM=4971.0 MB`, `ModeA=1.5 s`); `bakepso_after_boot1` `1856` OK / `0` FAIL; `boot2` cargó `6801` claves (`463` variantes), `ModeA=4.0 s` (`drained=434`, `cold=0`, `stores=79`), drenaje `[EN VIVO]` activo (`2408` PSOs, `device_lost=0`, `TIMEOUT`/`forced`, `RAM=17634.2 MB`).
  - `gate1_debug_v2` (`DEBUG=1`): `OK (0x00000000)`, `117.02 s`, `graceful` (`6.42 s`), `ERROR=0 CORRUPTION=0 WARNING=0 LIVE_OBJECT=0 StorePipeline_fail=0 device_lost=0`, `61.94 FPS` (`max=62.2`), Bink2 4K `13.91 s`, `AUDIBLE_START=3`, `RAM=8661.1 MB`, `VRAM=1793.0 MB`.
  - `world3d_run_v2` (`MENDOZA_FORCE_3D_VIS=1`, `MENDOZA_STAGE_PROBE=1`): `OK (0x00000000)`, `730.85 s`, `graceful` (`Goodbye.` `0.31 s`), `StorePipeline_fail=0`, `id971_972=0`, `lib_store=206/206` en `f=3900`, `VRAM=6604.0 MB`, `Cold_DXC_throttled=16` (`dxc_us n=0`). `stage_probe_f4409.json` + `stage_quad_2x2.png` + `stage1..4_*.png` capturados (`non_clear_pct=0` en todas las etapas con `real_pct=100`).
- **Veredicto de Auditoría Adversarial (`ANTIGRAVITY` 23:28):**
  - **PASS confirmados en evidencia primaria:** `src/shader_dxil/` congelado (`max_mtime=09:45:40`, ABI `0x4D33000Bu`), `0` `[TEMP-DIAG-*]`, DLL desplegada (`3 442 688 B`), Bloque 1 (espejo `MS+PS` verificado en `probe_2560_run2.txt` + dictamen `PSI=0` en `src/shader_dxil/`), Bloque 4 (telón retirado irreversiblemente, verificado visualmente en `verify_frame_004604/004661/004749.png`), `-BakePso` caliente `0.839 s` / `0` FAIL, Candados 1 y 2 (`2 815` claves en librería, `1 721` con `_S<hash>`, `0` `FB_`, `0` `StorePipeline_fail`), workers `[EN VIVO]` drenando (`verify_frame_004749.png` `1/2`), `Goodbye.` `0.31 s`, Gate 1 `DEBUG=1` **`0/0/0/0` @ `62.1 FPS`** (`13.91 s` Bink2 4K).
  - **3 banderas rojas reales detectadas (Hard-Stop, NO ignorar):**
    1. **Regresión GPU `0x887A0006` (`DXGI_ERROR_DEVICE_HUNG`) en `world3d_run_v2` (`f=4751`)** (y `0x887A0005` en `world3d_run` v1 `f=5360`): DRED confirmado en `d3d12.h` (`10.0.26100.0`) señala **`op[29]=42 = D3D12_AUTO_BREADCRUMB_OP_DISPATCHMESH`** (`PageFaultVA=0x0`, TDR puro). Sospechoso principal: interacción del espejo `MS+PS` / fix `w2/w3` con los bugs de `hlsl_emitter_mesh.cpp` (`v_cmpx_gt_i32_e32`) o límites de `DispatchMesh` indirect (`san_consts[4]=16384`).
    2. **Prueba de 2 arranques (`persistence_2boots`) desfasada pre-fix `_S<hash>`:** se corrió a las `22:28–22:43` antes del fix `_S<hash>` (`23:06`). En `world3d_run_v2` `ModeA` tardó `314.1 s` (`pending=706`, `+206` `lib_store` porque `394` entradas del manifest sin `BlendState` generaron nuevo `_S<hash>`). Falta 1 arranque consecutivo post-fix para demostrar `ModeA ~0 s` sobre los `2 815` PSOs ya guardados.
    3. **`Private RAM pico = 18 030.6 MB`** (`+1 646.6 MB` sobre presupuesto `<= 16 384 MB`, con `dxc_us n=0`), atribuible al streaming 3D + caché en memoria (`dx12_pipeline_library.bin` `347 MB` + `19 512` PSOs/recursos).
- **Pendientes para decisión del usuario (Fase 3b corta vs abrir Fase 4):**
  1. Abrir `src/shader_dxil/` en **FASE 4** (`storePrimitiveOutput` + `v_cmpx_gt_i32_e32` en `hlsl_emitter_mesh.cpp` → **Píxeles 3D reales `PSI > 0`**).
  2. Investigar/corregir `0x887A0006` en `D3D12_AUTO_BREADCRUMB_OP_DISPATCHMESH` (`f=4751`), bajar `Private RAM <= 16 384 MB` y verificar `boot2` post-fix `_S<hash>` (`ModeA ~0 s`).

## 3. Cambios en el Árbol y Sondas
- **Base Git:** `7166297` (`origin/main`), cambios Fases 1–3 sin commitear (`src/shader_dxil/` intacto en Fase 3; `0` `git add`/`commit`/`push`).
- **Turno:** `ANTIGRAVITY` | **Entrega:** `.agent_bridge/resultado_opencode.md`.
- **Sondas `[TEMP-DIAG-*]` en `src/`:** `0` | **`tmp_*` en raíz:** `0` | **`cache/*.tmp*`:** `0`.

## 4. Siguiente Acción Inmediata
1. **En pausa (Hard-Stop):** esperando decisión y autorización del usuario sobre: (a) verificar primero `boot2` post-fix `_S<hash>` / commit intermedio de Fases 1–3, o (b) abrir directamente **FASE 4** (`src/shader_dxil/` para `storePrimitiveOutput`/`v_cmpx_gt_i32_e32` + fix `0x887A0006` en `DISPATCHMESH` + recorte `Private RAM <= 16 384 MB` + prueba de 2 arranques post-fix).

## 5. Bitácora Condensada (máx. 10 hitos)
1. **20/12 — FASE 1 (`v0.12-dx12`):** ABI `0x4D33000Bu`, guardado atómico + Watchdog (`#34`).
2. **20/12 — FASE 2 (`v0.12-dx12`):** `DEVICE_REMOVED 0x887A0001` eliminado (`#35`), Gate 1 `0/0/0/0`.
3. **20/12 — Bloque 1 Fase 3:** espejo `MS+PS`, fix `w2/w3`, `probe_2560_analysis.txt` cerrado, sonda retirada (`0` hits).
4. **20/12 — Bloques 2–4 Fase 3:** `record_runtime_pso_variant()`, `.stamp v=2`, gates DXC frío, `shutdown()` rápido, blindaje telón y fix `_S<hash>` + `FB_*`.
5. **20/12 23:06 — `-BakePso` frío/caliente v2:** `2609` PSOs, `0` FAIL, `0.839 s` pared (`0.30 s` interno).
6. **20/12 23:09 — `gate1_debug_v2` (`DEBUG=1`):** `0/0/0/0`, `WARNING=0`, `StorePipeline_fail=0`, `61.94 FPS`, Bink2 `13.91 s`, `graceful` (`6.42 s`).
7. **20/12 23:21 — `world3d_run_v2`:** `OK`, `graceful` (`0.31 s`), `StorePipeline_fail=0`, `lib_store=206/206`, `stage_probe_f4409.json` + `stage_*.png` archivados; documentados `0x887A0006` (`f=4751`) y `RAM=18030.6 MB`.
8. **20/12 23:23 — Cierre FASE 3 (Hard-Stop):** `#36` añadido en `BLOQUEOS_SUPERADOS.md`, `resultado_opencode.md` generado, `turno.txt` → `ANTIGRAVITY`.
9. **20/12 23:28 — Auditoría Adversarial FASE 3 (`ANTIGRAVITY`):** PASS en Bloque 1, Bloque 4, Gate 1 `0/0/0/0`, `-BakePso` `0.839 s`/`0` FAIL, `[EN VIVO]` y `Goodbye 0.31 s`; 3 banderas rojas documentadas (`0x887A0006` en `DISPATCHMESH`, `persistence_2boots` pre-`_S<hash>`, `Private RAM 18 030.6 MB`). En pausa por decisión del usuario.
