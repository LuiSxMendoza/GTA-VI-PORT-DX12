Compactaciones: 0/4 | Ciclo: 175 | Actualizado: 2026-12-25 14:35
Fase activa: Checkpoint FASES 8-10 y autopsia MSP=0

# Sesion Actual — `v0.13-dx12` / Cierre `#43` y Autopsia Binaria `MSP=0` (`Ciclo 175`)

## 1. Fases y Etapas

- [x] Fases 1-3 (`97e5814`, `#34-#36`), Fase 4 / FASE 4b-1 (`fed9c5c`, `#37-#38`), FASE 4b-2 (`2149698`, `#39`), FASE 5 Rama B (`#40`), Micro-FASE 6 (`#41`) y FASE 7 -> FASE 7d (`#42`, `27fe273`).

- [x] FASES 8-10 (`v0.13-dx12`, `#43` cerrado en `BLOQUEOS_SUPERADOS.md`, auditadas en evidencia primaria y consolidadas en checkpoint local sin `git push`, `src/shader_dxil/` 100% congelado):
  - [x] DLL limpia unica `4EFF893A64F9D4488DEBDF2BDE3F189D25C0AF67AF5F4FA6D0F8AF9E30ABE95D` (`3 992 064 B`, paridad `build == root == True`, `0` `[TEMP-DIAG-*]`), `mendoza_dxil_microtest` `13/13 PASS`.
  - [x] Gate 2 limpio (`w3d_f=151`, `PrivRAM=15 891.0 MB`, `RSS=15 850.3 MB`, `VRAM=5 759.0 MB`, `device_lost=0`, `up ov=0 stalls=0`, `alias_fail=0`, `subtitle_check present=true overlapped=0`) + Gate 2 StageProbe (`w3d_f=181`, `PrivRAM=16 017.3 MB`, `RSS=14 781.7 MB`, `VRAM=5 840.0 MB`, `device_lost=0`, `stage_probe_f4957.json` `scenecolor=2.36% nan=0 inf=0`).
  - [x] Gate 1 `DEBUG=1` real (`DebugLayer=ON`, `0/0/0/0`, `device_lost=0`, Bink2 4K `14.99 s` @ `61.9 FPS`, audio intacto, `uma.ms=553.7 ms`).

- [ ] Autopsia binaria RDNA2/DXIL de solo lectura (`ANTIGRAVITY`) sobre `ms_6_6_0d14aa984faba179_4d33000c.dxil` y Mesh Shaders hermanos de `w3d_f=17` para determinar la causa raiz exacta de `MSP=0` y proponer FASE 11 al usuario.

## 2. Diagnostico Vivo

- Cerrado en `#43` (FASES 8-10): rendimiento UMA, Bugs A/B/C de `dx12_slot70.cpp`, `Dx12AliasBuf` fuera de lock, Dynamic Descriptor Ring `[1..65 535]` con fence GPU, `recycle_completed_locked()` -> `upload_ring_epoch_`, drenaje `frame + 1` sin HOL blocking, fix cooldown `current_frame >= last_ef`, presupuesto host `<= 16 384 MB` y `device_lost=0` en `5/5` corridas hasta `w3d_f=181`.

- Bloqueo P0 bajo autopsia binaria en curso: `MSP=0` en `451/451` mesh draws de `w3d_f=17` (`MSI=313 600`) pese a `s17 route=tracked eq=true` en `ms=0x0D14AA984FABA179`.

- Vigilancia activa y diferidos menores:
  - `0x887A0005` no se reprodujo en las 5 corridas de FASE 10 (hasta `w3d_f=181`); queda vigilado con la trampa permanente `post_exec_hr`/`post_sig_hr` + `NonLocalVRAM`/`AvailPF` en `dx12_cmdlist_draw.cpp:3805-3855`.
  - Margen `PrivRAM` ajustado bajo `StageInspector` (`16 017.3 / 16 384 MB`, `guest_phys 7 119 + unified 5 123 = 12 242 MB`).
  - 3 ajustes higienicos menores diferidos: `dx12_context.cpp:729-753` (`UnregisterMessageCallback`), `dx12_slot70.cpp:498-506, 574` (`frame + 1` sin HOL) y `dx12_cmdlist_draw.cpp:2704-2719, 3529` (`emitted_copy_on_hit` / `last_upload_frame`).

- Descartes confirmados (no reabrir):
  - Misterio `DEPTH dir_draw` vs `depth=0%` (`DepthWriteMask=0` en `op=37, 229..237`; fullscreen `op=0 batch=18` posterior a `cap_op=231`).
  - `77` warnings en `gate2_debug_diag` (`61x id=820` + `16x id=821` clear value mismatch, `0` `[D3D12-DEBUG][ERROR]`).
  - `deferred_native (~2.2-2.6 GB)` en `Pressure`: `AddRef()` temporales de `g_raw_desc_frame_cache` sobre recursos vivos (`dx12_slot70.cpp:54-65`), no fugas.

## 3. Cambios en el Arbol y Sondas

- Consolidando FASES 8-10 + cierre `#43` en checkpoint local unico (cero `git push`, `0` cambios en `src/shader_dxil/`).
- DLL limpia verificada: `4EFF893A64F9D4488DEBDF2BDE3F189D25C0AF67AF5F4FA6D0F8AF9E30ABE95D` (`3 992 064 B`).
- `BLOQUEOS_SUPERADOS.md`: actualizado append-only hasta `#43`.
- Sondas `[TEMP-DIAG-*]` en `src/`: `0`.
- Turno activo: `ANTIGRAVITY` (no ceder hasta aprobacion de FASE 11).

## 4. Siguiente Accion Inmediata

1. Crear commit checkpoint local unico de FASES 8-10 (verificando `.gitignore` y `git status` limpio, prohibido `git push`).

2. Ejecutar autopsia binaria directa (`llvm-objdump --mcpu=gfx1030` + `dxc -dumpbin`) sobre `ms_6_6_0d14aa984faba179_4d33000c.dxil` y Mesh Shaders hermanos de `w3d_f=17`, entregar resumen de 4 puntos y pausar esperando luz verde del usuario.

## 5. Bitacora Condensada

1. 24/12 19:45 — Cierre `#42` y checkpoint local `27fe273` (sin `git push`).

2. 25/12 05:56 — FASE 9 `Corrida A` (`w3d_f=17`): `DEPTH_DRAW` resuelto y `MSP=0` confirmado en `451/451` mesh draws con `s17 eq=true`.

3. 25/12 09:36 — FASE 10 DLL limpia unica `4EFF893A...E95D` (`3 992 064 B`, `microtest 13/13 PASS`, `0` `[TEMP-DIAG-*]`).

4. 25/12 09:52 — FASE 10 compuertas completas en verde: `gate2_clean` (`w3d_f=151`, `PrivRAM=15 891 MB`, `device_lost=0`), `gate2_stage_probe` (`w3d_f=181`, `PrivRAM=16 017 MB`, `device_lost=0`), `gate1_debug` (`0/0/0/0`, Bink2 `14.99 s`).

5. 25/12 14:35 — Auditoria adversarial aprobada; cierre `#43` redactado y listo para commit checkpoint local y autopsia binaria de `MSP=0`.
