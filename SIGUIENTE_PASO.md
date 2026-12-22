# Siguiente Paso — Hoja de Ataque `v0.13-dx12` / FASE 4 (Hard-Stop)

Estado de partida verificado: **Fases 1–3 auditadas y guardadas en checkpoint local `97e5814`** (`BLOQUEOS_SUPERADOS.md #34–#36`). Orden activa: `.agent_bridge/orden_antigravity.md` (**FASE 4**, alcance cerrado, Hard-Stop).

> **Candados Fase 4:** (1) `GroupMemoryBarrierWithGroupSync()` y emulación `WaveReadFirstLane` Wave64 en `Mesh` siempre en flujo 100% uniforme; (2) `s19:s20` enlace/promoción GPU real sin copia CPU multi-MB por `DispatchMesh`; (3) ABI granular exclusivo MS `0x4D33000Cu` (preservar `VS/PS/GS/CS = 0x4D33000Bu`, `isa_cache/` y `~1 968` PSOs existentes).

---

## Bloques Fase 4
1. **Bloque 1 (P0):** ABI granular MS (`0x4D33000Cu`, `make_lib_key_w` por prefijo, `.stamp v=3`), 5 fixes de `PSI=0` (`lookup_vopc` `V_CMPX_*`, `S_*_SAVEEXEC`/`S_ANDN2_WREXEC`/`lower_sop2` `EXEC`, `s_barrier` lockstep uniforme + split CFG + `if(_exec)` en `LdsStore`/`LdsAtomic`/`BufferStore`/`BufferAtomic`, `WaveReadFirstLane` Wave64 con barrera uniforme + salida segura primitivas nulas, `resolve_op_roots` `s19:s20`), 3+ microtests, purga selectiva solo `ms_6_6_*_4d33000b.dxil` y `ms_dxil_audit.txt`.
2. **Bloque 2 (P0):** Revisar sanitizer indirecto de `DispatchMesh` (`dx12_cmdlist_draw.cpp:4045-4055`) y validar `device_lost = 0` (`0` `0x887A0006`/`0x887A0005`).
3. **Bloque 3 (P1):** Liberar `vs/ms/ps_dxil` y `raw_stage_code_` en `dx12_pipeline.cpp` (recarga on-demand vía `try_load_cached`) y añadir evicción LRU consciente de `PrivateUsage` (`> 14 500` / `> 15 000 MB`) en `dx12_memory.cpp`.
4. **Bloque 4 (Hard-Stop):** `build-relwithdebinfo` (`0` errores) + DLL desplegada, `mendoza_dxil_microtest.exe` (`100% PASS`), `-BakePso` selectivo MS + caliente (`< 1.0 s`, `0` FAIL), `world3d_run` (`non_clear_pct > 0%`, `RAM <= 16 384 MB`, `VRAM <= 7 054 MB`), `persistence_2boots` post-`_S<hash>` (`ModeA ~0 s`), Gate 1 `DEBUG=1` `0/0/0/0`, limpieza (`0` `[TEMP-DIAG-*]`, `0` `tmp_*`, `0` `cache/*.tmp*`), `#37` en `BLOQUEOS_SUPERADOS.md`, `.agent_bridge/resultado_opencode.md`, `turno.txt` → `ANTIGRAVITY` y `wait_turn.ps1 OPENCODE`.

---

## Invariantes Obligatorios (NO Romper)
1. Dynamic Descriptor Ring estrictamente en `[1..65 535]`.
2. `local_tbl` anti-Write-Combined al leer tablas del Upload Ring.
3. Bink2 fullscreen: no omitir `Dispatch`, `Copy*`, barreras ni `WriteBufferImmediate`/fences.
4. Sin Page Heap global (`gflags`), conservar `blk11a40_guard` y política fix-forward.
5. Prohibido `git add`/`commit`/`tag`/`push`.
