# Estado del Proyecto — Mendoza | GTA VI (`v0.13-dx12` — FASE 11 Entregada para Auditoria, `src/shader_dxil/` Congelado)

## Entorno y Especificaciones

- CPU: AMD Ryzen 7 5700X (8 nucleos / 16 hilos).
- GPU: NVIDIA GeForce RTX 3070 Ti 8 GB (cap estricto VRAM 7 054 MB, DirectX 12 Agility SDK 618 / `D3D12Core.dll 1.618.5.0`, `ID3D12Device10`, `EnhancedBarriers=TRUE`, DRED 1.2, SM 6.6 `ResourceDescriptorHeap[]`, `MeshShaderTier=10`).
- RAM: 24 GB en host (cap emulador 16 384 MB).
- Almacenamiento: SSD.
- Stack: Windows 11 x64, C++20, DirectX 12 nativo + DXC (`dxc/dxcompiler.dll` + `dxc/dxil.dll 1.8.2505.32`), SDL3, ImGui DX12, build `RelWithDebInfo` (0 errores).
- ABIs granulares: `MS=0x4D33000Cu`, `VS/PS/GS/CS=0x4D33000Bu`.

## Hito y Alcance Actual (`v0.13-dx12` — FASES 5-10 Consolidadas, `#40-#43` Cerrados, `src/shader_dxil/` 100% Congelado)

- Fases 1-3 (`v0.12-dx12`, `97e5814`, `BLOQUEOS_SUPERADOS.md` #34-#36):
  - Guardado atomico, cierre ordenado y Watchdog Adaptativo.
  - `is_compatible_typeless_view()`, claves `_S<hash>` (Blend+DS sanitizados), `FB_*` fuera de libreria y `.stamp`.
  - Retiro irreversible del telon y Gate 1 `DEBUG=1` `0/0/0/0` @ 62.1 FPS.

- Fase 4 + FASE 4b-1 (`v0.13-dx12`, `fed9c5c`, `BLOQUEOS_SUPERADOS.md` #37-#38):
  - ABI granular MS `0x4D33000Cu` (618 `.dxil` `ms_6_6`, `VS/PS/GS/CS=0x4D33000Bu`, `.stamp v=3`, `make_lib_key_w()`).
  - Menus restaurados (88.24%-88.81%) y `persist=7/458752` al limitar promocion SRV prematura de `0x1D1D110000` (174 MiB).
  - Estabilidad `world3d_run` con `device_lost=0`: invalidacion LRU/UAF (`touch_va_lru`, `dx12_slot70_on_resource_evicted`, `write_null_slot`, `g_persist_evict_epoch`, `out_keep_refs`, `kDeferredRetireLatencyFrames=6`), sub-lotes `kMaxOpsPerSubBatch=1024u`, triple guard `DispatchMesh on compute PSO` (0).

- FASE 4b-2 (`v0.13-dx12`, `2149698`, `BLOQUEOS_SUPERADOS.md` #39, 4/4 compuertas PASS):
  - Indirectos GPU y UAV (`0x1D1D110000`): `kSlot70MaxUavPromoteBytes=256 MiB` solo para `want_uav==true`, sync dirty CPU->GPU por sub-rango coalescente (`CopyBufferRegion`), resolucion alias en `RecordedRootKind::Uav` y barreras UAV en `hit_slot`/tablas.
  - Presupuesto RAM/RSS/VRAM: `mapped-ro` para `dx12_pipeline_library.bin`, liberacion + `shrink_to_fit()` de `*_dxil` (-732.7 MB), dedup `slot_ref_sets_`, `kMaxDefaultSlabCount=4`, `kMaxAliasGpuTotalBytes=192 MiB`.
  - Cierre `graceful` real (`fast_exit_after_shutdown_`, `FILE_FLAG_SEQUENTIAL_SCAN`, `[Mendoza] Goodbye.`).

- FASES 5-7d (`v0.13-dx12`, `27fe273`, `BLOQUEOS_SUPERADOS.md` #40-#42, 4/4 compuertas PASS):
  - Reuso de slabs `DEFAULT` existentes, prioridad `kPrivRamUavBufHardMb=16050ULL`, higiene `--graceful-sec 45.0`.
  - Sync UMA incremental lock-free por pagina 4 KiB + bitset 64 B (`std::shared_ptr<UmaSyncState>` con `state_mtx` fino, coalescing multi-pagina `gap == 0`, commit transaccional por prefijo, blindaje `!slice.is_overflow`, `try_allocate_upload_no_overflow()`, `M1/M2 eq_cpu=34/34` en `0x1D1D110000`).

- FASES 8-10 (`v0.13-dx12`, `BLOQUEOS_SUPERADOS.md` #43, auditadas al 100% en evidencia primaria, `src/shader_dxil/` 100% congelado):
  - Aceleracion UMA (`uma.ms` en Gate 1 `30 235.9 -> 553.7 ms`, barrido targeted sobre `dirty_cpu_ranges`, cache `com_query_mem_region_cached`, fallback seguro `target_pages > 4096u`, telemetria `scan_us`/`uma_pre`).
  - Correccion de Bugs A/B/C en `dx12_slot70.cpp` + `Dx12AliasBuf` (fingerprint 64 KiB, backoff multi-frame, liberacion de `g_alias_gpu_buf_mtx` antes de `create_default_resource()` y de las 3 llamadas a `upload_alias_buf_chunks()`, bajando `alias_fail` de `9 982` a `0..3`).
  - Dynamic Descriptor Ring `[1..65 535]` por tramos con fence GPU (`aux_wait_mtx_` independiente, `dyn_fence_waits=0`, `invalid_desc=0`), `recycle_completed_locked()` propagando `bool head_reset` + `upload_idle_reset_count_` + `upload_ring_epoch_` (`up ov=0 stalls=0`), `retire_frame = frame + 1` con `sub_fence > 0`, deduplicacion `deferred_native_unique_` y `drain_retired_deferred()` sin HOL blocking, fix de cooldown `current_frame >= last_ef` (`Pressure` `1 520 -> 26`), desglose de memoria por propietario (`guest_phys 7 119 + unified 5 123 = 12 242 MB`) y trampa permanente `post_exec_hr`/`post_sig_hr` + `NonLocalVRAM`/`AvailPF`.
  - DLL limpia unica verificada (`0` `[TEMP-DIAG-*]` en `src/`, `0` errores de build, paridad SHA-256 raiz == `build-relwithdebinfo\bin\`): `4EFF893A64F9D4488DEBDF2BDE3F189D25C0AF67AF5F4FA6D0F8AF9E30ABE95D` (`3 992 064 B`).
  - `mendoza_dxil_microtest.exe`: `13/13 PASS` + `4` fallbacks firmados (`abi=0x4D33000B`).
  - Gate 2 limpio (`.agent_bridge/fase10_v013/gate2_clean/`, `w3d_f=151`, `264.09 s`): `OK 0x00000000`, `graceful/Goodbye`, `ERR=0`, `WIN_SYS=0`, `WIN_APP=0`, `device_lost=0`, `PrivRAM_peak=15 891.0 MB <= 16 384`, `RSS_peak=15 850.3 MB <= 16 384`, `VRAM_total_peak=5 759.0 MB <= 7 054`, `priv_over16050=0`, `up(ov=0 stalls=0 wraps=112)`, `dyn_peak=26 654`, `dyn_fence_waits=0`, `invalid_desc=0`, `alias_fail=0`, `subtitle_check` (`present=true`, `frames_with_text=7`, `frames_overlapped=0`), `Atomic write 435.9 MB ok=1 err=0`.
  - Gate 2 StageProbe (`.agent_bridge/fase10_v013/gate2_stage_probe/`, misma DLL, `w3d_f=181`, `211.76 s`): `OK 0x00000000`, `graceful/Goodbye`, `ERR=0`, `WIN_SYS=0`, `WIN_APP=0`, `device_lost=0`, `PrivRAM_peak=16 017.3 MB <= 16 384`, `RSS_peak=14 781.7 MB <= 16 384`, `VRAM_total_peak=5 840.0 MB <= 7 054`, `up(ov=0 stalls=0 wraps=87)`, `dyn_fence_waits=0`, `invalid_desc=0`, `alias_fail=3`, `stage_probe_f4957.json` (`scenecolor=2.36% nan=0 inf=0`, `depth/gbuf0/gbuf1/post0=0%`), `subtitle_check` (`present=true`, `frames_with_text=6`, `frames_overlapped=0`).
  - Gate 1 `DEBUG=1` real (`.agent_bridge/fase10_v013/gate1_debug/`, misma DLL, `MENDOZA_DX12_DEBUG=1`, `ID3D12Debug6` / `DebugLayer=ON` / `GBV=OFF`, `204.0 s`, `frame=8460`): `OK 0x00000000`, `graceful/Goodbye`, `ERR=0`, `WIN_SYS=0`, `WIN_APP=0`, `d3d12_debug_errors=0`, `warnings=0`, `device_lost=0`, `invalid_desc=0`, `overflows=0`, `wraps=227`, `idle_resets=312`, `dyn_peak=205`, `dyn_fence_waits=0`, `uma.ms=553.7 ms`, `PrivRAM_peak=7 614.1 MB`, `RSS_peak=4 460.5 MB`, `VRAM_total_peak=1 848.0 MB`, Bink2 4K `450/450` en `14.99 s` a `61.9 FPS` (`sk=0/0`), audio intacto (`pk=0.201..0.299`, `sa err=0`, `xapu enq=150 deq=150`).
  - `Corrida A` madura de FASE 9 (`w3d_f=17`, `frame=5160`): misterio `DEPTH dir_draw` resuelto (`DepthWriteMask=0` en `op=37, 229..237`; fullscreen `op=0 batch=18` posterior a `cap_op=231`) y `451/451` mesh draws con `MSI=313 600` y `MSP=0` pese a `s17 route=tracked eq=true`.

## Sistemas Confirmados Funcionando

- Runtime DX12 nativo y ABI Scarlett (`src/gpu_dx12/`):
  - Agility SDK 618, `ID3D12Device10`, `EnhancedBarriers`, DRED 1.2 (one-shot), trampa permanente `post_exec_hr`/`post_sig_hr` + `NonLocalVRAM`/`AvailPF`.
  - `DeviceSlot70` con Lazy Promotion + Bugs A/B/C corregidos + `TEXTURE1D->2D` + invalidacion LRU/UAF y deferred release seguro + blindaje `!slice.is_overflow`.
  - `Dx12ResourceTracker` O(1)/O(dirty) + sync UMA incremental lock-free targeted (`gap == 0`) + drenaje `frame + 1` sin HOL blocking (`deferred_native_unique_`), `Dx12MemoryManager` con desglose de presion por propietario.
  - `Dx12DescriptorManager` (SM 6.6 bindless + Dynamic Descriptor Ring `[1..65 535]` por tramos con fence + alineacion RAW 16 B).
  - `Dx12Detile` (`SW_4KB_S v8` `cs_6_6`), `Dx12Swapchain` (SDL3 + icono nativo 64x64 + `wait_event_pumping_hwnd`) y `PresentX`.

- Estabilidad de memoria y objetos COM:
  - `MendozaFenceX` en pagina `VirtualAlloc(4096)` + `[Dx12WviGuard]`.
  - Mitigacion silenciosa `blk11a40_guard` (0 `[VEH-Breakpoint]`).
  - Rate-limit de First-Chance exceptions en `launcher_main.cpp` y `VehHandler`.
  - `raw_get_file_attributes_w()` en sondeos centinela.

- Traductor RDNA2 -> IR SSA -> HLSL SM 6.6 -> DXIL (`src/shader_dxil/`):
  - `rdna2_decoder`, `rdna2_cfg`, `rdna2_ir`, `rdna2_pso_parser`, `hlsl_emitter`, `hlsl_emitter_mesh`, `isa_cache`, `dxil_compiler` (`MS=0x4D33000Cu`, `VS/PS/GS/CS=0x4D33000Bu`).
  - `mendoza_dxil_microtest.exe` (`13/13 PASS`).

- Compilacion de PSOs, Prelaunch y UI (`src/gpu_dx12/` + `tools/`):
  - `mendoza_shader_precompile.exe` (`--bake-pso` multi-hilo headless), `tools/Mendoza_GTAVI_Prelaunch.ps1`, `Jugar_Mendoza_GTAVI.bat`, `dx12_pso_shared.h`.
  - `ID3D12PipelineLibrary1` (`mapped-ro`, 2 048 MB cap).
  - `Dx12PrecompileUI` (emblema Art Deco, telon + spinner, popup -27%), `Dx12StageInspector` (`F3`/`F4`) y `Dx12RenderPassGraph`.

- Video, audio, entrada y VFS:
  - Bink2 4K (`14.99 s`, 0 popup) + filtro multi-instancia (`F2`).
  - Audio Windows Spatial + Opus (`xapu.dll`) + `chad.dll` + XMA2 (`AudioTelemetry` verificado).
  - `MendozaDStorageQueue` (`BCPack` rANS), `XGameSave` (`S_OK` en RAM) e `InputBridge` (`13/13` pasos + `--subtitles`).

## Bloqueos Activos (Resumen)

- FASE 11 entregada por `OPENCODE` (pendiente de auditoria `ANTIGRAVITY`, base `ec1a13c`, `src/shader_dxil/` 100% congelado, 0 `[TEMP-DIAG-*]` en `src/`):
  - Eje 1 (1.1-1.4) + Paso B en `src/gpu_dx12/`: `FirstElement * elem_bytes` anti-overflow en `guest_create_srv`/`guest_create_uav`, propagacion `bound_cbv_heap` -> `s23` acotada a `<= 1024` descriptores solo en ops consumidoras (`ExecuteIndirect DispatchMesh` o `out_consts[21] != 0`) en modo `allow_promote=false`, dos pasadas en `resolve_op_roots` + promocion coherente de `Dx12AliasBuf` + fallback Upload Ring 64 KiB, y copia alineada a 16 B para RAW SRV read-only `<= 64 KiB`.
  - Eje 3 (3.1-3.3) completado: `ReportLiveDeviceObjects` antes de `UnregisterMessageCallback`/`safe_release(info_queue1)`, drenaje `latest_frame() + 1ULL` sin HOL blocking en `dx12_slot70.cpp`, y proteccion `emitted_copy_on_hit` / `dirty_gen` en `Dx12AliasBuf`.
  - DLL limpia final verificada (`0` errores de build, paridad SHA-256 raiz == `build-relwithdebinfo\bin\`): `47E03AFCA37FB1CFA6A7A36221E1B9AA621C57E47B9146448D69EC899476E7CE` (4 000 256 B); `mendoza_dxil_microtest.exe` 13/13 PASS + 4 fallbacks firmados.
  - Gate 2 limpio (`.agent_bridge/fase11_v013/gate2_clean/`, 181.62 s, `frame=5156`): `OK 0x00000000`, `graceful/Goodbye`, `device_lost=0`, `VRAM_total_peak=5 382.0 MB <= 7 054`, `PrivRAM_peak=15 839.4 MB <= 16 384` (`priv_over16050=0`), `RSS_peak=16 144.0 MB <= 16 384`, `up(ov=0 stalls=0 wraps=96)`, `dyn_peak=37 823`, `dyn_fence_waits=0`, `invalid_desc=0`, `alias_fail=0`, `Atomic write 445.6 MB ok=1 err=0`.
  - Gate 1 `DEBUG=1` (`.agent_bridge/fase11_v013/gate1_debug/`, misma DLL, 197.44 s, `frame=8400`): `OK 0x00000000`, `graceful/Goodbye`, `fps=61.9` (`avg_fps_last5=61.98`), Bink2 4K `450/450` en 15.06 s (`sk=0/0`), audio intacto (`sa err=0`, `xapu enq=150 deq=150`), `0` `[D3D12-DEBUG][ERROR]`, `0` warnings en runtime, `ReportLiveDeviceObjects` visible en log con 0 objetos hijos fugados (`Live ID3D12Device ... Refcount: 3`).

- P0 Geometria 3D (`MSP=0` en cache `-Od`): en FASE 11 la prueba A/B aislada `-O3` sobre `ms_6_6_0d14aa984faba179_4d33000c.dxil` (`.agent_bridge/fase11_v013/o3_ab/f11_probe_o3_v3.txt`) demostro `MSP=1016`, `CI=1016`, `CP=964` (`KEYDRAW[0] MSI=128 MSP=46`, `s17+0x40 route=alias eq_cpu=1`) frente a `MSP=0` en `-Od`. Cache `-Od` restaurada con SHA-256 exacto (`F03ED18B7900B7AE7C3DA59A91F50E9DC1BEBEE2787F4C2B17CE0760074BB0D9`); pendiente descongelar `src/shader_dxil/` en FASE 12.

- P1 Vigilancia de `0x887A0005` y margen de memoria host: `device_lost=0` en Gate 2 y Gate 1 limpios de FASE 11; vigilar margen ajustado de `RSS` (`16 144.0 / 16 384 MB`) y `dyn_peak` (`37 823`) en corridas mas largas (`w3d_f > 150`) y al activar `-O3` en FASE 12.

- P2 Higiene menor registrada en contra-auditoria FASE 11 para FASE 12: condicionar cacheo negativo de `write_srv` a `allow_promote` (`dx12_slot70.cpp:1426-1431, 1894-1896`), evitar `mark_gpu_written` especulativo en barrido `s23` (`dx12_slot70.cpp:1809-1816`), alinear `+ 1ULL` en `alloc_or_reuse_persist_tex_slot` (`dx12_slot70.cpp:409`), limpiar `bound_cbv_heap` en `cmd_reset`/`cmd_clear_state` y retirar includes sin uso (`<fstream>`, `<atomic>`).

- P4 Diferidos: brillo/tonemap PS, persistencia opt-in de `XGameSave`, erradicacion raiz UAF `+0x1A4`, modularizacion de archivos `>950` lineas.
