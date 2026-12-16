# Siguiente Paso Recomendado — Hoja de Ataque `v0.11-dx12`

Base de partida verificada: **Checkpoint Ronda 2d (`main`, `2026-12-16`)** (`kLifterAbiHash = 0x4D330008u`, `0` errores `RelWithDebInfo`, `mendoza_dxil_microtest 4/4 PASS`, Gate 1 `DEBUG=1` `61.9 FPS` con **`0` errores y `0` warnings D3D12**, Bink2 4K `15.0 s`, corte diagonal `BL→TR` y verde `(0,207,0)` erradicados, **`DISPATCH` real `87.50%`**, `cs = 428`, **`0` `cs_hash=0`**, `mesh = 217`, `1 034` DXIL en disco, y **4-Stage Pipeline Inspector `F3`/`F4`** operativo).
Estado post-Ronda 2d (`v0.11-dx12`): la sonda de 4 etapas (`stage_probe_f4840.json` + `stage_quad_2x2.png`) confirmó que `Depth`, `GBuf0`, `GBuf1`, `SceneColor` y `Post0` aún salen en `non_clear_pct = 0.00%` (`0` NaN/Inf). El ataque de **Ronda 2e** sigue un embudo estricto de 3 frentes: (Frente 0) estado fijo común sin tocar el lifter primero, (Frente 1) camino directo Mesh `0xfdc8cfd0a1e42db2` ×46 (`USER_SGPR` vs `s[12..14]`), y (Frente 2) `ExecuteIndirect` con `arg_dwords = [0,0,0,0]`.

---

## Prioridades Ordenadas para `v0.11-dx12`

### P1 — Romper `non_clear_pct = 0.00%` en `Depth` (`0x1eb1bd0000`) y `GBuf0` (`0x1f52d30000`) (Encender primeros píxeles 3D)
- **Síntoma exacto verificado (`stage_probe_f4840.json` + `render_pass_graph_f4840.json`):**
  - Las 5 etapas (`Depth`, `GBuf0`, `GBuf1`, `SceneColor`, `Post0`) reportan `non_clear_pct = 0.00%`, `min = 0, max = 0, nan = 0, inf = 0`.
  - Esto ocurre tanto en **`88` `DISPATCH_MESH` directos reales** en `GBuf0` + **`8` `DRAW`/`DRAW_INDEXED` directos reales** en `SceneColor` (`6 468` vértices), como en **`125/128` `ExecuteIndirect`** donde `arg_dwords` llega con `ThreadGroupCountX = 0` (`[0,0,0,0]` en 113 GPU + `[0,1,1,0]` en 12 CPU).
- **Archivos implicados:** `src/gpu_dx12/dx12_cmdlist_draw.cpp`, `src/gpu_dx12/dx12_pipeline.cpp`, `src/gpu_dx12/dx12_cmdlist_x.cpp`, `src/shader_dxil/hlsl_emitter_mesh.cpp` *(solo si Frente 1 prueba bug real)*.
- **Acción recomendada (Ronda 2e — Embudo Estricto de 3 Frentes):**
  1. **Frente 0 (estado fijo común, SIN tocar el lifter primero):** auditar trampa Reverse-Z (`clear_depth` vs `DepthEnable`/`DepthFunc`), `RSSetViewports`/`RSSetScissorRects`/`CullMode`, y root args (`g_user_sgpr`, tablas de descriptores, CBVs de cámara) en los `88` `DISPATCH_MESH` directos y `8` `DRAW_INDEXED` directos.
  2. **Frente 1 (camino directo Mesh `0xfdc8cfd0a1e42db2` ×46):** auditar ISA RDNA2 + HLSL de `ms=0x65ff463c6efc94c7` y `0x4df02dee78b3a004` (`USER_SGPR` vs `s[12..14] = sv_gid.xyz`, `SetMeshOutputCounts`, `SV_Position`). Solo subir `kLifterAbiHash` (`0x4D330008 → 0x4D330009`) con `mendoza_dxil_microtest` `4/4 PASS` si el ISA demuestra bug real.
  3. **Frente 2 (`ExecuteIndirect` `arg_dwords = [0,0,0,0]`):** inspeccionar layout real `CommandSignature` D3D12.X (`ByteStride`, `pArgumentDescs`, offset de `DISPATCH_MESH`/`DRAW_INDEXED` vs root constants inline) y trazar Compute productores que escriben `arg_va`.

### P2 — Localizar `DB_DEPTH_CONTROL` en blobs RDNA2 `0x4005D800` para habilitar Depth/Stencil 3D real
- **Síntoma exacto:** la ruta estándar `D3D12_GRAPHICS_PIPELINE_STATE_DESC` activa profundidad correctamente (`3` PSOs `dsv_fmt=20`), pero en blobs Scarlett `0x4005D800` el barrido de `1 057` filas de R13 no encontró un dword inequívoco, por lo que `has_ds_desc` permanece `false`.
- **Archivos implicados:** `src/gpu_dx12/dx12_pipeline.cpp`, `src/gpu_dx12/dx12_pipeline_cache.cpp`.
- **Acción recomendada:** correlacionar blobs de pases conocidos (Z-prepass / shadow map / UI sin depth) por par `(pso_key, dsv_format, num_rtvs)` y formato de cabecera PM4/context-reg de RDNA2 para decodificar `DB_DEPTH_CONTROL` (`Z_ENABLE`, `Z_WRITE_ENABLE`, `ZFUNC`, `STENCIL_ENABLE`) sin heurísticas ciegas.

### P3 — Persistencia opcional de `XGameSave` (`save_data`) en disco
- **Síntoma exacto:** `XGameSave` guarda `SettingsProfileSettings` con `S_OK` en RAM, pero cada corrida nueva repite Onboarding (calibración, `COPYRIGHT`, `TÉRMINOS DEL SERVICIO`) antes de llegar al mundo 3D.
- **Archivos implicados:** `src/os_vfs/xgameruntime_shim.cpp`, `tools/run_test.py`.
- **Acción recomendada:** agregar persistencia opcional en disco (controlada por variable de entorno / flag, desactivada por defecto en pruebas limpias de Gate 1) para acortar el tiempo hasta el mundo 3D en iteraciones de desarrollo.

### P4 — Pulido UI, erradicación raíz del UAF `+0x1A4`, compilación en 3 fases y modularidad
- **Pulido UI (`r11_ui_blend.png`):** corregir el ruido de muestreo en texto pequeño, los 2 cuadros negros en las flechas y las rayas diagonales RGB del fondo en `COPYRIGHT` (verificar detiling/`RowPitch` y estado de Viewport/Scissor).
- **UAF `+0x1A4` (bloque `0x11A27`):** actualmente mitigado silenciosamente con `src/diagnostics/blk11a40_guard.{h,cpp}` (`0` crashes R8–R13); investigar causa raíz cuando el frente 3D esté estable.
- **Compilación de shaders en 3 fases:** diseñar e integrar compilación escalonada/precalentamiento persistente para drenar los `1 044+` PSOs de mundo abierto sin pausas.
- **Modularidad:** dividir los módulos `>950` líneas (`dx12_cmdlist_draw.cpp`, `dx12_pipeline.cpp`, `hlsl_emitter.cpp`, `rdna2_ir.cpp`, y revisar `dx12_slot70.cpp`, `dx12_dxgi_x.cpp`, `dx12_bink_overlay.cpp`).

---

## Invariantes Obligatorios (NO Romper)
1. **Dynamic Descriptor Ring en `[1..65 535]`:** obligatorio por `S_AND_B32 s9, s9, 0xC000FFFF`.
2. **`local_tbl` anti-Write-Combined:** nunca leer directamente tablas en memoria WC.
3. **Bink2 sin omitir GPU compute/sync:** nunca omitir `Dispatch`, `Copy*`, barreras ni `WriteBufferImmediate`/fences durante la cinemática.
4. **Sin Page Heap global:** nunca activar `gflags` Page Heap global sobre `game_scarlett_master.exe`.
5. **ABI del lifter:** mantener `kLifterAbiHash = 0x4D330008u` salvo cambio intencional en `src/shader_dxil/` (con `mendoza_dxil_microtest` `4/4 PASS` + regeneración limpia de caché).
