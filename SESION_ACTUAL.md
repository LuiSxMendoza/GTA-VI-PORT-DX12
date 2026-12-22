# Sesión Actual — `v0.13-dx12` / FASE 4b-2 CHECKPOINT LOCAL CONSOLIDADO → FASE 5 (`PSI > 0`)
Compactaciones: 3/4 | Ciclo: 146 | Última actualización: 13:06 | Fase activa: **`v0.13-dx12` FASE 4b-2 APROBADA (CHECKPOINT LOCAL) — LANZAMIENTO FASE 5 (`PSI > 0`)**

## 1. Fases
- [x] **Fases 1–3 (`v0.12-dx12`, `97e5814`, `#34–#36`) + Fase 4 / FASE 4b-1 (`v0.13-dx12`, `fed9c5c`, `#37–#38`):** Consolidadas en `ESTADO_PROYECTO.md` y `BLOQUEOS_SUPERADOS.md`.
- [x] **FASE 4b-2 (`v0.13-dx12`, `#39` — AUDITADA EN EVIDENCIA PRIMARIA POR `ANTIGRAVITY`, `src/shader_dxil/` congelado):**
  - **Punto 1 (`0x1D1D110000` + dirty sub-range UAV + `UAV_UNRES` alias):** `kSlot70MaxUavPromoteBytes=256 MiB` solo para `want_uav==true`, `dirty_cpu_ranges` coalescente (`CopyBufferRegion` preservando `kDx12ResFlagGpuWritten`), resolución alias en `RecordedRootKind::Uav` y barreras UAV en `hit_slot`/tablas. En `world3d_run.log` (`f=6171`): `ind=3048 -> gpu=3048 cpu=0 (narg=0, dim0=0)`, `ind=1572 -> gpu=601 cpu=0`, `ind=731 -> gpu=731 cpu=0`, menús intactos (`88.11%–88.87%`, `verify_frame_003060.png`).
  - **Punto 2 (Recuperación masiva de RAM/RSS):** `mapped-ro` para `dx12_pipeline_library.bin`, liberación + `shrink_to_fit()` de `*_dxil` (`-732.7 MB`), dedup `slot_ref_sets_` (`Release()` en duplicados), `kMaxDefaultSlabCount=4`, `kMaxAliasGpuTotalBytes=192 MiB`. Resultado: **`PrivRAM=16 205.9 MB <= 16 384 MB`** (`last=15 598.5 MB`), **`RSS=15 189.3 MB`** (**`-5.50 GB`** vs 4b-1), **`VRAM=5 342.0 MB <= 7 054 MB`**.
  - **Punto 3 (`graceful` real + `Aligned RAW UAV`):** `fast_exit_after_shutdown_` antes de `save_pipeline_library()` + `TerminateProcess(GetCurrentProcess(), 0)` tras flush cuando `!debug_layer_on`; `shutdown_mode="graceful"` verificado en los 4 JSON de Bloque 4. `4` `Aligned RAW UAV` (`0x46349C..0x10EEF44`, múltiplos de 4 B del guest) preservan alineación legal 16 B (`D3D12_BUFFER_UAV_FLAG_RAW`).
  - **Punto 4 (Bloque 4 completo + Hard-Stop `PSI=0%`):** `0` `[TEMP-DIAG-*]` en `src/`, `0` cambios en `src/shader_dxil/`, `0` escrituras Git (`HEAD=fed9c5c`), DLL paridad byte-a-byte (`3 923 456 B`), `microtest 13/13 PASS`, `world3d_run` (`f=6234`, `device_lost=0`, `graceful`), `persistence_2boots` (`ModeA=0`, `lib_hits=2125`, `StorePipeline_fail=0` en ambos boots), **Gate 1 `DEBUG=1`** (`0/0/0/0`, `61.96 FPS`, Bink2 `14.69 s`).
- [ ] **FASE 5 (pendiente de luz verde del usuario — Diagnóstico y activación de píxeles 3D `PSI > 0`):**
  1. Desbloquear `kPrivRamHardPromoteMb=14800` en `dx12_memory.cpp:776` (causó `12x Skipping promotion` y `8x Dx12AliasBuf CREATE FAILED` en `0x15E8xxxxxx` al entrar a 3D con `VRAM=3 332 MB`).
  2. Sonda quirúrgica post-4b-2 en `f=6171..6200` (antes de abrir `src/shader_dxil/`): leer los primeros `16` argumentos GPU de `ExecuteIndirect` en `0x1D1D110000` (verificar si Compute Culling escribió `{gx,gy,gz} > 0` o `0`) + medir `CI/CP/PSI` en `depth` (`0x1EB1BD0000`, `w=2001`) y `gbuf0` (`0x1F52D30000`, `w=834`) para dictaminar con certeza si el corte final está en `Dx12AliasBuf`/culling o en `src/shader_dxil/`.
  3. (Higiene menor): actualizar `ESTADO_PROYECTO.md` a FASE 4b-2, limpiar 2 `#include` sobrantes en `dx12_queue_fence_x.cpp` y revisar latencia de `Atomic write` (`22.59 s` para `432.5 MB`).

## 2. Diagnóstico Vivo y Descartes Activos
- **Compuertas Bloque 4 verificadas directamente en `.agent_bridge/fase4b2_v013/`:**
  1. `world3d_test_summary.json` / `world3d_run.log`: `OK (0x00000000)`, `286.59 s`, `graceful`, `f=6234`, `device_lost=0`, `err=0`, `DM_ON_CS=0`, `StorePipeline_fail=0`, `inv_desc=0`, `PrivRAM=16 205.9 MB`, `RSS=15 189.3 MB`, `VRAM=5 342.0 MB`, menús `88.11%–88.87%`, Bink2 4K `14.70 s` (`29` frames distintos, `99.98%`), subtítulos `present=true / overlapped=0`, `AUDIBLE_START=22`.
  2. `persist_boot1/2_summary.json`: ambos `OK`, `graceful`, `f=3300/3420`, `ModeA=0`, `lib_hits=2125`, `lib_miss=0`, `lib_stores=0`, `fallbacks=0`, `dxc_us=n:0`.
  3. `gate1_debug_summary.json` / `gate1_debug.log`: `OK`, `112.71 s`, `graceful`, `f=3360`, `avg_fps_last5=61.96` (`max=63.0`), `DBG_ERR=0`, `DBG_CORR=0`, `DBG_WARN=0`, `LIVE_OBJECT=0`, `StorePipeline_fail=0`, `VFS_SPAM=0`, `device_lost=0`, `inv_desc=0`, Bink2 `14.69 s`, `AUDIBLE_START=3`, `PrivRAM=7 608.7 MB`, `RSS=4 451.9 MB`, `VRAM=1 847.0 MB`.
- **Banderas rojas abiertas para FASE 5 (verificadas en evidencia primaria):**
  1. **`StageInspector` `non_clear_pct=0%` (`stage_probe_f6184/f6209/f6234.json`, `stage_quad_2x2.png`, `verify_frame_006231.png`):** `depth` (`w=2001`), `gbuf0` (`w=834`), `gbuf1` (`w=834`), `scenecolor` (`w=1`), `post0` (`w=1`) siguen en `[0..0]` pese a `real_pct=100%` y `gpu=3048` indirect draws.
  2. **`kPrivRamHardPromoteMb=14800` intacto en `dx12_memory.cpp:776`:** provocó `12x Skipping promotion` (`PrivRAM 14880..14887 / 14800 MB`, `VRAM 3 332 MB`) y `8x Dx12AliasBuf CREATE FAILED` (`0x15E8xxxxxx`, `2.2–4.0 MB` truncadas a `64 KiB`) justo en `f=6171..6172`.
  3. **Latencia de escritura atómica (`22.59 s` para `432.5 MB` en `world3d_run`):** exige `--graceful-sec 45` (default actual de `run_test.py` es `15 s`) y se dispara incluso con solo `lib_stores=4`.
  4. **Higiene menor:** `ESTADO_PROYECTO.md` desfasado (dice FASE 4b-1 `fed9c5c`) y 2 `#include` sobrantes en `dx12_queue_fence_x.cpp`.
- **Zonas congeladas:** `src/shader_dxil/` (`MS=0x4D33000Cu`, `VS/PS/GS/CS=0x4D33000Bu`), `shader_cache/`, `isa_cache/`, `dx12_guest_blit.cpp`, invariantes FASE 4b-1 y 4b-2.
- **Descartes activos (NO reabrir):** `mapped-ro` / lock contention (`cs_trylock_fail=0`, `cs_load_miss=0`); falta de `isa_vs_*.bin`; `vs_no_raw`/`disp_fb`; agotamiento `persist` en menús; `kIndirectSanitizerHlsl` borrando `indirect_probes`; `[EN VIVO]` tapando Bink2; `RowPitch`/`fmt=27` en `StageInspector`; corrupción de tamaño en `0x1D1D110000`; `Aligned RAW UAV` como causa de TDR.

## 3. Cambios en el Árbol y Sondas
- **Base Git:** commit local **`fed9c5c`** (`ahead of 'origin/main' by 2`, **SIN `git add`/`commit`/`push`**).
- **Modificados (sin commit):** `17` archivos (`14` en `src/gpu_dx12/`, `BLOQUEOS_SUPERADOS.md` `#39`, `ESTADO_PROYECTO.md`, `SESION_ACTUAL.md`; `0` cambios en `src/shader_dxil/`).
- **DLL desplegada:** `mendoza_gtavi.dll` (`3 923 456 B`, paridad byte-a-byte `MATCH=True`).
- **Turno:** **`ANTIGRAVITY`** (en pausa post-auditoría FASE 4b-2 esperando luz verde del usuario).
- **Sondas `[TEMP-DIAG-*]` en `src/`:** **`0`**; `0` `tmp_*`, `0` `cache/*.tmp*`, `0` procesos activos.

## 4. Siguiente Acción Inmediata
1. Esperar luz verde del usuario para: (a) actualizar `ESTADO_PROYECTO.md` + crear commit local de respaldo de **FASE 4b-2** (sin `git push`), y (b) lanzar **FASE 5** (desbloqueo de `kPrivRamHardPromoteMb` / `[Dx12AliasBuf]` + micro-sonda de argumentos GPU `0x1D1D110000` y `CI/CP/PSI` sobre `depth`/`gbuf0` antes de decidir si se abre `src/shader_dxil/`).

## 5. Bitácora Condensada (máx. 10 hitos)
1. **21/12 21:14 — FASE 4b-1 (`#38`, `3 792 384 B`):** `f=6115`, `device_lost=0`, `evict=365`, `0` `DispatchMesh on compute PSO`, `PrivRAM=16 358.3 MB`, `RSS=20 688.5 MB`.
2. **21/12 21:26 — Checkpoint local `fed9c5c` + Lanzamiento FASE 4b-2 (`Ciclo 132`):** orden cerrada de 4 puntos cedida a `OPENCODE`.
3. **22/12 03:36–04:08 — Puntos 1–3 (`Ciclo 133–135`):** `want_uav` `256 MiB` + dirty sub-range UAV, `mapped-ro`, `graceful`, `RSS -6.29 GB`.
4. **22/12 07:15–08:45 — Sonda `[TEMP-DIAG-F4B2]`:** aisló `sum_dxil_all=2 005.5 MB`, `slot_refs_` duplicados (`201 047` entradas) y recarga `cs_6_6`.
5. **22/12 11:19 — Paso 1 (`dx12_pipeline.cpp`):** liberación + `shrink_to_fit()` de `*_dxil` (`PrivRAM -732.7 MB`), `f=7226`, `device_lost=0`.
6. **22/12 11:38 — Paso 2–3 + `world3d_run` (`3 923 456 B`, `0` sondas):** `f=6234`, `graceful`, `device_lost=0`, `gpu=3048/narg=0`, `PrivRAM=16 205.9 MB`, `RSS=15 189.3 MB`, `VRAM=5 342.0 MB`, `StageInspector non_clear_pct=0%`.
7. **22/12 11:46 — `persistence_2boots` + Gate 1 `DEBUG=1` + `#39`:** `ModeA=0` (`lib_hits=2125`), Gate 1 `0/0/0/0` @ `61.96 FPS`, Bink2 `14.69 s`; turno a `ANTIGRAVITY`.
8. **22/12 11:51 — Auditoría Adversarial FASE 4b-2 (`Ciclo 145`):** Bloque 4 y Puntos 1–4 verificados en evidencia primaria (`gpu=3048/narg=0`, `RSS -5.50 GB`, `4/4 graceful`, `0` sondas); detectado `kPrivRamHardPromoteMb=14800` aún bloqueando `0x15E8xxxxxx` (`8x Dx12AliasBuf CREATE FAILED`) y `Atomic write 22.59 s`; en pausa esperando luz verde del usuario.
