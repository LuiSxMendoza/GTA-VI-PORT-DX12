# Siguiente Paso Recomendado — Hoja de Ataque `v0.11-dx12`

Base de partida verificada: **`pre-v0.11-dx12`** (`kLifterAbiHash = 0x4D330008u`, `0` errores `RelWithDebInfo`, `mendoza_dxil_microtest 4/4 PASS`, Gate 1 `DEBUG=1` `61.9 FPS` con `0` errores D3D12, Bink2 4K `15.00 s`, corte diagonal `BL→TR` eliminado, `mesh = 122` con `mesh_stub = 0`, `rtv_cap = 0` / `dsv_cap = 0` / `ops_trunc = 0`, `CopyResource` GPU→GPU activo y subtítulos limpios).
Estado Ronda 2c (`v0.11-dx12`, cierre de Fase 2): tras la auditoría forense de Ronda 2b (`render_pass_graph_f4797.json` + desensamblado DXIL de `PS_6553`), se descartaron las falsas pistas de `ExecuteIndirect` (ya resuelve `resolve_mesh_pso`/`resolve_graphics_pso`) y blend de `#6553` (upscaler 5-tap + blue-noise dither opaco); el objetivo inmediato es desatascar `comp = 1 265` por prioridad del frame activo, capturar `[RenderPassGraph]` en frame 3D caliente (`f >= 5100`) para erradicar el verde de `Post0` (`#3343`), destapar G-Buffer/`SceneColor` (`nz% > 0%`) y blindar FMVs `2560×1440` (`hdr_flags bit 0 == 0`) contra el veto 3D.

---

## Prioridades Ordenadas para `v0.11-dx12`

### P1 — Cazar el fondo verde `RGB(0, 231, 0)`, el triángulo negro diagonal fullscreen de R13 y el costo `wait`/`ops` en 3D
- **Síntoma exacto verificado:**
  - En R12 (`r12_world3d.png`, `90.8%` fallback, `16.4 FPS`), los créditos iniciales y el minimapa `(N)` se muestran nítidos sobre un fondo verde sólido `RGB(0, 231, 0)`.
  - En R13 (`r13_world3d.png`, `43.9%` shaders reales, `4.4 FPS`), el texto de los créditos continúa recto/horizontal, pero un **triángulo negro gigante diagonal fullscreen** corta la mitad superior izquierda de la pantalla y aparecen **dos capas de texto encimadas** sobre el fondo `RGB(0, 231, 0)`.
  - Al subir shaders reales a `43.9%`, `exec_batch` 3D sube a `286–350 ms` (`wait ≈ 100 ms` GPU + `ops ≈ 160 ms` CPU).
- **Causas raíz corregidas (tras auditoría Ronda 2b → ataque Ronda 2c):**
  - **Cola fría DXC (`comp = 1 265`):** `dx12_cmdlist_draw.cpp:2985-2987` ya resuelve `resolve_mesh_pso`/`resolve_graphics_pso` en `ExecuteIndirect`, pero tras el bump ABI `0x4D330008` la cola fría compila sin prioridad por frecuencia activa del frame (`f=4797` disparó con `mesh = 7`, y en `f=5400` quedan `comp = 1 265` PSOs en cola), dejando G-Buffer `0x1f52d30000` y `SceneColor` `0x1c5a2a0000` en `nz% = 0%`.
  - **Verde `(0,207,0)`/`(0,80,0)` en `Post0` (`0x1f56bf0000`):** `#3352` (`PS_6553`) es un upscaler 5-tap + blue-noise dither opaco validado en DXIL (`blend=False` es correcto); el verde entra desde `Post0` al compilar `#3343` (`pso=0x4d1059d845da1042`) a partir de `f >= 4899`.
  - **Falso veto Bink2 `2560×1440`:** clips Art Deco fullscreen (`hdr_flags bit 0 == 0`, `>= 2560×1440`) fueron marcados puntualmente como `In-World TV suppressed` por actividad 3D.
- **Archivos implicados:** `src/gpu_dx12/dx12_pipeline.cpp`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `src/gpu_dx12/dx12_render_pass_graph.{h,cpp}`, `src/gpu_dx12/dx12_bink_overlay.cpp`.
- **Acción recomendada (Ronda 2c — Cierre de Fase 2 `v0.11-dx12`):**
  1. Mantener `kLifterAbiHash = 0x4D330008u` intacto (reutilizar los `914` DXIL ya cacheados), auditar la causa de `comp = 1 265` y priorizar la cola por frecuencia de uso en el frame activo (máxima prioridad a G-Buffer, `SceneColor` y `Post0` `#3343`) para llevar G-Buffer y `SceneColor` a `real > 50%` y `nz% > 0%`.
  2. Añadir disparo `MENDOZA_RENDERPASS_GRAPH_MIN_REAL_MESH` / `offset_3d >= 150` (`f >= 5100`) para capturar RPG caliente, aislar y corregir la causa exacta del verde en `Post0` (`#3343`) sin añadir blend a `#6553`.
  3. Blindar FMVs fullscreen `(hdr_flags & 1) == 0 && y_w >= 2560 && y_h >= 1440` en `dx12_bink_overlay.cpp` contra el veto 3D.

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
5. **ABI del lifter:** mantener `kLifterAbiHash = 0x4D330007u` salvo cambio intencional en `src/shader_dxil/` (con `mendoza_dxil_microtest` `4/4 PASS` + regeneración limpia de caché).
