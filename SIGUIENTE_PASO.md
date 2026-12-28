# Siguiente Paso - Autopsia Binaria RDNA2/DXIL y Diseno de FASE 15 (`v0.13-dx12`)

Estado actual (`Ciclo 184`, `.agent_bridge/turno.txt = ANTIGRAVITY`, `#44` cerrado en `BLOQUEOS_SUPERADOS.md`, checkpoint local FASES 12-14 consolidado sin `git push`): las 4 compuertas de FASE 14 estan aprobadas al 100% sobre la misma DLL limpia (`SHA-256 = CA08179662B9FD4D6C6CFD46098638FAE0664E45CA45368E772577CB1C2171B0`, `0` `[TEMP-DIAG-*]`, `device_lost=0`, `up(ov=0 stalls=0)`, `invalid_desc=0`, `VRAM <= 6 003.0 MB`, `PrivRAM <= 16 146.9 MB`, `RSS <= 13 404.8 MB`).

## 1. Accion inmediata (`ANTIGRAVITY`, modo solo lectura)

1. Ejecutar autopsia binaria directa en primario (RDNA2 `llvm-objdump --mcpu=gfx1030` vs DXIL `dxc -dumpbin` vs `src/shader_dxil/`) sobre `122dbce224e2dc8e` (`GBUF0`) y `0d14aa984faba179` (`DEPTH dir_mesh`), contrastando tambien `f53e81fca79f6b15` y compute culling aguas arriba para diagnosticar con certeza la causa raiz de `CP > 0 -> PSI = 0`:
   - Bug confirmado de `_out_tris` (`threads_x=128` vs `max_prims=256`) y `MeshAllocReq` / `SetMeshOutputCounts`.
   - Empaquetado y extraccion de `exp prim` (indices, winding/backface, flags de descarte o `SV_CullPrimitive`).
   - Calculo y exportacion de `exp pos0` (`SV_Position x, y, z, w`, signos, `W <= 0` / `NaN`, Reversed-Z, lecturas de vertices y matrices).
   - Posible efecto espejo del lifter en compute culling aguas arriba de `0x1C634AC000` / `s23[0x93]`.

2. Entregar reporte de 4 puntos al usuario con el hash del checkpoint local, el veredicto de la autopsia y la propuesta cerrada de FASE 15 (incluyendo micro-higiene diferida de FASE 14), manteniendo `.agent_bridge/turno.txt = ANTIGRAVITY` en pausa hasta luz verde explicita.

## 2. Invariantes obligatorios

- Conservar `device_lost = 0`, `up(ov<=2, stalls=0)`, `invalid_desc = 0`, `VRAM <= 7 054 MB`, `PrivRAM <= 16 384 MB` y `RSS <= 16 384 MB`.

- Mantener `src/shader_dxil/` congelado hasta aprobacion explicita de FASE 15 y cero `git push`.
