Compactaciones: 0/4 | Ciclo: 191 | Actualizado: 2026-12-30 11:45
Fase activa: FASE 17 DX12 (erradicacion %alloca s[]/v[] y desbloqueo PSI > 0)

# Sesion Actual - v0.13-dx12 / FASE 17 (Ciclo 191)

## 1. Fases y Etapas

- [x] Fases 1-14 consolidadas (`#01-#44`, checkpoint `f55e5e8`).

- [x] Fases 15-16 auditadas por `ANTIGRAVITY` y consolidadas (`#45` cerrado en `BLOQUEOS_SUPERADOS.md`, 4/4 compuertas en verde, commit checkpoint y `git push` a `origin/main` en curso).

- [ ] FASE 17 en curso (`OPENCODE`): Eje 1 (eliminar `%alloca` de `s[]`/`v[]` en `hlsl_emitter_mesh.cpp` y `hlsl_emitter.cpp` + bump ABI + microtest anti-`%alloca` + cache/libreria limpia), Eje 2 (sonda GPU `[TEMP-DIAG-F17]` en `w3d_f=17` sobre `ce8c`, `0e83`, `122d`, `cs_884b` + revision de `skip(rt/uav/buf/tex)`), Eje 3 (fix `up(ov=22 stalls=1)` + doble log `[Dx12Descriptors] Shutdown` + 4 compuertas limpias + purga `fase15_v013`).

## 2. Diagnostico Vivo

- Confirmado y cerrado en `#45` (`ABI 0x4D33000Fu`, DLL `6A9E42D5591E5C30E462D334E93516D4869AAB6A43B2D720E893FD527EF7A4ED`):
  - 7 fixes del lifter RDNA2->DXIL + remapeo virtual SGPR spill (`V_WRITELANE_B32`/`V_READLANE_B32`, `0` `nvlddmkm`) + `Img1dSrv` + `mendoza_dxil_microtest` `22/22 PASS`.
  - Ninja `#deps 324..403 (VALID)` via `tools/cl_oemcp_launcher.cmd` y `last_submitted_gpu_fence`/`pending_or_next_gpu_fence`/`is_cmd_list_recording` fuera de linea; `deferred_native` drenando en `5..11 137`.
  - `Dx12StageInspector`: tolerancia UNORM 8-bit y `R10G10B10A2` (0 falso positivo en `gbuf1`), `stage_tex_pool_` max 8, auto-probe en `StageViewMode::Normal` sin `MENDOZA_FORCE_3D_VIS=1` y liberacion inmediata post-probe.
  - Compute Culling (`cs_884b5f1452b1f80e` en `-O3` puro `33 636 B`, `0` `@dx.nothing.a`, mas `rs_directly_indexed` y `bindless_sgpr = s[7]` / `tgid_base = s[8]`): escribe datos reales no-cero en `S23[0x93]` (`0x1C634AC000`, `gpu_nz=465/447`).
  - Estabilidad 4/4 en presupuestos: `VRAM <= 5 457 MB`, `PrivRAM <= 15 910 MB`, `RSS <= 13 227 MB`, `device_lost = 0`, `InvDesc = 0`, `0` extensiones de watchdog, Gate 1 `DEBUG=1` `0/0/0/0` con `0` fugas hijas.

- Activo para FASE 17:
  - En `hlsl_emitter_mesh.cpp:95-96` y `hlsl_emitter.cpp:1317-1318`, los bucles `for` dinamicos de inicializacion de `s[]`/`v[]` sin `[unroll]` impiden `SROA`/`Mem2Reg` y generan `%alloca [136 x i32]`/`[111 x i32]` con `bitcast i32* to float*` en `ce8c`, `0e83` y `122d`; en `f16_probe.txt`, `ce8c` emitio `V[i]=(0x80+i,0,0,0)` y `P[i]=(0,i,0)` (`CP=192 -> PSI=0`) y `0e83` dio `MSP=0`.
  - Vigilar tras quitar `%alloca`: (a) si `ce8c`/`0e83` aun toman una rama que salta el calculo de vertices (`v[0]=0` mientras `v[1]/v[3]` conservaron entrada), (b) si `skip(rt/uav/buf/tex)` bajo caps `14900..15450` omite RTs/texturas reales 3D, (c) rafaga puntual `up(ov=22 stalls=1)` en `frame=5595` de Corrida B, y (d) doble log cosmetico `[Dx12Descriptors] Shutdown` (`d3d12_device_dx12.cpp:67`).

- Descartes confirmados (no reabrir):
  - Falso positivo `gbuf1 = 100.00%` (cuantizacion 8-bit UNORM), `s_barrier`/LDS en `cs_884b` (0 en DXIL), `0x887A0005` por TDR de CS `-O3` (DRED vacio), `StencilEnable=1`, `DepthFunc=GREATER_EQ`, sanitizer indirecto (`PRE==POST`), `ClearDSV`/`ClearRTV` tardio y `s17+0x120+0x160` (`eq_cpu=1`).

## 3. Cambios en el Arbol y Sondas

- Base Git: consolidando `#45` sobre `f55e5e8` con commit y `git push` autorizados hacia `origin/main`.

- Sondas `[TEMP-DIAG-*]`: 0 coincidencias en `src/` y `tools/`.

- ABI activo en disco antes de FASE 17: `0x4D33000Fu` (`3 371` `.dxil`, `cache/dx12_pipeline_library.bin` `429.05 MB`).

- DLL limpia de cierre `#45`: `6A9E42D5591E5C30E462D334E93516D4869AAB6A43B2D720E893FD527EF7A4ED` (`4 030 464 B`).

## 4. Siguiente Accion Inmediata

1. `ANTIGRAVITY`: finalizar commit + `git push` de `#45`, redactar `.agent_bridge/orden_antigravity.md` de FASE 17, ceder `.agent_bridge/turno.txt` a `OPENCODE` y entrar en espera reactiva con `.agent_bridge/wait_turn.ps1 -Target ANTIGRAVITY`.

2. `OPENCODE`: ejecutar FASE 17 (Ejes 1, 2 y 3) y devolver turno a `ANTIGRAVITY`.

## 5. Bitacora Condensada

1. 28/12 - Checkpoint `f55e5e8` (`#44`, FASES 12-14): MS `-O3` `0x4D33000Du`, `device_lost=0`, `up(ov=0 stalls=0)`, recorte RSS y stride tipado S23.

2. 29/12 - FASE 15: 7 fixes del lifter + remapeo SGPR spill + `Img1dSrv` (`ABI 0x4D33000Fu`, `22/22 PASS`); auditoria detecto bug ODR Ninja (`#deps 0`) y falso positivo UNORM en `gbuf1`.

3. 30/12 - FASE 16: fix ODR/Ninja (`#deps 324..403`), `StageInspector` UNORM/pool/`Normal`, `cs_884b` `-O3` + `rs_directly_indexed` escribiendo `S23[0x93]` (`gpu_nz=465/447`), estabilizacion `PrivRAM`/`RSS`/`watchdog` y 4/4 compuertas PASS.

4. 30/12 - Auditoria adversarial de FASE 16 aprobada al 100%, cierre de `#45`, commit + `git push` autorizado y lanzamiento de FASE 17 (`%alloca` en `src/shader_dxil/`).
