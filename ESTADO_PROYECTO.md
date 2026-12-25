# Estado del Proyecto — Mendoza | GTA VI (`v0.13-dx12` — FASE 7d APROBADA, `#42` Cerrado, Checkpoint Local FASES 5-7d)

## Entorno y Especificaciones

- CPU: AMD Ryzen 7 5700X (8 nucleos / 16 hilos).
- GPU: NVIDIA GeForce RTX 3070 Ti 8 GB (cap estricto VRAM 7 054 MB, DirectX 12 Agility SDK 618 / `D3D12Core.dll 1.618.5.0`, `ID3D12Device10`, `EnhancedBarriers=TRUE`, DRED 1.2, SM 6.6 `ResourceDescriptorHeap[]`, `MeshShaderTier=10`).
- RAM: 24 GB en host (cap emulador 16 384 MB).
- Almacenamiento: SSD.
- Stack: Windows 11 x64, C++20, DirectX 12 nativo + DXC (`dxc/dxcompiler.dll` + `dxc/dxil.dll 1.8.2505.32`), SDL3, ImGui DX12, build `RelWithDebInfo` (0 errores).
- ABIs granulares: `MS=0x4D33000Cu`, `VS/PS/GS/CS=0x4D33000Bu`.

## Hito y Alcance Actual (`v0.13-dx12` — FASES 5-7d Consolidadas, `#40-#42` Cerrados, 4/4 Compuertas PASS)

- Fases 1-3 (`v0.12-dx12`, `97e5814`, `BLOQUEOS_SUPERADOS.md` #34-#36):
  - Guardado atomico, cierre ordenado y Watchdog Adaptativo.
  - `is_compatible_typeless_view()`, claves `_S<hash>` (Blend+DS sanitizados), `FB_*` fuera de libreria y `.stamp`.
  - Retiro irreversible del telon y Gate 1 `DEBUG=1` `0/0/0/0` @ 62.1 FPS.

- Fase 4 + FASE 4b-1 (`v0.13-dx12`, `fed9c5c`, `BLOQUEOS_SUPERADOS.md` #37-#38):
  - ABI granular MS `0x4D33000Cu` (618 `.dxil` `ms_6_6`, `VS/PS/GS/CS=0x4D33000Bu`, `.stamp v=3`, `make_lib_key_w()`).
  - Menus restaurados (88.24%-88.81%) y `persist=7/458752` al limitar promocion SRV prematura de `0x1D1D110000` (174 MiB).
  - Estabilidad `world3d_run` con `device_lost=0`: invalidacion LRU/UAF (`touch_va_lru`, `dx12_slot70_on_resource_evicted`, `write_null_slot`, `g_persist_evict_epoch`, `out_keep_refs`, `kDeferredRetireLatencyFrames=6`), sub-lotes `kMaxOpsPerSubBatch=1024u`, triple guard `DispatchMesh on compute PSO` (0).

- FASE 4b-2 (`v0.13-dx12`, `2149698`, `BLOQUEOS_SUPERADOS.md` #39, `src/shader_dxil/` congelado, 4/4 compuertas PASS):
  - Indirectos GPU y UAV (`0x1D1D110000`): `kSlot70MaxUavPromoteBytes=256 MiB` solo para `want_uav==true`, sync dirty CPU->GPU por sub-rango coalescente (`CopyBufferRegion`), resolucion alias en `RecordedRootKind::Uav` y barreras UAV en `hit_slot`/tablas.
  - Presupuesto RAM/RSS/VRAM: `mapped-ro` para `dx12_pipeline_library.bin`, liberacion + `shrink_to_fit()` de `*_dxil` (-732.7 MB), dedup `slot_ref_sets_`, `kMaxDefaultSlabCount=4`, `kMaxAliasGpuTotalBytes=192 MiB`.
  - Cierre `graceful` real (`fast_exit_after_shutdown_`, `FILE_FLAG_SEQUENTIAL_SCAN`, `[Mendoza] Goodbye.`).

- FASE 5 Rama B (`v0.13-dx12`, `BLOQUEOS_SUPERADOS.md` #40):
  - Reuso de slabs `DEFAULT` existentes (`allow_new_slab=false`) antes de rechazar por `over_vram || over_priv`; umbrales recalibrados `kPrivRamSoftPromoteMb=13600`, `kPrivRamHardPromoteMb=15500`, `kPrivRamRtHardPromoteMb=15750`, `kPrivRamSmallBufHardMb=15950`.
  - Higiene: `--graceful-sec` default `45.0` en `tools/run_test.py`; retirados 2 `#include` sin uso en `dx12_queue_fence_x.cpp`.
  - Descarte confirmado: sanitizador GPU no borra argumentos validos (`pre == post`).

- Micro-FASE 6 (`v0.13-dx12`, `BLOQUEOS_SUPERADOS.md` #41):
  - `kPrivRamUavBufHardMb=16050ULL` con prioridad `is_rt_or_ds` > `is_uav_buf` > `is_small_buf` > `kPrivRamHardPromoteMb` y `uav={}` en `Skipping promotion` (0 skips de 174 MB en `sonda_f6_r2`).
  - Causa raiz de lectura en ceros del pool UAV de 174 MiB aislada en `dx12_resource_tracker.cpp` (resuelta luego en FASE 7-7d, `#42`).

- FASE 7 -> FASE 7d (`v0.13-dx12`, `BLOQUEOS_SUPERADOS.md` #42, auditada y APROBADA al 100% en evidencia primaria, `src/shader_dxil/` 100% congelado):
  - Blindaje Upload Ring / `Slot70`: prohibido cachear `slice.is_overflow == true` en `g_raw_desc_frame_cache` / `g_tls_raw_cache` e invalidacion `dx12_slot70_on_upload_ring_wrap()` en `flush_sub_batch()` (`up ov=0, stalls=0, device_lost=0`).
  - Sync UMA incremental lock-free por pagina 4 KiB + bitset 64 B: `std::shared_ptr<UmaSyncState>` con `state_mtx` fino, `VirtualQuery` por region `MEM_COMMIT`, hashing `uint64_t`, `try_allocate_upload_no_overflow()`, manejo explicito `non-zero -> zero` sin pisar lineas GPU-only (`curr_nz == 0 && prev_nz == 0`), coalescing multi-pagina solo `gap == 0`, commit transaccional por prefijo, cierre TOCTOU `is_gpu_written_uav`, liberacion garantizada en `retire_uma_sync_state()` y presupuesto separado `frame_uma_syncs_used_`.
  - Telemetria acumulada sin `CAP HIT` en `Shutdown` (`uma_total`, `uma`, `skip`, `alias_fail`).
  - Build final limpio unico sin sondas (`0` `[TEMP-DIAG-*]` en `src/`): `build-relwithdebinfo` 0 errores, paridad SHA-256 raiz == `bin/` == `gate2_clean` == `gate1_debug` = `4D855790422A3B4AD0FB93E970AD8D97106F4E095A1556FA84FBAEEB0E3DAFA4` (`3 957 760 B`, `2026-12-24 15:41:19`).
  - `mendoza_dxil_microtest.exe`: `13/13 PASS` (`seen=13 ok=13 failed=0` + `Fallbacks signed`).
  - Corrida A r3 (`.agent_bridge/fase7d_v013/corrida_a_r3/`, `290.44 s`, `f=4474`): `M1/M2 eq_cpu=34/34` (`neq_cpu=0`, `lines64_zeroed=19525`), args indirectos `{gx=33/623/16}` vivos incluso GPU-only (`op=55`), `s17=6/6` (`s17_eq=5`), `MSP=0.0` en 112/112 mesh draws, `DEPTH dir_draw (n=41)` `PSI=406405.5`.
  - Corrida B Gate 2 limpio (`.agent_bridge/fase7d_v013/gate2_clean/`, `4D855790...DAFA4`): `OK 0x0`, `363.96 s`, `graceful/Goodbye`, `f=4906`, `dx12_draws=3564`, `in_3d_world=true`, `device_lost=0`, `up(ov=0 stalls=0 wraps=60..69)`, `PrivRAM_peak=16 150.8 MB` (`priv_max=16 177 <= 16 384`), `RSS_peak=13 554.6 MB`, `VRAM_tot_peak=6 081.0 MB <= 7 054`, `ERR=0`, `DBG_ERR=0`, `DBG_WARN=0`, `Atomic write 433.1 MB ok=1 err=0`.
    - `Shutdown`: `uma_total(exec_us=765669 uma_syncs_last_frame=0) uma(sc=45400 ms=165135.1 mb=363.8 ops=71982 z=111511 nosl=0 mcap=0) skip(rt=2742 uav=7 buf=4295 tex=5316 priv_over16050=3142 priv_max=16177) alias_fail=4283`.
    - `stage_probe_f4838.json`: `depth=0%`, `gbuf0=0%`, `gbuf1=0%`, `scenecolor=12.5%` (`nan=415974 inf=44826`), `post0=0%`.
  - Corrida C Gate 1 `DEBUG=1` (`.agent_bridge/fase7d_v013/gate1_debug/`, misma DLL `4D855790...DAFA4`): `OK 0x00000000`, `197.77 s`, `graceful/Goodbye`, `f=8280`, `avg_fps_last5=61.94`, `max_fps_seen=62.7`, `DBG_ERR=0`, `DBG_CORRUPTION=0`, `DBG_WARN=0`, `LIVE_OBJ=0`, `STORE_PIPE_FAIL=0`, `DRED_FALLOS=0`, `device_lost=0`, `invalid_desc=0`, `overflows=0`, `ERR=0`, Bink2 4K `450/450` (`14.76..15.00 s`, `avg=52.42 FPS`, `sk=0/0`, `0` popups), audio `AUDIBLE_START` (`pk=0.299`, `err=0`, `xapu enq=150 deq=150`), `PrivRAM_peak=7 636.9 MB`, `RSS_peak=4 477.0 MB`, `VRAM_tot_peak=1 740.0 MB`.
    - `Shutdown`: `uma_total(exec_us=383 uma_syncs_last_frame=0) uma(sc=30675 ms=30235.9 mb=0.0 ops=12 z=0 nosl=0 mcap=0)`.

## Sistemas Confirmados Funcionando

- Runtime DX12 nativo y ABI Scarlett (`src/gpu_dx12/`):
  - Agility SDK 618, `ID3D12Device10`, `EnhancedBarriers`, DRED 1.2 (one-shot).
  - `DeviceSlot70` con Lazy Promotion + `TEXTURE1D->2D` + invalidacion LRU/UAF y deferred release seguro + blindaje `!slice.is_overflow`.
  - `Dx12ResourceTracker` O(1)/O(dirty) + sync UMA incremental lock-free con coalescing `gap == 0`, `Dx12MemoryManager`.
  - `Dx12DescriptorManager` (SM 6.6 bindless + Dynamic Descriptor Ring `[1..65 535]` + alineacion RAW 16 B).
  - `Dx12Detile` (`SW_4KB_S v8` `cs_6_6`), `Dx12Swapchain` (SDL3 + icono nativo 64x64 + `wait_event_pumping_hwnd`) y `PresentX`.

- Estabilidad de memoria y objetos COM:
  - `MendozaFenceX` en pagina `VirtualAlloc(4096)` + `[Dx12WviGuard]`.
  - Mitigacion silenciosa `blk11a40_guard` (0 `[VEH-Breakpoint]`).
  - Rate-limit de First-Chance exceptions en `launcher_main.cpp` y `VehHandler`.
  - `raw_get_file_attributes_w()` en sondeos centinela.

- Traductor RDNA2 -> IR SSA -> HLSL SM 6.6 -> DXIL (`src/shader_dxil/`):
  - `rdna2_decoder`, `rdna2_cfg`, `rdna2_ir`, `rdna2_pso_parser`, `hlsl_emitter`, `hlsl_emitter_mesh`, `isa_cache`, `dxil_compiler` (`MS=0x4D33000Cu`, `VS/PS/GS/CS=0x4D33000Bu`).
  - `mendoza_dxil_microtest.exe` (13/13 PASS).

- Compilacion de PSOs, Prelaunch y UI (`src/gpu_dx12/` + `tools/`):
  - `mendoza_shader_precompile.exe` (`--bake-pso` multi-hilo headless), `tools/Mendoza_GTAVI_Prelaunch.ps1`, `Jugar_Mendoza_GTAVI.bat`, `dx12_pso_shared.h`.
  - `ID3D12PipelineLibrary1` (`mapped-ro`, 2 048 MB cap).
  - `Dx12PrecompileUI` (emblema Art Deco, telon + spinner, popup -27%), `Dx12StageInspector` (`F3`/`F4`) y `Dx12RenderPassGraph`.

- Video, audio, entrada y VFS:
  - Bink2 4K (14.69-15.00 s, 0 popup) + filtro multi-instancia (`F2`).
  - Audio Windows Spatial + Opus (`xapu.dll`) + `chad.dll` + XMA2 (`AudioTelemetry` verificado).
  - `MendozaDStorageQueue` (`BCPack` rANS), `XGameSave` (`S_OK` en RAM) e `InputBridge` (13/13 pasos + `--subtitles`).

## Bloqueos Activos (Resumen post-Cierre `#42`)

- P0 Rendimiento UMA (`scan_us = 164.37 s` en `gate2_clean`, `30.24 s` en `gate1_debug`):
  - `notify_range_cpu_write()` (4-8 B) invalida el dedup por frame y dispara ~324 barridos completos/frame de 174 MiB.
  - `Shutdown` omite `uma.scan_us` y `[World3D-Perf]` descarta `exec_sub.uma_us`.

- P0 Geometria 3D (`MSP=0.0` en 112/112 mesh draws) y `Dx12Slot70` / `Dx12AliasBuf`:
  - 3 defectos confirmados en `src/gpu_dx12/dx12_slot70.cpp`: Bug A (`fmt == 0x1688u` sin alineacion `(cand & 3ULL) == 0`), Bug B (`lazy_w3` usa `width` como stride en `fmt == 0x1688u`, afectando `s17+0x20`), Bug C (`Slot70` con `trk=false` omite `try_lookup_alias_gpu_buf_srv()` y cae a Upload Ring truncado a `4096 B` con `stride=0`, afectando `s17+0x80`).
  - `Dx12AliasBuf`: `skip.buf=4295` vs `alias_fail=4283` bajo `PrivRAM > 15 950 MB` (`g_alias_gpu_buf_mtx` retenido bloqueando `trim_alias_gpu_buf_cache()`, sin cache negativo por frame) y `alias_buf_fingerprint()` stale en `0x1C6C810000` (`src_off=0x100000`).
  - Bandera roja observada: `DEPTH dir_draw (n=41)` marco `PSI=406405.5` frente a `depth=0.00%` en `stage_probe_f4462.json` (`captured_op_idx=76`), y `scenecolor=12.5%` NaN/Inf en `stage_probe_f4838.json`.

- P2 Higiene de cierre:
  - `--graceful-sec 45.0` adoptado en `tools/run_test.py`; `Atomic write` variable (579 ms-22.6 s).

- P4 Diferidos:
  - Brillo/tonemap PS, persistencia opt-in de `XGameSave`, erradicacion raiz UAF `+0x1A4` y modularizacion de archivos `>950` lineas.
