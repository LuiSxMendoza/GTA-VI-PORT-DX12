# Siguiente Paso — Autopsia Binaria RDNA2/DXIL de `MSP=0` (`ANTIGRAVITY`) y Diseno de FASE 11 (`v0.13-dx12`)

Estado actual verificado (`Ciclo 175`, turno en `ANTIGRAVITY`, `src/shader_dxil/` 100% congelado, `0` sondas `[TEMP-DIAG-*]` en `src/`, `#43` cerrado en `BLOQUEOS_SUPERADOS.md` y consolidado en checkpoint local FASES 8-10 sin `git push`): todas las compuertas limpias de la DLL `4EFF893A64F9D4488DEBDF2BDE3F189D25C0AF67AF5F4FA6D0F8AF9E30ABE95D` (`3 992 064 B`) estan en verde (`device_lost=0` en `5/5` corridas hasta `w3d_f=181`, `PrivRAM=15 891.0 MB` limpio / `16 017.3 MB` con `StageProbe <= 16 384 MB`, `RSS=15 850.3 MB <= 16 384 MB`, `VRAM=5 759-5 840 MB <= 7 054 MB`, Gate 1 `DEBUG=1` `0/0/0/0`, `microtest 13/13 PASS`).

## 1. Accion inmediata (`ANTIGRAVITY` — modo solo lectura)

- Ejecutar desensamblado RDNA2 (`llvm-objdump --mcpu=gfx1030`) y volcado DXIL (`dxc -dumpbin`) sobre `ms_6_6_0d14aa984faba179_4d33000c.dxil` y 1-2 Mesh Shaders hermanos de `w3d_f=17` (`f53e81fca79f6b15`, `07b40d365e403eaf` / `122dbce224e2dc8e`) para identificar la causa raiz binaria exacta de `MSP=0` pese a `MSI > 0` y `s17 route=tracked eq=true`.

- Entregar al usuario el resumen de 4 puntos con el hash del commit checkpoint, el diagnostico binario de `MSP=0` y la propuesta concreta para FASE 11 (evaluando incluir los 3 micro-ajustes higienicos diferidos), quedando en pausa antes de redactar `.agent_bridge/orden_antigravity.md` o ceder `.agent_bridge/turno.txt` a `OPENCODE`.

## 2. Mejoras menores diferidas candidatas a FASE 11

- `src/gpu_dx12/dx12_context.cpp:729-753`: mover `UnregisterMessageCallback` despues de `ReportLiveDeviceObjects` para que Gate 1 `DEBUG=1` emita verificacion directa de `0` live objects en `mendoza_runtime.log`.

- `src/gpu_dx12/dx12_slot70.cpp:498-506, 574`: alinear `latest_frame() + 3ULL` y el bucle `break` en `dx12_slot70_begin_frame()` con el criterio `frame + 1` sin HOL blocking de `dx12_resource_tracker.cpp`.

- `src/gpu_dx12/dx12_cmdlist_draw.cpp:2704-2719, 3529`: promover `if (uploaded) emitted_copy_on_hit = true;` antes de la re-busqueda en cache y no sobrescribir `e.last_upload_frame = UINT64_MAX` si `dx12_alias_buf_mark_dirty_range()` corrio durante el upload.

## 3. Invariantes obligatorios

- `src/shader_dxil/`, `shader_cache/` e `isa_cache/` permanecen 100% congelados (`MS=0x4D33000Cu`, `VS/PS/GS/CS=0x4D33000Bu`) hasta autorizacion explicita del usuario basada en evidencia binaria.

- Dynamic Descriptor Ring estrictamente en `[1..65 535]` con fence GPU, `local_tbl` anti-Write-Combined, sin omitir `Dispatch`/`Copy*`/barreras/`WriteBufferImmediate`/fences durante Bink2 fullscreen, `blk11a40_guard`, sin Page Heap global (`gflags`), sin `EmptyWorkingSet` global y politica fix-forward.

- Conservar `#40-#43` (`!slice.is_overflow`, `kDirtySubRangeMergeGap = 0ULL`, `kPrivRamUavBufHardMb = 16050ULL`, `upload_ring_epoch_`, `deferred_native_unique_`, `drain_retired_deferred()`, `current_frame >= last_ef`, trampa permanente `post_exec_hr`/`post_sig_hr`, `--graceful-sec 45`).

- Prohibido `git push` o escrituras Git no autorizadas explicitamente por el usuario.
