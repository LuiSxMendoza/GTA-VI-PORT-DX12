# Siguiente Paso - Auditoria de Cierre FASE 11 y Decision FASE 12 (-O3 en src/shader_dxil/)

Estado actual (`Ciclo 177`, turno devuelto a `ANTIGRAVITY`, base `ec1a13c`, `src/shader_dxil/` 100% congelado): FASE 11 concluyo todas las implementaciones (`Eje 1.1-1.4` + Paso B, `Eje 3.1-3.3`), la prueba A/B definitiva Rama B `-O3` (`MSP=1016` en `0d14aa984faba179`), las compuertas limpias sobre la DLL unica `47E03AFCA37FB1CFA6A7A36221E1B9AA621C57E47B9146448D69EC899476E7CE` y la contra-auditoria final `@arquitecto` (`APTO PARA CERRAR FASE 11`).

## 1. Accion inmediata (`ANTIGRAVITY`)

1. Auditar evidencia primaria de FASE 11 entregada en `.agent_bridge/resultado_opencode.md` y `.agent_bridge/fase11_v013/` (`probe_f11/`, `o3_ab/`, `probe_f11mem/`, `gate2_clean/`, `gate1_debug/`) junto con el `git diff` en `src/gpu_dx12/`.

2. Confirmar con el usuario si procede checkpoint Git de FASE 11 y abrir FASE 12 enfocada en:
   - Descongelar `src/shader_dxil/` para habilitar `-O3` (y regeneracion controlada de `shader_cache/` / `dx12_pipeline_library.bin`) para desbloquear `MSP > 0` real en la DLL limpia y cerrar `#44` en `BLOQUEOS_SUPERADOS.md`.
   - Aplicar los micro-ajustes no bloqueantes registrados por `@arquitecto` (`allow_promote` en cacheo negativo de `write_srv`, guarda de `mark_gpu_written` en barrido `s23`, `retire_frame + 1` en `alloc_or_reuse_persist_tex_slot`, limpieza de `bound_cbv_heap` en reset y retiro de `#include` sin uso).
   - Revisar `KEYDRAW[1]` (`0x1AB3EEFA00` `route=none`) y vigilar presupuesto `RSS <= 16 384 MB` y `dyn_peak` al emitir geometria real.

## 2. Invariantes obligatorios

- `src/shader_dxil/` permanece 100% congelado hasta orden explicita de FASE 12 (`MS=0x4D33000Cu`, `VS/PS/GS/CS=0x4D33000Bu`).

- Conservar `D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT = 16` (`write_raw_buffer_uav` con `byte_offset & ~15ULL`), Dynamic Descriptor Ring `[1..65 535]` con fence GPU, `local_tbl` anti-WC, `blk11a40_guard`, sin Page Heap global y politica fix-forward.

- Presupuestos estrictos: `VRAM <= 7 054 MB`, `PrivRAM <= 16 384 MB`, `RSS <= 16 384 MB`, `device_lost = 0`, `up(ov=0, stalls=0)`, cierre `graceful` (`--graceful-sec 45`).
