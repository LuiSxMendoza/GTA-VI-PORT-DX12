# Siguiente Paso Recomendado — Hoja de Ataque `v0.11-dx12`

Base de partida verificada: **`stable v0.10-dx12`** (`kLifterAbiHash = 0x4D330007u`, `0` errores `RelWithDebInfo`, `mendoza_dxil_microtest 4/4 PASS`, `0` errores `DEBUG=1`, Bink2 4K `15.00 s`, mundo 3D activo en `f=6 840` con créditos reales y minimapa `(N)`).

---

## Prioridades Ordenadas para `v0.11-dx12`

### P1 — Cazar el fondo verde `RGB(0, 231, 0)`, el triángulo negro diagonal fullscreen de R13 y el costo `wait`/`ops` en 3D
- **Síntoma exacto verificado:**
  - En R12 (`r12_world3d.png`, `90.8%` fallback, `16.4 FPS`), los créditos iniciales y el minimapa `(N)` se muestran nítidos sobre un fondo verde sólido `RGB(0, 231, 0)`.
  - En R13 (`r13_world3d.png`, `43.9%` shaders reales, `4.4 FPS`), el texto de los créditos continúa recto/horizontal, pero un **triángulo negro gigante diagonal fullscreen** corta la mitad superior izquierda de la pantalla y aparecen **dos capas de texto encimadas** sobre el fondo `RGB(0, 231, 0)`.
  - Al subir shaders reales a `43.9%`, `exec_batch` 3D sube a `286–350 ms` (`wait ≈ 100 ms` GPU + `ops ≈ 160 ms` CPU).
- **Archivos implicados:** `src/gpu_dx12/dx12_cmdlist_draw.cpp`, `src/gpu_dx12/dx12_guest_blit.cpp`, `src/gpu_dx12/dx12_pipeline.cpp`, `src/shader_dxil/hlsl_emitter.cpp`.
- **Acción recomendada:**
  1. Inspeccionar con `Dx12FrameDump` los pases del frame 3D real (R13) para identificar: (a) qué pase escribe o deja sin componer el fondo `RGB(0, 231, 0)` (p. ej. conversión YUV→RGB con plano UV en `0`, clear o RT destino equivocado), y (b) qué draw/PSO genera el triángulo negro diagonal fullscreen (`RECTLIST`, `CullMode`, o constantes de usuario del VS).
  2. Tras corregir los pases fullscreen/geometría degenerada, re-medir `wait` (GPU) y desglosar `ops` (`resolve_graphics_pso` vs grabación) para recuperar `>= 15–30 FPS` con shaders reales.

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
