# Estado del Proyecto - Mendoza | GTA VI (`v0.13-dx12` - FASES 15-16 Consolidadas, `#01-#45` Cerrados, 4/4 Compuertas PASS, ABI `0x4D33000Fu`)

## Entorno y Especificaciones

- CPU: AMD Ryzen 7 5700X (8 nucleos / 16 hilos).
- GPU: NVIDIA GeForce RTX 3070 Ti 8 GB (cap estricto VRAM 7 054 MB, DirectX 12 Agility SDK 618 / `D3D12Core.dll 1.618.5.0`, `ID3D12Device10`, `EnhancedBarriers=TRUE`, DRED 1.2, SM 6.6 `ResourceDescriptorHeap[]`, `MeshShaderTier=10`).
- RAM: 24 GB en host (cap emulador 16 384 MB).
- Almacenamiento: SSD.
- Stack: Windows 11 x64, C++20, DirectX 12 nativo + DXC (`dxc/dxcompiler.dll` + `dxc/dxil.dll 1.8.2505.32`), SDL3, ImGui DX12, build `RelWithDebInfo` (0 errores).
- ABI sincronizado activo: `0x4D33000Fu` (`VS/PS/GS/MS/CS`, sustituyendo los ABIs historicos `0x4D33000B`/`0x4D33000D` de fases previas; `MS` en `-O3`, `CS < 384 KB` HLSL en `-O3` incluyendo `cs_884b5f1452b1f80e`, `is_giant_compute >= 384 KB` HLSL en `-Od`).
- Microtests vigentes: `mendoza_dxil_microtest.exe` `22/22 PASS` + 4 fallbacks firmados (sustituyendo el hito historico `13/13 PASS`).

## Hito y Alcance Actual (`v0.13-dx12` - FASES 1-16 Consolidadas, `#01-#45` Cerrados, 4/4 Compuertas PASS)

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
  - `rdna2_decoder`, `rdna2_cfg`, `rdna2_ir`, `rdna2_pso_parser`, `hlsl_emitter`, `hlsl_emitter_mesh`, `isa_cache`, `dxil_compiler` (ABI sincronizado `0x4D33000Fu` en `VS/PS/GS/MS/CS`, `MS` en `-O3`, `CS < 384 KB` HLSL en `-O3`, `is_giant_compute >= 384 KB` en `-Od`).
  - `mendoza_dxil_microtest.exe` (`22/22 PASS` + `4` fallbacks firmados).

- Build Ninja y herramientas:
  - `tools/cl_oemcp_launcher.cmd` en `CMAKE_CXX_COMPILER_LAUNCHER` (`MSVC` + `Ninja`) con `#deps 324..341` verificado bajo shells CP850 y UTF-8.

- Compilacion de PSOs, Prelaunch y UI (`src/gpu_dx12/` + `tools/`):
  - `mendoza_shader_precompile.exe` (`--bake-pso` multi-hilo headless), `tools/Mendoza_GTAVI_Prelaunch.ps1`, `Jugar_Mendoza_GTAVI.bat`, `dx12_pso_shared.h`.
  - `ID3D12PipelineLibrary1` (`mapped-ro`, 2 048 MB cap).
  - `Dx12PrecompileUI` (emblema Art Deco, telon + spinner, popup -27%), `Dx12StageInspector` (`F3`/`F4`) y `Dx12RenderPassGraph`.

- Video, audio, entrada y VFS:
  - Bink2 4K (`14.99 s`, 0 popup) + filtro multi-instancia (`F2`).
  - Audio Windows Spatial + Opus (`xapu.dll`) + `chad.dll` + XMA2 (`AudioTelemetry` verificado).
  - `MendozaDStorageQueue` (`BCPack` rANS), `XGameSave` (`S_OK` en RAM) e `InputBridge` (`13/13` pasos + `--subtitles`).

- FASE 11 (`v0.13-dx12`, checkpoint `742eb75`, `src/shader_dxil/` congelado):
  - `FirstElement * elem_bytes` anti-overflow en `guest_create_srv`/`guest_create_uav`, propagacion acotada `bound_cbv_heap` -> `s23` (`<= 1024`, ops consumidoras, `allow_promote=false`), 2 pasadas `resolve_op_roots` + promocion `Dx12AliasBuf` + copia alineada 16 B para RAW SRV read-only `<= 64 KiB`.
  - `ReportLiveDeviceObjects` visible en log con 0 fugas hijas, drenaje `latest_frame() + 1ULL` sin HOL en `dx12_slot70.cpp`, proteccion `emitted_copy_on_hit` / `dirty_gen` en `Dx12AliasBuf` y prueba A/B aislada `-O3` (`MSP=1016`, `CI=1016`, `CP=964` en `0d14aa984faba179`).

- FASES 12-14 (`v0.13-dx12`, `BLOQUEOS_SUPERADOS.md` #44, auditadas al 100% en evidencia primaria, 4/4 compuertas PASS):
  - `src/shader_dxil/dxil_compiler.{h,cpp}` (FASE 12, congelado en FASES 13-14): `kLifterAbiHashMs = 0x4D33000Du` con `-O3` forzado exclusivamente para `ms_6_6` (`VS/PS/GS/CS = 0x4D33000Bu` intacto), `654` MS `4d33000d` y `3 189` PSOs limpios en `cache/dx12_pipeline_library.bin` (`M5_4D33000C = 0`, `0` fallos).
  - Estabilizacion `src/gpu_dx12/` + `src/os_vfs/`: offload asincrono `Load*Pipeline` con guarda `!is_bink_video_active()` y throttle de cold compile bajo `PrivRAM >= 15 500 MB || AvailPhys < 2 048 MB`; piso seguro `frame_id >= retire_frame && completed_fence >= retire_fence` con `retire_frame = cur_frame + 1` y `cmd_list_recording_` intacto en sub-lotes internos; `kMaxUploadBytesPerSubBatch = 48 MiB` + `recycle_completed_uploads()` + `dx12_slot70_on_upload_ring_wrap()` selectivo; recorte controlado de Working Set (`VirtualUnlock` sobre `g_phys_canon_base` y `library_map_view_` + valvula `EmptyWorkingSet` cuando `AvailPhys < 2 048 MB`) + telemetria `PROCESS_MEMORY_COUNTERS_EX2`; `guest_wants_buf` rechazando no-buffers y `kAuxFmtLoHasBufStride` (`0x40000000u`) propagando stride en buffers tipados (`S23[0x93]` -> `w3 = 0x80000004`); `retire_fence` en `Dx12StageInspector`; limpieza de `#include <fstream>` en `dx12_cmdlist_draw.cpp`.
  - Retencion `.agent_bridge/`: purgados `145` `verify_frame_*.png` intermedios de `fase12_v013/` y `0` archivos `.bin`/`.dll`/`.dmp` dentro de `.agent_bridge/`.
  - Binario unico limpio (`0` `[TEMP-DIAG-*]` en `src/` y `tools/`, `build-relwithdebinfo` `0` errores, `mendoza_dxil_microtest.exe` `13/13 PASS` + `4` fallbacks firmados `MICROTEST_RC=0`): `mendoza_gtavi.dll` (`4 004 864 B`), SHA-256 verificado antes y despues de las 3 corridas (`raiz == build-relwithdebinfo\bin\`): `CA08179662B9FD4D6C6CFD46098638FAE0664E45CA45368E772577CB1C2171B0`.
  - Corrida A `gate2_clean` (`.agent_bridge/fase14_v013/gate2_clean/`, `253.88 s`, `frame=5016`): `OK 0x00000000`, `graceful/Goodbye`, `error_count=0`, `device_lost=0`, `invalid_desc=0`, `up(ov=0 stalls=0 wraps=142)`, `VRAM_app_max=4 151 MB` (`vram_total_peak=5 661.0 MB <= 7 054`), `PrivRAM_peak=15 950.4 MB <= 16 384`, `RSS_peak=13 404.8 MB` (`3 780-4 975 MB` post-trim), `AvailPhys=2 445-4 078 MB`, `Atomic write 411.5 MB ok=1 err=0`, `subtitle_check` (`frames_overlapped=1` verificado visualmente como falso positivo sobre FMV Bink2 Art Deco `verify_frame_005008.png`).
  - Corrida B `gate2_stage_probe` (`.agent_bridge/fase14_v013/gate2_stage_probe/`, `221.48 s`, `frame=4969`, `w3d_f>=121`): `OK 0x00000000`, `graceful/Goodbye`, `error_count=0`, `device_lost=0`, `invalid_desc=0`, `up(ov=0 stalls=0 wraps=132)`, `VRAM_app_max=4 459 MB` (`vram_total_peak=6 003.0 MB <= 7 054`), `PrivRAM_peak=16 146.9 MB <= 16 384`, `RSS_peak=12 294.9 MB` (`<= 7 653 MB` post-trim), `AvailPhys_min=1 450 MB`, `stage_probe_f4837.json` (`depth writes=507 0.00%`, `gbuf0/1 writes=352 0.00%`, `scenecolor 2.40% nan=447`, `post0 0.00%`), `subtitle_check` (`present=true`, `frames_with_text=5`, `frames_overlapped=0`).
  - Corrida C `gate1_debug` (`.agent_bridge/fase14_v013/gate1_debug/`, `201.43 s`, `frame=7512`): `OK 0x00000000`, `graceful/Goodbye`, `d3d12_debug_errors=0`, `runtime_warnings=0`, `ReportLiveDeviceObjects` `0` objetos hijos fugados (`Live ID3D12Device Refcount=3`), `device_lost=0`, `invalid_desc=0`, `VRAM_app_max=378 MB` (`vram_total_peak=1 801.0 MB`), `PrivRAM_peak=7 608.2 MB`, `RSS_peak=4 402.5 MB`, Bink2 4K `450/450` en `15.95 s` a `61.98 FPS` (`max=62.4 FPS`, `sk=0/0`), audio intacto (`pk=0.295..0.299`, `sa err=0`, `xapu enq=150 deq=150`), `verify_frame_007380.png` limpio.

- FASES 15-16 (`v0.13-dx12`, `BLOQUEOS_SUPERADOS.md` #45, auditadas al 100% en evidencia primaria, 4/4 compuertas PASS):
  - `src/shader_dxil/` + `tools/dxil_microtest.cpp`: corregidos `S_LSHL{1..4}_ADD_U32`, `S_LSHL_B64`/`S_LSHR_B64`/`S_ASHR_I64`, `S_ADD_U32`/`S_ADDC_U32`/`S_SUB_U32`/`S_SUBB_U32`, `V_ADD_CO_U32`/`V_SUB_CO_U32`/`V_ADD_CO_CI_U32`, `VOP3 OMOD`, `V_READLANE_B32`/`V_WRITELANE_B32` (remapeo SGPR spill con `mem_data_span` + clamp no-spill `WaveReadLaneFirst`), `Mesh` `max_prims <= 128` y `SetMeshOutputCounts` condicionado, `buffer_load_format_x` 16-bit stride 2, `SQ_RSRC_IMG_1D` (`Texture1D` + `kKindMaskImg1dSrv`) e `is_giant_compute >= 384u * 1024u` HLSL (`cs_884b5f1452b1f80e` en `-O3` puro `33 636 B` con `0` `@dx.nothing.a`, mega-CS en `-Od`). Cache `ABI 0x4D33000Fu` (`3 371` `.dxil`, `0` obsoletos) y `cache/dx12_pipeline_library.bin` (`449 893 252 B` / `429.05 MB`, `3 203` PSOs, `0` fallos).
  - Build/ODR y `Dx12StageInspector`: `last_submitted_gpu_fence()`, `pending_or_next_gpu_fence()` e `is_cmd_list_recording()` fuera de linea en `dx12_cmdlist_draw.{h,cpp}`; fix permanente `#deps 324..403` en Ninja via `tools/cl_oemcp_launcher.cmd` + `CMakeLists.txt`; tolerancias UNORM 8-bit y `R10G10B10A2` (0 falso positivo `gbuf1`), `stage_tex_pool_` max 8, auto-probe en `StageViewMode::Normal` sin `MENDOZA_FORCE_3D_VIS=1` y liberacion inmediata post-probe.
  - Compute Culling bindless (Grupo C) y estabilizacion en `src/gpu_dx12/`: `rs_directly_indexed`, `bound_cbv_heap` en compute, `bindless_sgpr = s[7]` y `tgid_base = s[8]` validados en GPU (`f16_probe.txt`: `cs_884b5f1452b1f80e` escribe datos reales en `S23[0x93]` `0x1C634AC000`, `gpu_nz=465/447`); bloqueo de `drain_retired_deferred()` bajo `is_cmd_list_recording()`, orden `slot_sub_meta_` + `tid`, liberacion GPU previa a `Dx12PipelineManager::shutdown()`, caps `PrivRAM` (`14900/15150/15300/15450 MB`) + `EmptyWorkingSet` en `rss_after_trim_mb >= 15200 MB` y `cold_dxc_throttled` en heartbeat watchdog.
  - Binario unico limpio (`0` `[TEMP-DIAG-*]` en `src/` y `tools/`, `build-relwithdebinfo` `0` errores, `#deps 324..403`, `mendoza_dxil_microtest.exe` `22/22 PASS` + `4` fallbacks firmados): `mendoza_gtavi.dll` (`4 030 464 B`), paridad SHA-256 verificada (`raiz == build-relwithdebinfo\bin\`): `6A9E42D5591E5C30E462D334E93516D4869AAB6A43B2D720E893FD527EF7A4ED`.
  - Corrida A `gate2_clean` (`.agent_bridge/fase16_v013/gate2_clean/`, `225.36 s`, `frame=5152`, `w3d_f=91`, `0` extensiones): `OK 0x00000000`, `graceful/Goodbye`, `ERR=0`, `device_lost=0`, `InvDesc=0`, `up(ov=0 stalls=0 wraps=104)`, `VRAM_total_peak=5 276.0 MB <= 7 054`, `PrivRAM_peak=15 757.4 MB <= 16 384`, `RSS_peak=13 169.5 MB <= 16 384`, `Atomic write 429.1 MB ok=1 err=0`, subtitulos `7/7` nitidos (`0` solapados, `verify_frame_005148.png`).
  - Corrida B `gate2_stage_probe` (`.agent_bridge/fase16_v013/gate2_stage_probe/`, `221.99 s`, `frame=5668`, `w3d_f=61`, `0` extensiones, `Stage View: 0: NORMAL` sin `MENDOZA_FORCE_3D_VIS=1`): `OK 0x00000000`, `graceful/Goodbye`, `ERR=0`, `device_lost=0`, `InvDesc=0`, `VRAM_total_peak=5 457.0 MB <= 7 054`, `PrivRAM_peak=15 910.2 MB <= 16 384`, `RSS_peak=13 227.2 MB <= 16 384`, `stage_probe_f5624.json` (`depth=0.00%`, `gbuf0=0.00%`, `gbuf1=0.00%` con 0 falso positivo UNORM, `scenecolor=2.67% nan=0`, `post0=0.00%`), subtitulos `8/8` nitidos (`0` solapados, `verify_frame_005665.png`, nota puntual `up(ov=22 stalls=1)` en `frame=5595`).
  - Corrida C `gate1_debug` (`.agent_bridge/fase16_v013/gate1_debug/`, `198.25 s`, `frame=8100`): `OK 0x00000000`, `graceful/Goodbye`, `d3d12_debug_errors=0`, `runtime_warnings=0`, `ReportLiveDeviceObjects` `0` objetos hijos fugados (`Live ID3D12Device Refcount: 3`), `0` DRED, `device_lost=0`, `InvDesc=0`, `VRAM_total_peak=1 677.0 MB`, `PrivRAM_peak=7 551.2 MB`, `RSS_peak=4 381.3 MB`, Bink2 4K `450/450` en `15.0 s` a `62.1 FPS` (`avg_last5=62.0`, `sk=0/0`), audio intacto (`sa err=0`, `xapu 150/150`), `verify_frame_008100.png` limpio.

## Bloqueos Activos (Resumen)

- P0 Geometria 3D en `src/shader_dxil/` (FASE 17): tras confirmar Grupo C (`cs_884b5f1452b1f80e` en `-O3` + `rs_di=1` ya escribe datos no-cero en `S23[0x93]`, `gpu_nz=465/447`), la causa raiz de Grupos A y B (`ce8cc80d989fbf0c` `CP > 0 / PSI = 0` y `0e83a195550785e5` `MSI > 0 / MSP = 0`) quedo acotada en `f16_probe.txt` a la inicializacion de arrays `s[]`/`v[]` sin `[unroll]` (`%alloca` con `!tbaa !38`) dentro de `src/shader_dxil/`.

- P2 Upload Ring transitorio en Corrida B (`MENDOZA_STAGE_PROBE=1`): 1 rafaga `up(ov=22 stalls=1)` en `frame=5595` (`w3d_f=11`) al entrar a mundo 3D (`up(ov=0 stalls=0)` en Corrida A limpia).

- P4 Diferidos: brillo/tonemap PS, persistencia opt-in de `XGameSave`, erradicacion raiz UAF `+0x1A4` y modularizacion de archivos `>950` lineas.
