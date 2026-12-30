# BLOQUEOS_SUPERADOS — historial acumulativo (append-only)

## Indice

- [#01] Base DX12 Nativo (Agility SDK 618), ABI D3D12.X, Detile GPU SW_4KB_S y Bink2 4K + Audio Inicial
- [#02] Traductor Binario RDNA2 -> IR SSA -> HLSL SM 6.6 -> DXIL y Mesh Shaders (ms_6_6)
- [#03] Desbloqueo de Primera UI Nativa en ppResources[0] (SELECTOR DE PERFIL (Y) y COPYRIGHT)
- [#04] Presión de Memoria en DeviceSlot70 (-4.06 GB VRAM y -4.18 GB RAM)
- [#05] Cuello de resolve_op_roots (6.26x) y Corrupción de Índices Bindless (Dynamic Descriptor Ring)
- [#06] Ceguera ante [VEH-Breakpoint] y Verificación de XGameSave
- [#07] Onboarding Inestable por Conteo de Frames y Latencia de XInput (75.5 s -> 18.73 s)
- [#08] Bink2 4K en Tiempo Real Exacto (75.5 s -> 15.00 s, 450/450 @ 54.5-62.0 FPS)
- [#09] [VEH-Breakpoint] ntdll.dll+0x7F3A (UAF +0x1A4 en bloque 0x11A27) — Mitigación Silenciosa
- [#10] DXGI_ERROR_INVALID_CALL (0x887A0001) y device_lost en Transición a Carga/3D
- [#11] Crash 0xC0000005 en t = 200.3 s (MendozaFenceX con vtbl[31:0] == 0)
- [#12] Cajas Negras Opacas Detrás de Textos UI (Alpha Blending Nativo RDNA2)
- [#13] Aceleración 3D (-39x), 6 Workers SJF y Estabilidad hasta Gameplay de Lucía
- [#14] Secuestro del Swapchain por TVs Bink2 In-World y Falso Veto a FMVs Art Deco 2560x1440
- [#15] Ghosting/Apilamiento de Subtítulos y 17 935 Clears Perdidos (rtv_cap=0, dsv_cap=0, ops_trunc=0)
- [#16] Sonda [RenderPassGraph] (ops=0, Ruta Relativa, Re-Armado, inf y Metadatos)
- [#17] Copias GPU->GPU Omitidas (CopyResource / CopyTextureRegion) en G-Buffers y Depth
- [#18] Corte Diagonal BL->TR en ppResources[0] (#6553, 43.93% -> 88.89% Rectángulo Completo 3840x1920)
- [#19] Clasificación Errónea de Mesh PSOs (0xcaa850ab099f7f80) e Inanición SJF (mesh: 12 -> 192)
- [#20] Bugs Reales del Lifter RDNA2->DXIL (SDWA, S_BFM_B32, v[1] PS) y Refutación de ExecuteIndirect
- [#21] Erradicación Total del Fondo Verde Sólido (0,207,0) / (0,80,0) / (0,231,0)
- [#22] Inanición de 397 cs_6_6 Cacheados en Disco (DISPATCH real 10.83% -> 87.50%)
- [#23] 498 DISPATCH (1 158 Totales) en Fallback con cs_hash = 0x0
- [#24] Stall de 27.7-30+ s en Gate 1 DEBUG=1 sobre lib_mtx_ con Mega-Shaders cs_6_6
- [#25] Ceguera Inter-Etapa (Depth/GBuf0/SceneColor/Post0) y Aislamiento de Causa Raíz de Pantalla Negra 3D
- [#26] Corrección de ABI D3D12.X (Frentes 0/1/2), Prólogo CS Branchless, ABI por Etapa y Atasco del Pool Frío DXC
- [#27] DepthEnable=FALSE Global en 0x4005D800, GPU Hang en ExecuteIndirect y Crash 0xC0000005 en slot70+0x293
- [#28] Precompilador Offline isa_cache/, Aceleración DXC (select()/Load4), Prelaunch PS1 y Popup Vice City
- [#29] Corrupción de Glifos (Layout == 0x100u), Techo 128 MB PipelineLibrary, Prewarm 0 y Pico RAM 16 373 MB
- [#30] Blindaje A8_UNORM (_A8B1), Colores Originales (_TYPELESS), Ventana 4. BRILLO y SW_4KB_S v8 / xg_xs.dll
- [#31] Blindaje TEXTURE1D->TEXTURE2D / TEXTURE3D->null, VAs Solapadas, D3D12_CLEAR_VALUE y Guarda DEBUG=1 Prewarm
- [#32] Workers PSO Estrangulados, 4 Oleadas ModeA, Pantalla Negra, Brújula Negra (tr=0) y Popup Compacto
- [#33] Spam Rojo y Bloqueo Win32 ante DEVICE_REMOVED, Pantalla Gris sin Spinner y Fixes H1/H2/H3
- [#34] Guardado Atómico, Cierre Ordenado, Watchdog Adaptativo y Fixes Lifter/DX12/VFS/Bink2 (ABI 0x4D33000B)
- [#35] Higiene de Cierre, Watchdog, Diagnóstico 3D y Fix DEVICE_REMOVED 0x887A0001 (is_compatible_typeless_view)
- [#36] Espejo MS+PS, Dictamen 2560x1440 (PSI=0 -> Fase 4), Claves _S<hash>, Gates DXC y Blindaje del Telón
- [#37] Regresión de Menús Negros (fix1-fix3) y Agotamiento de Slots Persistentes (fix3 + fix4)
- [#38] Estabilidad device_lost = 0 bajo Evicción LRU, Sub-lotes <= 1024 y Guard DispatchMesh on compute PSO
- [#39] Estabilidad de Memoria, Dedup slot_refs_, Cierre graceful Real y Validación Bloque 4
- [#40] Diagnóstico GPU 0x1D1D110000 / PIPELINE_STATISTICS1, Reuso de Slabs DEFAULT e Higiene --graceful-sec
- [#41] Fix Skipping promotion (174 MB) para Buffer UAV y Sonda Binaria GPU vs CPU de 0x1D1D110000
- [#42] Sync UMA Incremental Lock-Free (Coalescing gap=0, Blindaje !slice.is_overflow) y Cierre FASE 7d (Gate 2 + Gate 1 DEBUG=1 0/0/0/0)
- [#43] Aceleracion UMA, Slot70/Dx12AliasBuf, Dynamic Ring con Fence, Drenaje frame+1 y Estabilidad de Memoria Host (FASES 8-10)
- [#44] MS -O3 (ABI 0x4D33000D), Estabilidad device_lost=0, up(ov=0 stalls=0), Recorte RSS/WorkingSet y Stride Tipado S23 (FASES 12-14)
- [#45] Lifter RDNA2->DXIL (7 Fixes + Remapeo SGPR Spill, ABI 0x4D33000F), Fix ODR/Ninja #deps, StageInspector UNORM/Normal, Compute Culling S23[0x93] y Estabilidad 4/4 (FASES 15-16)

## Entradas

> REGLA PERMANENTE DE GOBERNANZA (NO NEGOCIABLE):
> 1. Este archivo es estrictamente append-only: toda sesión nueva debe leerlo al arrancar para no repetir hipótesis refutadas ni romper invariantes.
> 2. Prohibido cerrar una ronda con bloqueos resueltos o ejecutar `git commit`/`git push` sin actualizar en el mismo cambio `BLOQUEOS_SUPERADOS.md` y `SESION_ACTUAL.md` (más `ESTADO_PROYECTO.md`/`REPORTE_DX12.md`/`README.md` cuando cambie un hito).
> 3. Cada entrada debe registrar: síntoma, causa raíz comprobada (y descartes), fix/archivos, verificación medida e invariante anti-regresión.

Registro cronológico completo desde la mudanza al backend DirectX 12 Nativo (`M1–M2`) hasta el cierre de Ronda 2d (`v0.11-dx12`, 2026-12-16) y posteriores entradas `#27–#41`. Todas las entradas tempranas anteriores al primer commit DX12 etiquetado (`200cf66`, 2026-12-14) se reconstruyen fielmente a partir de `git log`, `REPORTE_DX12.md`, `ESTADO_PROYECTO.md`, `docs/RAGE_D3D12X_ABI.md` y el historial previo de este mismo archivo (marcadas explícitamente).

### [#01] Base DX12 Nativo (Agility SDK 618), ABI D3D12.X, Detile GPU SW_4KB_S y Bink2 4K + Audio Inicial

- ID: #01
- Fecha: No registrada (M1–M2)
- Categoria: Migración a DirectX 12 Nativo (`M1–M2`) `[reconstruido desde REPORTE_DX12 / RAGE_D3D12X_ABI]`
- Commit: No registrado
- Sintoma: Tras migrar fuera de Vulkan, el binario Scarlett (`game_scarlett_master.exe`) requería una capa nativa D3D12.X (`ID3D12DeviceX`, `DeviceSlot70`, `PresentX`, `xg_xs.dll`, `XCRDAPI.dll`) capaz de crear recursos, descifrar tiling `SW_4KB_S`, sostener Bink2 4K y audio sin slots COM sin implementar ni errores de validación.
- Causa raiz y descartes: La ABI Scarlett usa slots COM propios (`CreateGraphicsPipelineStateX` slots 55/62, `DeviceSlot70` slot 70, `CreateCommittedResourceX` slot 127, `CreatePlacedResourceX` slot 133, `PresentX` slot 32, `Signal` Xbox slot 16, `IXGTextureAddressComputer` no-IUnknown con límite de 6 entradas de tiling en `0x1403442AF`), incompatibles con llamadas directas a `d3d12.dll` de PC sin traducción explícita de ABI y detiling GPU.
- Solucion: Backend nativo sobre Agility SDK 618 (`D3D12Core.dll 1.618.5.0`, `ID3D12Device10`, `EnhancedBarriers=TRUE`, DRED 1.2), `Dx12ResourceTracker`, `Dx12MemoryManager`, `Dx12DescriptorManager`, `DeviceSlot70`, `Dx12Detile` (`SW_4KB_S` en `cs_6_6` firmado 6 980 B), `Dx12Swapchain` y `Dx12BinkOverlay`, más shims `d3d12_xs`/`xg_xs`/`xmem`/`XCRDAPI` y audio (`XAudio2Shim`, `XMA2`, `xapu.dll`, `chad.dll`).
- Archivos afectados: `src/gpu_dx12/`, `src/shims/`, `src/audio/`.
- Verificacion: `[reconstruido desde REPORTE_DX12]` `DebugLayer: 0/0`, `GBV: 0/0`, `unimplemented_com_slots = []`, `detile_sw4kbs` (`cs_6_6`) operativo, Bink2 4K + audio inicial a ~60 FPS, pico 1 713 MB VRAM / 5 984 MB RAM privada.
- Invariante anti-regresion: Mantener compatibilidad exacta de vtables D3D12.X documentada en `docs/RAGE_D3D12X_ABI.md`, `D3D12SerializeVersionedRootSignature` enmascarando flags Xbox a bits estándar (`& 0xFFF`) y tope de `<= 6` entradas en `XG::GetResourceTiling`.

### [#02] Traductor Binario RDNA2 -> IR SSA -> HLSL SM 6.6 -> DXIL y Mesh Shaders (ms_6_6)

- ID: #02
- Fecha: No registrada (M3–M4)
- Categoria: Lifter RDNA2→DXIL, Mesh Shaders y Primera UI Nativa (`M3–M4`) `[reconstruido desde REPORTE_DX12 / BLOQUEOS_SUPERADOS]`
- Commit: No registrado
- Sintoma: Sin recompilación binaria de shaders RDNA2 (GFX10) de Xbox Scarlett a DXIL SM 6.6 firmado, ni los pases clásicos (`VS`/`PS`/`CS`) ni la geometría moderna 3D (`DispatchMesh`/`ExecuteIndirect`) podían ejecutarse en hardware DX12 de PC.
- Causa raiz y descartes: Los PSOs de GTA VI entregan bytecode nativo RDNA2 dentro de blobs Scarlett (`0x4005D800` y variantes), incluyendo Mesh Shaders NGG (`S_SENDMSG(MSG_GS_ALLOC_REQ)`, `EXP_POS0`, `EXP_PARAM*`, `EXP_PRIM`) y acceso bindless SM 6.6.
- Solucion: Pipeline completo `rdna2_decoder` → `rdna2_cfg` → `rdna2_ir` → `hlsl_emitter` (`vs_6_6`, `ps_6_6`, `cs_6_6`, `gs_6_6`) y `hlsl_emitter_mesh` (`ms_6_6`) → `dxil_compiler` (DXC 1.8.2505.32 + `dxil.dll` signer), ejecución `DispatchMesh` vía `ID3D12GraphicsCommandList6` + `ExecuteIndirect`, `ID3D12PipelineLibrary1` persistente y suite `tools/dxil_microtest.cpp`.
- Archivos afectados: `src/shader_dxil/`, `src/gpu_dx12/dx12_cmdlist_draw.cpp`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `tools/dxil_microtest.cpp`.
- Verificacion: `[reconstruido desde REPORTE_DX12]` `mendoza_dxil_microtest.exe` 4/4 PASS (`VS=4 960 B`, `PS=4 400 B`, `CS=3 852 B`, `MS=4 152 B` + 4 fallbacks firmados), `DebugLayer: 0 err`, `DRED: 0`, `mesh = 2` iniciales.
- Invariante anti-regresion: Todo cambio en `src/shader_dxil/` exige `mendoza_dxil_microtest` 4/4 PASS con firma DXIL válida (`verify_signed_dxil == true`) y gestión explícita de `kLifterAbiHash`.

### [#03] Desbloqueo de Primera UI Nativa en ppResources[0] (SELECTOR DE PERFIL (Y) y COPYRIGHT)

- ID: #03
- Fecha: No registrada (M3–M4 / R1–R9)
- Categoria: Lifter RDNA2→DXIL y Primera UI Nativa (`M3–M4 / R1–R9`) `[reconstruido desde REPORTE_DX12 / BLOQUEOS_SUPERADOS]`
- Commit: No registrado
- Sintoma: Los pases de UI de Scaleform ejecutaban draws sobre `ppResources[0]` / `PRESENT_BB` sin producir vértices ni píxeles visibles correctamente proyectados.
- Causa raiz y descartes: Faltaba mapear la ABI de Vertex Shader de Xbox (`cbuffer MendozaUserSgprs` `uint4[8]`, `IASetVertexBuffers`, prólogo de 24 B), bajar instrucciones RDNA2 críticas (`S_MOV_B64`, `S_BFE_*`, `VOP3P`, `MTBUF` GFX10) y soportar primitiva `D3D_PRIMITIVE_TOPOLOGY_RECTLIST` (enum 17 de Xbox inexistente en DX12 de PC) mediante Geometry Shader.
- Solucion: Emisión de `MendozaUserSgprs`, `MTBUF`, `S_MOV_B64`/`S_BFE_*`/`VOP3P` y primer GS `RECTLIST` (`gs_6_6`) con `kLifterAbiHash = 0x4D330007u`.
- Archivos afectados: `src/shader_dxil/`, `src/gpu_dx12/dx12_pipeline.cpp`.
- Verificacion: `[reconstruido desde REPORTE_DX12]` UI nativa `SELECTOR DE PERFIL (Y)` (`f=2 017`) y `COPYRIGHT` (`f=2 880`) visibles en `ppResources[0]` con `InvDesc = 0`, `DebugLayer: 0 err`, `DRED: 0`.
- Invariante anti-regresion: Preservar `cbuffer MendozaUserSgprs` (`uint4 g_user_sgpr[8]`) en `cb0` y la emulación GS `RECTLIST` para topología Xbox 17.

### [#04] Presión de Memoria en DeviceSlot70 (-4.06 GB VRAM y -4.18 GB RAM)

- ID: #04
- Fecha: No registrada (M3–M4 / R1–R9)
- Categoria: Memoria DX12 / `DeviceSlot70` (`M3–M4 / R1–R9`) `[reconstruido desde REPORTE_DX12 / BLOQUEOS_SUPERADOS]`
- Commit: No registrado
- Sintoma: Al promover de forma ansiosa miles de recursos creados vía `DeviceSlot70`, el consumo escalaba a 5 990 MB VRAM y 10 488 MB RAM privada antes siquiera de salir del menú, amenazando el presupuesto de la RTX 3070 Ti 8 GB (7 054 MB).
- Causa raiz y descartes: La mayoría de las vistas creadas por streaming en `DeviceSlot70` no se consumen inmediatamente en GPU; materializar slabs `DEFAULT` al crearlas desperdiciaba gigabytes de VRAM y RAM de respaldo.
- Solucion: Lazy Promotion en `DeviceSlot70` y `Dx12ResourceTracker` (`slabs: 16 -> 0..1`, `promoted: 4 288 -> 4`).
- Archivos afectados: `src/gpu_dx12/dx12_slot70.cpp`, `src/gpu_dx12/dx12_resource_tracker.cpp`.
- Verificacion: `[reconstruido desde REPORTE_DX12]` `VRAM_total` bajó de 5 990 MB a 1 931–1 959 MB (-4.06 GB) y Private RAM de 10 488 MB a 6 308–6 599 MB (-4.18 GB).
- Invariante anti-regresion: Mantener Lazy Promotion en `DeviceSlot70` y respetar siempre el presupuesto `VRAM <= 7 054 MB` / `RAM privada <= 16 384 MB`.

### [#05] Cuello de resolve_op_roots (6.26x) y Corrupción de Índices Bindless (Dynamic Descriptor Ring)

- ID: #05
- Fecha: No registrada (M3–M4 / R1–R9)
- Categoria: Rendimiento CPU / Bindless (`M3–M4 / R1–R9`) `[reconstruido desde REPORTE_DX12 / BLOQUEOS_SUPERADOS]`
- Commit: No registrado
- Sintoma: Lecturas directas sobre memoria Write-Combined del Upload Ring hundían el rendimiento CPU en `resolve_op_roots`, mientras que índices de descriptor por encima de 16 bits provocaban `InvDesc > 0` / accesos fuera de rango en shaders de RAGE.
- Causa raiz y descartes: Los shaders de RAGE enmascaran los índices dinámicos de descriptor con `S_AND_B32 s9, s9, 0xC000FFFF` (solo 16 bits bajos útiles: `[1..65 535]`); además, leer tablas desde memoria WC sin copia a stack L1 penalizaba en órdenes de magnitud cada draw.
- Solucion: Dynamic Descriptor Ring acotado estrictamente a `[1..65 535]`; copia `local_tbl` en caché L1 anti-WC, `UploadedVbRange` e `ib_cache`.
- Archivos afectados: `src/gpu_dx12/dx12_descriptors.cpp`, `src/gpu_dx12/dx12_cmdlist_draw.cpp`.
- Verificacion: `[reconstruido desde REPORTE_DX12]` Aceleración 6.26× en `resolve_op_roots` y `InvDesc = 0` sostenido en todas las corridas posteriores.
- Invariante anti-regresion: Dynamic Descriptor Ring estrictamente dentro de `[1..65 535]` (por `S_AND_B32 s9, s9, 0xC000FFFF`) y mantener `local_tbl` anti-Write-Combined al leer tablas del Upload Ring.

### [#06] Ceguera ante [VEH-Breakpoint] y Verificación de XGameSave

- ID: #06
- Fecha: 2026-12-14
- Categoria: Ciclo Nocturno `stable v0.10-dx12` / R1 `[reconstruido desde git log / REPORTE_DX12]`
- Commit: `200cf66`
- Sintoma: Los breakpoints `EXCEPTION_BREAKPOINT` dentro de `ntdll.dll` eran filtrados por módulo y quedaban sin stack walk ni minidump, mientras se desconocía si `XGameSave` completaba el guardado de `SettingsProfileSettings` tras Onboarding.
- Causa raiz y descartes: `veh_handler.cpp` filtraba excepciones por módulo del ejecutable, ocultando corrupciones de heap detectadas dentro de `ntdll.dll`.
- Solucion: Eliminado filtro restrictivo con guarda atómica anti-reentrancia, tope de 2 `.dmp` con `EXCEPTION_POINTERS*` real y stack walk de 32 frames; logging con flush en `xgameruntime_shim.cpp`.
- Archivos afectados: `src/diagnostics/veh_handler.cpp`, `src/os_vfs/xgameruntime_shim.cpp`.
- Verificacion: `[reconstruido desde REPORTE_DX12]` Trazas completas capturadas para `ntdll.dll+0x7F3A` y `XGameSave` verificado con `S_OK` en RAM al guardar `SettingsProfileSettings`.
- Invariante anti-regresion: Conservar captura VEH con `EXCEPTION_POINTERS*` real y tope de minidumps para evitar acumulación en `logs/`.

### [#07] Onboarding Inestable por Conteo de Frames y Latencia de XInput (75.5 s -> 18.73 s)

- ID: #07
- Fecha: 2026-12-14
- Categoria: Ciclo Nocturno `stable v0.10-dx12` / R2–R3 `[reconstruido desde git log / REPORTE_DX12]`
- Commit: `200cf66`
- Sintoma: La automatización de Onboarding dependía del número de frame (rompiéndose al variar los FPS) y el sondeo continuo de 4 slots `XInput` desconectados bloqueaba el hilo principal, alargando la intro Bink2 4K a 75.5 s.
- Causa raiz y descartes: `XInputGetState` sobre mandos desconectados incurre en latencia de kernel por llamada en Windows; dispararlo 4 veces por frame degradaba el frame pacing.
- Solucion: Migración de `InputBridge` a temporización por `steady_clock` desde `bink_end_frame` (13/13 pasos deterministas: calibración, `COPYRIGHT`, casilla + Confirmar en `TÉRMINOS DEL SERVICIO`) y sondeo escalonado en `poll_xinput_locked()` (máx. 1 slot desconectado cada 2 000 ms, 60 Hz en slots conectados).
- Archivos afectados: `src/input/input_bridge.cpp`.
- Verificacion: `[reconstruido desde REPORTE_DX12]` `xinput_ms` bajó a 0.02–0.12 ms, Bink2 4K bajó de 75.5 s a 18.73 s y Onboarding 13/13 pasó de forma 100% autónoma.
- Invariante anti-regresion: Mantener temporización de Onboarding por `steady_clock` y sondeo escalonado de slots `XInput` desconectados.

### [#08] Bink2 4K en Tiempo Real Exacto (75.5 s -> 15.00 s, 450/450 @ 54.5-62.0 FPS)

- ID: #08
- Fecha: 2026-12-14
- Categoria: Ciclo Nocturno `stable v0.10-dx12` / R4, R6 `[reconstruido desde git log / REPORTE_DX12]`
- Commit: `200cf66`
- Sintoma: Incluso tras optimizar `XInput`, Bink2 4K tardaba 18.73–27.2 s (~27 FPS) por subidas masivas redundantes en `DeviceSlot70` y recorridos `O(N)` del tracker de recursos.
- Causa raiz y descartes: `decode_raw_sq_buf_rsrc()` aceptaba descriptores GFX10 V# inválidos/ruidosos generando 45–64 MB/submit en `s70_vbuf`, y `Dx12ResourceTracker` recorría todos los recursos live (6 600+) por submit. Descartado: omitir `Dispatch`/`Copy*`/barreras/fences durante Bink2 (rompe integridad GPU y sincronización).
- Solucion: Validación estricta de V# GFX10 en `decode_raw_sq_buf_rsrc()` y fast-path `O(1)`/`O(dirty)` con contadores atómicos y lista de VAs sucios.
- Archivos afectados: `src/gpu_dx12/dx12_slot70.cpp`, `src/gpu_dx12/dx12_resource_tracker.cpp`.
- Verificacion: `[reconstruido desde git log 200cf66 / REPORTE_DX12]` `s70_vbuf` bajó de 45–64 MB a 199–265 KB/submit (`ops < 1 ms`); Bink2 4K 15.00 s exactos (450/450 @ 54.5–62.0 FPS, `video_rendering_verified = true`, 0 drops) en `DEBUG=0` y `DEBUG=1`.
- Invariante anti-regresion: Durante Bink2 NUNCA omitir `Dispatch` (compute), `Copy*`, barreras ni `WriteBufferImmediate`/fences; conservar validación V# estricta y tracker `O(1)`/`O(dirty)`.

### [#09] [VEH-Breakpoint] ntdll.dll+0x7F3A (UAF +0x1A4 en bloque 0x11A27) — Mitigación Silenciosa

- ID: #09
- Fecha: 2026-12-14
- Categoria: Ciclo Nocturno `stable v0.10-dx12` / R5–R8 `[reconstruido desde git log / REPORTE_DX12]`
- Commit: `200cf66`
- Sintoma: Corrupción de heap en `ntdll.dll+0x7F3A` causada por sobreescritura de 32 bytes (`MendozaPipelineStateX+0x10..+0x2F`, `magic="MENDOZA1"`) sobre un bloque liberado de tamaño `0x11A27` B.
- Causa raiz y descartes: UAF en `+0x1A4` sobre bloques en el rango `[0x119C0..0x11A60]`. Descartado: activar Page Heap global (`gflags`) sobre `game_scarlett_master.exe` (riesgo inmediato de OOM en host de 24 GB). Estado honesto: mitigado silenciosamente, NO erradicado de raíz.
- Solucion: Aislamiento silencioso de heap para bloques `[0x119C0..0x11A60]` en `blk11a40_guard` (sin prefijos `[TEMP-DIAG-*]`).
- Archivos afectados: `src/diagnostics/blk11a40_guard.{h,cpp}`.
- Verificacion: `[reconstruido desde REPORTE_DX12]` 0 `[VEH-Breakpoint]` a lo largo de R8–R13 y en todas las corridas posteriores (`v0.10-dx12` y `v0.11-dx12`).
- Invariante anti-regresion: Conservar `blk11a40_guard` intacto hasta erradicar de raíz el UAF `+0x1A4`, y NUNCA activar Page Heap global (`gflags`).

### [#10] DXGI_ERROR_INVALID_CALL (0x887A0001) y device_lost en Transición a Carga/3D

- ID: #10
- Fecha: 2026-12-14
- Categoria: Ciclo Nocturno `stable v0.10-dx12` / R10 `[reconstruido desde git log / REPORTE_DX12]`
- Commit: `200cf66`
- Sintoma: Al pasar de Onboarding a carga del mundo 3D, DirectX 12 devolvía `0x887A0001` (`DXGI_ERROR_INVALID_CALL`) disparando `device_lost`.
- Causa raiz y descartes: `write_raw_buffer_uav()` y `write_raw_buffer_srv()` escribían `FirstElement`/offsets en vistas `R32_TYPELESS` RAW sin alinear estrictamente a múltiplos de 16 bytes exigidos por DX12.
- Solucion: Alineación estricta a 16 bytes en `write_raw_buffer_uav()` y `write_raw_buffer_srv()`.
- Archivos afectados: `src/gpu_dx12/dx12_descriptors.cpp`.
- Verificacion: `[reconstruido desde REPORTE_DX12]` `device_lost = 0`, 0 errores `[D3D12-DEBUG]` en transición y mundo 3D.
- Invariante anti-regresion: Todo offset de buffer RAW UAV/SRV debe mantenerse alineado a 16 bytes.

### [#11] Crash 0xC0000005 en t = 200.3 s (MendozaFenceX con vtbl[31:0] == 0)

- ID: #11
- Fecha: 2026-12-14
- Categoria: Ciclo Nocturno `stable v0.10-dx12` / R11 `[reconstruido desde git log / REPORTE_DX12]`
- Commit: `200cf66`
- Sintoma: Access Violation (`0xC0000005`) determinista a los ~200.3 s durante carga/3D al invocar un método sobre `MendozaFenceX` cuya mitad inferior de vtable había sido sobreescrita con 0.
- Causa raiz y descartes: Corrupción vecina en heap sobre el objeto `MendozaFenceX` y sobre estructuras de `MendozaCommandListX` cuando convivían en el heap estándar junto a escrituras `WriteValueImmediate`.
- Solucion: Aislamiento de cada `MendozaFenceX` en su propia página `VirtualAlloc(4096)`, guarda `[Dx12WviGuard]` y scratch inline en `MendozaCommandListX`.
- Archivos afectados: `src/gpu_dx12/dx12_queue_fence_x.cpp`.
- Verificacion: `[reconstruido desde REPORTE_DX12]` 0 crashes `0xC0000005`, 0 AVs en corridas de 300 s, 360 s y 11m 25s.
- Invariante anti-regresion: Mantener cada `MendozaFenceX` aislado en página `VirtualAlloc(4096)` dedicada y conservar `[Dx12WviGuard]`.

### [#12] Cajas Negras Opacas Detrás de Textos UI (Alpha Blending Nativo RDNA2)

- ID: #12
- Fecha: 2026-12-14
- Categoria: Ciclo Nocturno `stable v0.10-dx12` / R11 `[reconstruido desde git log / REPORTE_DX12]`
- Commit: `200cf66`
- Sintoma: Los glifos de Scaleform/Onboarding y menús aparecían encerrados en cajas negras opacas por falta de Alpha Blending en los PSOs creados desde blobs Scarlett `0x4005D800`.
- Causa raiz y descartes: Los blobs Scarlett `0x4005D800` codifican `CB_BLEND0..7_CONTROL` en offsets `+0xD0..+0xEC` y `CB_TARGET_MASK` en `+0x78`, pero el parser dejaba `BlendEnable = FALSE` por defecto.
- Solucion: Decodificación real de `CB_BLEND0..7_CONTROL` (`+0xD0..+0xEC`) y `CB_TARGET_MASK` (`+0x78`).
- Archivos afectados: `src/gpu_dx12/dx12_pipeline.cpp`.
- Verificacion: `[reconstruido desde REPORTE_DX12]` Textos principales y botones limpios sin cajas negras (`r11_ui_blend.png`), 0 errores `[D3D12-DEBUG]` en `DEBUG=1`.
- Invariante anti-regresion: Nunca romper la decodificación de `CB_BLEND0..7_CONTROL` al tocar RTs de UI o formatos enteros (donde `BlendEnable` debe forzarse `FALSE` únicamente en RTs `UINT`/`SINT`).

### [#13] Aceleración 3D (-39x), 6 Workers SJF y Estabilidad hasta Gameplay de Lucía

- ID: #13
- Fecha: 2026-12-14
- Categoria: Ciclo Nocturno `stable v0.10-dx12` / R12–R13 + Corrida Manual 11m 25s `[reconstruido desde git log / REPORTE_DX12]`
- Commit: `200cf66`
- Sintoma: Al cruzar Onboarding y carga (~85 s), `exec_batch` 3D tomaba 2 319.77 ms por frame y `real/draws` se estancaba en 9.2%.
- Causa raiz y descartes: Compilación síncrona/insuficiente de PSOs y sobrecosto de grabación por submit en el hilo ejecutor 3D.
- Solucion: Optimización de `exec_batch` y 6 workers SJF con deduplicación de stages y variantes asíncronas.
- Archivos afectados: `src/gpu_dx12/dx12_cmdlist_draw.cpp`, `src/gpu_dx12/dx12_pipeline.cpp`, `src/gpu_dx12/dx12_pipeline_cache.cpp`.
- Verificacion:
  - `[reconstruido desde git log 200cf66 / REPORTE_DX12]` `exec_batch` 3D recortado ~39× (2 319.77 ms → p50 59.60 ms, `f=6 840`, 16.4 avg / 29.6 max FPS en R12).
  - R13 alcanzó 644 DXIL / 425 PSOs (92 mesh) y `real/draws: 9.2% -> 43.9%`.
  - Corrida manual de 11m 25s continuos sobre `v0.10-dx12` llegó hasta el primer control jugable de Lucía (`Muévete con [L]` / `Mira alrededor con [R]` en `t=11:04`) con 0 crashes, 0 `[D3D12-DEBUG]` errors, `InvDesc = 0`, 6 700+ draws DX12 y `VRAM <= 3.9 GB`.
- Invariante anti-regresion: Mantener compilación asíncrona no bloqueante de PSOs y presupuestos `VRAM <= 7 054 MB` / `RAM <= 16 384 MB`.

### [#14] Secuestro del Swapchain por TVs Bink2 In-World y Falso Veto a FMVs Art Deco 2560x1440

- ID: #14
- Fecha: 2026-12-15
- Categoria: Consolidación `pre-v0.11-dx12` y Fases 1–2 (`v0.11-dx12 / R1 + R2c`)
- Commit: `8861f18`
- Sintoma: En `t=05:30`, `09:26–11:02` y `11:12–11:24`, comerciales de TVs dentro del mundo (`Pindayho`, `rydeme`, `Eager Beaver Express`, `Chihuahua Hotdogs`, `1920×1088` / `736×1280`) disparaban `Bink2 Video: ACTIVE` tapando el gameplay a pantalla completa. Posteriormente, en R2b (`004937`/`005008`), el veto 3D llegó a marcar puntualmente un clip Art Deco `2560×1440` como `In-World TV suppressed`.
- Causa raiz y descartes: `Dx12BinkOverlay` rastreaba una única instancia Bink2 sin distinguir FMVs fullscreen de texturas TV in-world; el bit 0 de `hdr_flags` discrimina de forma determinista ambos tipos (`bit 0 == 0`: FMV 4K `0xC04445A` y Art Deco `2560×1440` `0x44452`; `bit 0 == 1`: TVs in-world `1920×1088` `0x44453` y `736×1280` `0x444D3`). En R2b el veto por actividad 3D se aplicaba antes de autorizar `bit 0 == 0 && >= 2560×1440`.
- Solucion: Tabla thread-safe multi-instancia de hasta 8 handles `bnk` (`g_bink_movies`), liberación limpia en `BinkClose`, discriminador `hdr_flags` bit 0, `bink_is_authorized_fullscreen_fmv()` (`(hdr_flags & 1u) == 0u && y_w >= 2560u && y_h >= 1440u`), toggle `SDL_SCANCODE_F2` (`Auto / ForceOff / ForceOn`) y activación de `skip_hidden_gfx_draws` exclusivamente cuando el overlay fullscreen sustituye el blit.
- Archivos afectados: `src/audio/bink_video_bridge.h`, `src/audio/xaudio2_shim.cpp`, `src/gpu_dx12/dx12_bink_overlay.{h,cpp}`, `src/gpu_dx12/dx12_guest_blit.cpp`.
- Verificacion: Gate 1 `DEBUG=1` Bink2 4K 15.0 s @ 61.9–62.0 FPS; Gate 2 confirma 0 falsos vetos `2560×1440` (`verify_frame_gate2_004860.png`) y `In-World TV suppressed (1920x1088) x2` activo en 3D (`verify_frame_gate2_005220.png`).
- Invariante anti-regresion: `skip_hidden_gfx_draws` NUNCA debe activarse con TV in-world ni en modo `ForceOff`; `(hdr_flags & 1) == 0 && >= 2560×1440` nunca debe ser vetado como TV in-world.

### [#15] Ghosting/Apilamiento de Subtítulos y 17 935 Clears Perdidos (rtv_cap=0, dsv_cap=0, ops_trunc=0)

- ID: #15
- Fecha: 2026-12-15
- Categoria: Consolidación `pre-v0.11-dx12` y Fases 1–2 (`v0.11-dx12 / R1–R2`)
- Commit: `8861f18`
- Sintoma: Entre `t=03:20` y `09:13`, los subtítulos y créditos se apilaban sin limpiarse hasta cambio de capítulo; el runtime descartaba 17 935 clears (19.3%) por agotamiento de heaps RTV/DSV, truncamiento en 2048 ops y `bad_fmt=1 265`.
- Causa raiz y descartes: `kRtvSlotsPerInFlight = 320`, falta de caché intra-submit de RTV/DSV en `Clear`/`Draw`/`DispatchMesh`/`ExecuteIndirect`, tope `kMaxOpsPerCmdList = 2048`, ausencia de copia por valor de `pRects` en `cmd_clear_rtv`, y `DXGI_FORMAT_R8_UINT (62)` rechazado por `sanitize_rtv_format`. Descartado: sintetizar `ClearRTV` artificiales desde `DiscardResource` (slot 55 se mantuvo solo en observación); también se verificó que `frames_overlapped = 8` de `subtitle_check` en R2b era un falso positivo por diálogos de 2 líneas.
- Solucion: Almacenamiento dinámico en `MendozaCommandListX` (`kMaxOpsPerCmdList: 2048 → 8192` en R1 y 32768 en R2d) con contador `ops_truncated`, copia por valor de `D3D12_RECT` en `cmd_clear_rtv`, expansión de heaps RTV (`2048/6144`) y DSV (`1024/3072`) + cachés intra-submit en `Clear`/`Draw`/`DispatchMesh`/`ExecuteIndirect`, y soporte de `DXGI_FORMAT_R8_UINT (62)` forzando `BlendEnable=FALSE` en RTs enteros.
- Archivos afectados: `src/gpu_dx12/dx12_cmdlist_record.{h,cpp}`, `src/gpu_dx12/dx12_cmdlist_x.cpp`, `src/gpu_dx12/dx12_cmdlist_draw.{h,cpp}`, `src/gpu_dx12/dx12_pipeline.cpp`, `tools/run_test.py` (`--subtitles`).
- Verificacion: `rtv_cap: 211 → 0`, `dsv_cap: 493 → 0`, `ops_trunc = 0`, `bad_fmt: 1 265 → 13..47`; subtítulos visualmente 100% limpios sin ghosting ni encime verificados en `rt_0x1f94750000_3840x2160.png` y `verify_frame_gate2_{004937,005220,005263,004938}.png`.
- Invariante anti-regresion: Nunca almacenar `pRects` crudo del guest en ops grabados (copiar siempre por valor) y forzar `BlendEnable = FALSE` en RTs de formato entero (`UINT`/`SINT`) para 0 errores en `DEBUG=1`.

### [#16] Sonda [RenderPassGraph] (ops=0, Ruta Relativa, Re-Armado, inf y Metadatos)

- ID: #16
- Fecha: 2026-12-15
- Categoria: Consolidación `pre-v0.11-dx12` y Fases 1–2 (`v0.11-dx12 / R1b–R2b`)
- Commit: `8861f18`
- Sintoma: En R1 el grafo `[RenderPassGraph]` reportaba `ops=0` y no escribía archivo JSON en disco; luego presentaba cascada de re-armado, `inf` inválido en JSON `clear_color` y `first_op`/`last_op`/`is_present` incompletos.
- Causa raiz y descartes: `queue_present_x(frame)` llamaba `on_frame_begin(frame)` y `on_frame_end(frame)` en el mismo `PresentX` (capturando un intervalo vacío), y la ruta relativa `"logs/"` apuntaba al CWD del juego (`G:\GTA VI`) en lugar de `MENDOZA_LOG_DIR`/directorio de la DLL.
- Solucion: Invertido orden en `queue_present_x` (`on_frame_end(frame)` antes de `on_frame_begin(frame+1)`), guarda anti-rearmado, resolución absoluta vía `MENDOZA_LOG_DIR`/DLL dir, sanitización `inf/nan → 0`, separación de `first_op_idx`/`last_op_idx`/`is_present`, espera de fence de `direct_queue` antes del readback y soporte de triggers `MENDOZA_RENDERPASS_GRAPH_3D_OFFSET` / `MIN_MESH` / `MIN_REAL_MESH`.
- Archivos afectados: `src/gpu_dx12/dx12_render_pass_graph.{h,cpp}`, `src/gpu_dx12/dx12_queue_fence_x.cpp`.
- Verificacion: JSONs válidos completos en disco (`render_pass_graph_f4995.json`, `f4928.json`, `f4797.json`, `f4939.json`, `f4840.json` con 3 359–9 394 ops) y 0 overhead con `MENDOZA_RENDERPASS_GRAPH=0`.
- Invariante anti-regresion: Siempre restaurar exactamente el estado de barrera previo de cada RT tras el readback de diagnóstico y mantener 0 overhead cuando esté desactivado.

### [#17] Copias GPU->GPU Omitidas (CopyResource / CopyTextureRegion) en G-Buffers y Depth

- ID: #17
- Fecha: 2026-12-15
- Categoria: Consolidación `pre-v0.11-dx12` y Fases 1–2 (`v0.11-dx12 / R2`)
- Commit: `8861f18`
- Sintoma: El primer grafo (`f4995`) reveló que las 4 copias `COPY_RESOURCE` críticas de los 3 G-Buffers `2560×1440` + Depth se quedaban en ruta CPU-only (`executed=false`), dejando las texturas destino en GPU vacías.
- Causa raiz y descartes: `CopyResource`/`CopyTextureRegion` no despachaban la copia GPU→GPU en el `ID3D12GraphicsCommandList`, y en `s93 #11278` el juego emitía una copia cruzada de planos (`fmt=19 R32G8X24_TYPELESS → fmt=39 R32_TYPELESS`) inválida en DX12 nativo.
- Solucion: Ejecución real GPU→GPU de `CopyResource` y `CopyTextureRegion` con barreras exactas `prev → COPY_SOURCE/COPY_DEST → prev`, `clear_dirty_flag(dst)` en `Dx12ResourceTracker` (evitando que un upload CPU posterior sobrescriba VRAM con ceros), validación estricta (`src != dst`, `Dimension`, `W×H×Depth`, `MipLevels`, `SampleDesc`, subrecursos y box) y omisión segura logueada (`[Dx12CopySkip]`) para copias incompatibles `fmt=19→39`.
- Archivos afectados: `src/gpu_dx12/dx12_cmdlist_x.cpp`, `src/gpu_dx12/dx12_cmdlist_record.{h,cpp}`, `src/gpu_dx12/dx12_cmdlist_draw.cpp`.
- Verificacion: 2 575 `CopyResource` GPU→GPU ejecutados (`executed=true` verificado en RPG `#2835..#2837`, `#6436`), 0 errores `[D3D12-DEBUG]` en Gate 1 `DEBUG=1`.
- Invariante anti-regresion: Siempre invalidar el flag `dirty` de CPU→GPU del destino tras una copia GPU→GPU y validar compatibilidad de planos/formatos antes de emitir `Copy*` nativo.

### [#18] Corte Diagonal BL->TR en ppResources[0] (#6553, 43.93% -> 88.89% Rectángulo Completo 3840x1920)

- ID: #18
- Fecha: 2026-12-15
- Categoria: Consolidación `pre-v0.11-dx12` y Fases 1–2 (`v0.11-dx12 / R2–R2b`)
- Commit: `8861f18`
- Sintoma: En R13 y R2, un triángulo negro gigante diagonal `BL→TR` cortaba media pantalla (`nz%=43.93%`) sobre `ppResources[0]`.
- Causa raiz y descartes: Doble causa verificada: (1) el GS `RECTLIST` original asumía orden fijo de vértices (`v3 = v[0]+v[2]-v[1]`), produciendo bowtie/culling cuando el orden variaba; (2) el pase final `#6553` (`pso=0xa47d5fedc32da71b`, `vs=0x7ce7f83cafdbe9d1`) es un VS fullscreen procedural sin VB que emite 3 esquinas `RECTLIST` `(-1,+1), (-1,-1), (+1,+1)` mientras el guest vincula `TRIANGLELIST (4)`. Refutaciones clave: (a) el campo `topology` del JSON RPG registra `op.topo` guest, no la topología efectiva; (b) `dxc -dumpbin` de `ps_6_6_bd583c4e7e686d1e_4d330008.dxil` probó que `#6553` es un upscaler 5-tap + blue-noise dither opaco (`2560×1440 → 3840×2160`) seguido de `#3358` (UI con blend) — NO debe llevar `BlendEnable`.
- Solucion: GS `RECTLIST` algebraico universal `"G3R2"` (hipotenusa en NDC `xy`, `v3 = v_a + v_b - v_right`, orden `(v_right, v_a, v_b, v3)` preservando winding, clave de `PipelineLibrary` rotada `G3R2_...`); detección genérica sin hashes `XboxPsoInfo::is_rectlist_vs` (escaneando `src[0..src_count-1]` para `VGPR0`) → `pso_prefers_rectlist()` → `cur_is_rectlist`.
- Archivos afectados: `src/gpu_dx12/dx12_pipeline.cpp`, `src/shader_dxil/rdna2/rdna2_pso_parser.cpp`, `src/gpu_dx12/dx12_cmdlist_draw.cpp`.
- Verificacion: Corte diagonal `BL→TR` 100% eliminado (`nz%` de cobertura `2:1` subió de 43.926% diagonal a 88.889% rectángulo completo `3840×1920`, verificado en `verify_frame_gate2_{005008,005263,005443}.png` y `rt_0x1d27f60000_3840x2160.png`).
- Invariante anti-regresion: Prohibido añadir `BlendEnable` a `#6553` o hardcodear hashes para `RECTLIST`; cualquier cambio al GS `RECTLIST` debe rotar su clave en `ID3D12PipelineLibrary1`.

### [#19] Clasificación Errónea de Mesh PSOs (0xcaa850ab099f7f80) e Inanición SJF (mesh: 12 -> 192)

- ID: #19
- Fecha: 2026-12-15
- Categoria: Consolidación `pre-v0.11-dx12` y Fases 1–2 (`v0.11-dx12 / R2b–R2c`)
- Commit: `8861f18`
- Sintoma: 170 llamadas `DISPATCH_MESH` caían en fallback con `mesh = 12` estancado porque `0xcaa850ab099f7f80` se clasificaba como Compute, mientras `g_mega_shader_mtx` serializaba DXC a 1 hilo (`p50 = 42.8 s/shader`).
- Causa raiz y descartes: En el blob Scarlett de `0xcaa850ab099f7f80`, un stub vacío temprano `q[5]` (256 B, 2 insts `S_INST_PREFETCH; S_ENDPGM`, `Unknown`) activaba `early_cs_only` y descartaba el Mesh Shader real en `q[13]` (1 664 B, 278 insts con `S_SENDMSG`/`EXP_PRIM`). Descartado: separar `SetPipelineState` en slots Graphics/Compute separados en `GuestCmdRecordBuffer` (D3D12 usa un único slot).
- Solucion: Regla general en `rdna2_pso_parser.cpp` (stubs `Unknown` de `<= 4` insts sin exports no disparan `early_cs_only`; Mesh real hasta `idx <= 16` se acepta), scheduler 6 workers (4 Graphics/Mesh + 2 Compute) con prioridad por demanda activa (`active_hits`, `pass_priority`) y concurrencia DXC adaptativa `1→3` en `THREAD_PRIORITY_LOWEST`.
- Archivos afectados: `src/shader_dxil/rdna2/rdna2_pso_parser.cpp`, `src/gpu_dx12/dx12_pipeline.{h,cpp}`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `src/shader_dxil/dxil_compiler.cpp`.
- Verificacion: `mesh_stub = 0`, Mesh PSOs compilados subieron `12 → 122` (R2b) → 192 (R2c) → 217 (R2d) (×18), `fail = 0`.
- Invariante anti-regresion: Nunca hardcodear hashes en `rdna2_pso_parser.cpp`; mantener un único slot de `SetPipelineState` conforme a D3D12.

### [#20] Bugs Reales del Lifter RDNA2->DXIL (SDWA, S_BFM_B32, v[1] PS) y Refutación de ExecuteIndirect

- ID: #20
- Fecha: 2026-12-15
- Categoria: Consolidación `pre-v0.11-dx12` y Fases 1–2 (`v0.11-dx12 / R2b`)
- Commit: `8861f18`
- Sintoma: Al auditar el ISA de `PS_6553` (`0xbd583c4e7e686d1e`) se detectaron 3 bugs de traducción RDNA2→IR/HLSL; en paralelo, se sospechó erróneamente que `ExecuteIndirect` no resolvía PSOs por comando al ver `196/197` fallbacks en `f=4797`.
- Causa raiz y descartes: (1) `rdna2_decoder`/`rdna2_ir` ignoraban la palabra `SDWA` (`extra0 == 1`) en `VOP1`/`VOP2`/`VOPC`, faltaba lowering de `S_BFM_B32` en `lower_sop2`, y `hlsl_emitter.cpp` dejaba `v[1] = 0` en el prólogo de `ShaderStage::Pixel`. (2) Refutación comprobada: `dx12_cmdlist_draw.cpp:2985-2987` ya llama `resolve_mesh_pso`/`resolve_graphics_pso` en cada `ExecuteIndirect` (D3D12 no cambia PSO por comando indirect); los fallbacks de `f=4797` provenían de disparo RPG temprano (`offset_3d=5`, `mesh=7`) + cola fría DXC tras el bump de ABI.
- Solucion: Soporte general `SDWA`, `S_BFM_B32`, inicialización de `v[1]` en prólogo Pixel y actualización `kLifterAbiHash: 0x4D330007u → 0x4D330008u`.
- Archivos afectados: `src/shader_dxil/rdna2/rdna2_types.h`, `src/shader_dxil/rdna2/rdna2_decoder.cpp`, `src/shader_dxil/rdna2/rdna2_ir.cpp`, `src/shader_dxil/hlsl_emitter.cpp`, `src/shader_dxil/dxil_compiler.h`.
- Verificacion: `mendoza_dxil_microtest.exe` 4/4 PASS (`abi = 0x4D330008`, firmado), 1 034 DXIL ABI `0x4D330008` cacheados en disco sin errores DXC (`fail = 0`).
- Invariante anti-regresion: Preservar `kLifterAbiHash = 0x4D330008u` intacto salvo bug comprobado en `src/shader_dxil/`; no reabrir la falsa pista de "PSO por comando en `ExecuteIndirect`".

### [#21] Erradicación Total del Fondo Verde Sólido (0,207,0) / (0,80,0) / (0,231,0)

- ID: #21
- Fecha: 2026-12-15
- Categoria: Consolidación `pre-v0.11-dx12` y Fases 1–2 (`v0.11-dx12 / R2c`)
- Commit: `8861f18`
- Sintoma: En múltiples frames del prólogo/créditos (`005008`, `005263`, `005443`) aparecía un rectángulo 2:1 verde sólido `(0,207,0)` o `(0,80,0)` cubriendo el fondo.
- Causa raiz y descartes: Refutada la sospecha sobre `#3343` `Post0` (`render_pass_graph_f4939.json` probó que `#3343` ejecuta `2/2` real con `nz = 0%` negro puro). La causa raíz real: los clips Art Deco `2560×1440` (`hdr=0x44452`) llaman `BinkPause(bnk, 1)` entre 0.35 s y 1.74 s antes de `BinkClose`, lo cual apagaba `Dx12BinkOverlay` y dejaba expuesto el quad YCbCr del propio motor leyendo planos `Y/Cr/Cb` en cero (`(0,0,0)` YCbCr → verde `(0,207,0)`).
- Solucion: `bink_is_artdeco_closing_hold()` retiene el último frame válido del clip `2560×1440` (`bit 0 == 0`, estrictamente `< 3840` para no afectar la intro 4K) durante el cierre pausado breve (`<= 2 500 ms` hasta `BinkClose`), y `is_bink_video_active()` restringido a `>= 3840` para no pausar workers durante clips Art Deco.
- Archivos afectados: `src/audio/xaudio2_shim.cpp`.
- Verificacion: 0 frames verdes `(0,207,0)` en los 29 PNGs de Gate 2 R2c (`f=4678..5251`) y en Gate 2 R2d (`verify_gate2_f4846/f5400_world3d.png`); Gate 1 Bink2 4K intacto en 15.0 s @ 62.0 FPS.
- Invariante anti-regresion: `bink_is_artdeco_closing_hold()` debe excluir siempre vídeos `>= 3840` (intro 4K) y TVs in-world (`bit 0 == 1`).

### [#22] Inanición de 397 cs_6_6 Cacheados en Disco (DISPATCH real 10.83% -> 87.50%)

- ID: #22
- Fecha: 2026-12-16
- Categoria: Ronda 2d Integrada (`v0.11-dx12 / R2d`)
- Commit: No registrado
- Sintoma: En R2c existían 397 `cs_6_6` DXIL ya cacheados en disco (<1 ms cada PSO), pero solo se cargaron `cs = 54`, desplomando `DISPATCH` real a 10.83% (`396/3 658`) y dejando sin ejecutar culling/indirect-args y deferred lighting.
- Causa raiz y descartes: Los workers encargados de cache-hits hacían work-stealing sobre la cola fría DXC (`p50 = 42.8 s`, `max = 87.4 s`), quedando atrapados detrás de mega-shaders mientras cientos de `.dxil` ya listos en disco esperaban en cola.
- Solucion: Índice O(1) en memoria de los `.dxil` presentes en `%LOCALAPPDATA%\Mendoza\GTA_VI\shader_cache` (`abi = 0x4D330008`, 1 018 → 1 034 entradas, actualizado al escribir a disco sin I/O bajo lock) + 2 workers Fast-Path estrictamente aislados (prohibido work-stealing de cola fría DXC) y prioridad Compute (`pass_prio = 4`).
- Archivos afectados: `src/gpu_dx12/dx12_pipeline.{h,cpp}`, `src/gpu_dx12/dx12_pipeline_cache.cpp`.
- Verificacion: En Gate 2 final (`f=4840` / `f=5400`), `DISPATCH` Compute real saltó de 10.83% → 87.50% (`3 410 / 3 897`), `cs` PSOs compilados subieron `54 → 428` (×7.93), `fast = 809`, `mesh = 217`, `gfx = 180`, `draws_real = 53.45%`.
- Invariante anti-regresion: PROHIBIDO permitir que los workers del carril Fast-Path roben trabajos de la cola fría DXC.

### [#23] 498 DISPATCH (1 158 Totales) en Fallback con cs_hash = 0x0

- ID: #23
- Fecha: 2026-12-16
- Categoria: Ronda 2d Integrada (`v0.11-dx12 / R2d`)
- Commit: No registrado
- Sintoma: En `f4939`, `pso=0x1700a2b339b8c519` (×258), `pso=0xd006c63e5de92f56` (×240) y otros `DISPATCH` (1 158 totales) caían en fallback reportando `cs_hash = 0x0`.
- Causa raiz y descartes: 31 PSOs single-stage del motor Scarlett entregaban su bytecode en el slot `VS` (`PS = null`, `MS = null`) y eran despachados vía `Dispatch()`, por lo que el gestor de pipelines no los promovía a Compute (`cs_6_6`).
- Solucion: Regla general (sin hashes hardcodeados) que promueve automáticamente a pipeline `cs_6_6` nativo cualquier PSO single-stage `VS-only` (`PS=null`, `MS=null`) invocado en `Dispatch()`.
- Archivos afectados: `src/gpu_dx12/dx12_pipeline.cpp`.
- Verificacion: `cs_hash = 0x0` reducido a `0 / 3 897` (-100%), 31 PSOs promovidos automáticamente (`cs_prom = 31`), y los equivalentes a ambos PSOs objetivo (`cs=0x11c64ee22502cfb4` y `0xe96c16fd2db199cc`) ejecutaron `405/405` + `227/227` = 100% real (`fb=false`).
- Invariante anti-regresion: Mantener promoción general `VS-only → cs_6_6` al usarse en `Dispatch()` sin introducir listas de hashes hardcodeados.

### [#24] Stall de 27.7-30+ s en Gate 1 DEBUG=1 sobre lib_mtx_ con Mega-Shaders cs_6_6

- ID: #24
- Fecha: 2026-12-16
- Categoria: Ronda 2d Integrada (`v0.11-dx12 / R2d`)
- Commit: No registrado
- Sintoma: Tras poblar en disco mega-shaders `cs_6_6` (`522 KB–1.03 MB`) durante Gate 2, la corrida siguiente de Gate 1 `DEBUG=1` sufría bloqueos de 27.7–30+ s en el hilo ejecutor.
- Causa raiz y descartes: `process_job()` invocaba `LoadComputePipeline`/`CreateComputePipelineState` especulativos manteniendo bloqueado `lib_mtx_` durante decenas de segundos bajo `D3D12SDKLayers`, bloqueando `resolve_graphics_pso()` en el hilo ejecutor.
- Solucion: Omitir prebuild especulativo en `process_job()` cuando `debug_layer_enabled` está activo o el DXIL es `>= 256 KB`, y usar `std::try_to_lock` sobre `lib_mtx_` en el hilo ejecutor (`!allow_cold_compile`).
- Archivos afectados: `src/gpu_dx12/dx12_pipeline.cpp`.
- Verificacion: Gate 1 `DEBUG=1` final (90.68 s): `OK (0x00000000)`, `f=3 360`, 61.9 FPS (`max=62.0`), Bink2 4K 15.0 s, 0 `[D3D12-DEBUG][ERROR]`, 0 `[D3D12-DEBUG][WARNING]`, 0 DRED, `InvDesc = 0`, `VRAM = 1 697 MB`.
- Invariante anti-regresion: Nunca retener `lib_mtx_` en precompilaciones especulativas bloqueando al hilo ejecutor (`try_to_lock` obligatorio en ruta caliente).

### [#25] Ceguera Inter-Etapa (Depth/GBuf0/SceneColor/Post0) y Aislamiento de Causa Raíz de Pantalla Negra 3D

- ID: #25
- Fecha: 2026-12-16
- Categoria: Ronda 2d Integrada (`v0.11-dx12 / R2d`)
- Commit: No registrado
- Sintoma: En R2c, `GBuf0` (`0x1f52d30000`) quedó expulsado del tope `cap=16` de `rt_samples` y no había visibilidad en vivo ni readback de `ExecuteIndirect` para determinar en qué etapa nacían o morían los píxeles 3D.
- Causa raiz y descartes: Faltaba inspección post-productor de las 4 etapas críticas (`Depth`, `GBuf0`/`GBuf1`, `SceneColor`, `Post0`) y readback de los buffers `ExecuteIndirect`. Al habilitarlos en R2d, se probó con evidencia dura que los píxeles 3D nunca llegan a nacer (`non_clear_pct = 0.00%`, `min=0, max=0, nan=0, inf=0` desde Etapa 1 `Depth` y Etapa 2 `GBuf0`), aislando dos bloqueos exactos para Ronda 2e: (1) en `125/128` probes de `ExecuteIndirect` (`84/96` en `GBuf0` con `gpu_count=1` y `32/32` en `Depth`), `arg_dwords` llega con `ThreadGroupCountX = 0` (`[0,0,0,0]`/`[0,1,1,0]`); y (2) 88 `DISPATCH_MESH` directos reales en `GBuf0` + 8 `DRAW`/`DRAW_INDEXED` directos reales en `SceneColor` tampoco rasterizaron píxeles (sospecha activa en ABI/prólogo Mesh `s[12..14]` y root args).
- Solucion: Nuevo módulo `dx12_stage_inspector.{h,cpp}` (`F3` modos `0..6`, `F4` / `MENDOZA_STAGE_PROBE=1`, 0 overhead en `F3=0`, copia `DEPTH` `R32G8X24_TYPELESS` + SRV `R32_FLOAT_X8X24_TYPELESS` `PlaneSlice=0`, remapeos Reverse-Z/Reinhard ×4/NaN-magenta y métricas en HUD ImGui), `dx12_render_pass_graph.{h,cpp}` ampliado (`rt_samples 16 → 32` con prioridad estructural + 128 `indirect_probes` con detección estricta MRT `num_rtvs >= 2`) y `kMaxOpsPerCmdList = 32768u`.
- Archivos afectados: `src/gpu_dx12/dx12_stage_inspector.{h,cpp}`, `src/gpu_dx12/dx12_render_pass_graph.{h,cpp}`, `src/gpu_dx12/dx12_cmdlist_record.h`, `src/gpu_dx12/dx12_cmdlist_draw.{h,cpp}`, `src/gpu_dx12/dx12_bink_overlay.cpp`, `src/gpu_dx12/dx12_guest_blit.cpp`, `CMakeLists.txt`.
- Verificacion: Stage Inspector `DEBUG=1` (17.65 s): 0 `[D3D12-DEBUG][ERROR]` (`stage_probe_debug_f45.json`); Gate 2 `DEBUG=0` (`f=4840`): `rt_samples = 32` (incl. `GBuf0`/`GBuf1`/`Depth`/`SceneColor`/`Post0`/`present_src_va`), `ops_trunc = 0`, `stage_quad_2x2.png` + 5 PNGs + `stage_probe_f4840.json` + 128 `indirect_probes` archivados en `.agent_bridge/r2d_v011/`.
- Invariante anti-regresion: Mantener 0 overhead en `Dx12StageInspector` cuando `F3 == 0 (NORMAL)` sin probe activo, restaurar siempre la barrera previa tras cada copia de inspección, usar estrictamente `DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS` (`PlaneSlice=0`) para el SRV de `DEPTH` `fmt=19`, y conservar `rt_samples >= 32` con prioridad estructural.

### [#26] Corrección de ABI D3D12.X (Frentes 0/1/2), Prólogo CS Branchless, ABI por Etapa y Atasco del Pool Frío DXC

- ID: #26
- Fecha: 2026-12-16
- Categoria: Ronda 2e (`v0.11-dx12 / R2e`)
- Commit: No registrado
- Sintoma: En R2d, las 5 etapas (`Depth`, `GBuf0`, `GBuf1`, `SceneColor`, `Post0`) salían en `non_clear_pct = 0.00%`, `ExecuteIndirect` recibía `arg_dwords = [0,0,0,0]`/`[0,1,1,0]` en `125/128` probes, los viewports podían llegar con `MaxDepth = 0`, los `RootSignature` D3D12.X desalineaban offsets SGPR entre etapas y el cambio global de `kLifterAbiHash` invalidaba los `VS/PS/GS` calientes (provocando pantalla verde temporal `RGB(0,207,0)` por fallback PS `#3357`).
- Causa raiz y descartes:
  - Frente 0: `MemQueryCache` no se invalidaba al mapear nuevas regiones (`g_map_epoch`), `RSSetViewports` dejaba pasar `MaxDepth <= MinDepth`, `cmd_record_set_root_signature` no limpiaba `cs_consts`/`gfx_consts` y el cálculo de SGPRs asignaba 2 SGPRs a `DESCRIPTOR_TABLE` en vez de 1 y usaba base fija 0 en lugar de la ABI Scarlett por etapa (`VS/PS -> s[8..]`, `MS -> s[16..]`, `CS -> s[4..]` con tablas o `s[0..]` sin tablas). Descartado: trampa Reverse-Z `LESS` en los draws directos de `GBuf0`/`SceneColor` (`DepthEnable=FALSE`, `CullMode=NONE`, `DepthClipEnable=FALSE`).
  - Frente 1: `hlsl_emitter_mesh.cpp` sobrescribía `s[12..14]` (corrompiendo user SGPRs) en lugar de poblar `v[5] = sv_gid.x << 7` y `s[3] = ((sv_gidx >> 6) & 0xF) << 24`; en `hlsl_emitter.cpp`, el `switch` de 28 casos para `TGID` dinámico inflaba el IR CS.
  - Frente 2: `CmdSig` tipo 105 (Scarlett Dispatch) no se mapeaba a `IndirectExecKind::Dispatch`, faltaba sumar `op.indirect_exec_off` al `arg_off` y `ExecuteIndirect` con `D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT` inline caía a CPU.
  - Bloqueo restante confirmado en 2.ª corrida Gate 2 (`f=4948`): Al estrenar ABI frío solo para `MS` (`0x4D330009`, 20 en disco vs 217 previos) y `CS` (`0x4D33000A`, 14 en disco vs 432 previos), `kMegaStageBytesThreshold = 32768u` dio `mega_iso = 0` y dejó entrar a los 4 workers fríos DXC (`#2..#5`) simultáneamente a shaders con HLSL `>= 320 KB` que se serializaron en `g_giant_shader_mtx` (ej. `ms_6_6_43aa516d34d0b81e` `726 KB` tardó `~166 s`). Entre `f=5400` y `f=6300` (>2 min) el pool quedó clavado en `dxil_ok=283` (`n=12`), derrumbando `DISPATCH` real de 87.50% a 10.85% (537 CS únicos en fallback) y `DISPATCH_MESH` directo a `0/24` (2 MS en fallback), impidiendo evaluar el efecto completo de Frentes 0/1/2 sobre `Depth`/`GBuf0`.
- Solucion: `g_map_epoch`/`notify_mem_mapped()`, layout SGPR D3D12.X por etapa + `viewport` sanitizado + `CmdSig T105 -> Dispatch` + `indirect_exec_off` + `get_or_create_native_cmd_sig_with_consts_locked`, prólogo MS `v[5]/s[3]`, prólogo CS `TGID` branchless y ABI por etapa `kLifterAbiHashVsPsGs=0x4D330008u` / `Ms=0x4D330009u` / `Cs=0x4D33000Au`.
- Archivos afectados: `src/os_vfs/mem_query_cache.h`, `src/os_vfs/memory_emulation.cpp`, `src/gpu_dx12/dx12_dxgi_x.cpp`, `src/gpu_dx12/dx12_com_wrappers.h`, `src/gpu_dx12/dx12_objects_x.cpp`, `src/gpu_dx12/dx12_cmdlist_record.{h,cpp}`, `src/gpu_dx12/dx12_cmdlist_draw.{h,cpp}`, `src/gpu_dx12/dx12_render_pass_graph.cpp`, `src/shader_dxil/hlsl_emitter_mesh.cpp`, `src/shader_dxil/hlsl_emitter.cpp`, `src/shader_dxil/dxil_compiler.{h,cpp}`, `src/gpu_dx12/dx12_pipeline.cpp`.
- Verificacion: `mendoza_dxil_microtest` 4/4 PASS (`abi=0x4D33000A`, `CS=4 140 B`); Gate 1 `DEBUG=1` (90.55 s): `OK (0x00000000)`, 61.9 FPS, Bink2 4K 15.0 s, 0 `[D3D12-DEBUG][ERROR]`, 0 DRED, `InvDesc=0`, `Seeded=404`, `VRAM=1 741 MB` (35 warnings `id=971` por primera carga `4D33000A` en `PipelineLibrary`); Gate 2 `DEBUG=0` (360.75 s): `OK (0x00000000)`, 0 errores, `rtv_cap=0`, `dsv_cap=0`, `ops_trunc=0`, `InvDesc=0`, `VRAM=4 714 MB`, `Private RAM=10 439.7 MB`, `Seeded=407`, fondo verde `RGB(0,207,0)` = 0.00%, `stage_probe_f4948.json` y `render_pass_graph_f4948.json` archivados en `.agent_bridge/r2e_v011/`.
- Invariante anti-regresion: Preservar ABI por etapa (`VS/PS/GS` en `0x4D330008` sin invalidar caché caliente al editar solo `CS` o `MS`), layout D3D12.X (`DESCRIPTOR_TABLE=1` SGPR, `CBV/SRV/UAV=2` SGPRs, offsets `VS/PS s[8]`, `MS s[16]`, `CS s[4]/s[0]`), prólogo CS branchless y aislamiento real de shaders pesados/gigantes para que los workers fríos DXC nunca bloqueen el drenado de `CS`/`MS` ligeros.

### [#27] DepthEnable=FALSE Global en 0x4005D800, GPU Hang en ExecuteIndirect y Crash 0xC0000005 en slot70+0x293

- ID: #27
- Fecha: 2026-12-16 – 2026-12-17
- Categoria: Ronda 3 (`v0.11-dx12 / R3`)
- Commit: No registrado
- Sintoma: En R2e, el 100% de los blobs Scarlett `0x4005D800` dejaban `DepthEnable=FALSE`/`DepthWriteMask=ZERO` impidiendo cualquier escritura de profundidad; el pool frío DXC se bloqueaba en `g_giant_shader_mtx` (`kMegaStageBytesThreshold=32768u` daba `mega_iso=0`); al avanzar con 100% de shaders reales, `ExecuteIndirect` disparaba `DXGI_ERROR_DEVICE_HUNG` en `BreadcrumbNode[4..6]` y `com_is_mem_readable` sufría `0xC0000005` en `guest_device_slot70+0x293`.
- Causa raiz y descartes:
  - `dx12_pipeline.cpp` nunca extraía `DB_DEPTH_CONTROL` para blobs `0x4005D800` (offset `+0x44` verificado por contraste binario entre PSOs Depth-only, UI sin DSV y `GBuf0` MRT) y `kMegaStageBytesThreshold = 32768u` dejaba pasar shaders con HLSL `>= 320 KB` a los workers normales.
  - `Dx12CommandExecutor` enviaba argumentos indirectos GPU sin sanitizar: `op=202` (`cs=0x8EC352344AB45E4C`) recibió `ThreadGroupCount=(65537,65537,74105)` y `op=46` (`ik=1` `Draw`, aislado con `[TEMP-DIAG-IND6]` y retirado limpio) recibió `raw=[65537,65537,0,0]` (`VertexCountPerInstance/InstanceCount`), causando TDR de GPU; además un shader Compute usaba barrera sin `GroupMemoryBarrier()`.
  - `com_is_mem_readable` leía memoria guest volátil sin protección SEH exacta.
  - Descartado: 2 `.dxil` viejos `ms_6_6_*_4d330009.dxil` (eliminados), `prewarm_fonts_if_needed()` y `blk11a40_guard` (0 crashes `0xC0000374`).
- Solucion: Extracción determinista de `DB_DEPTH_CONTROL` (`+0x44`) con clave anti-stale en `ID3D12PipelineLibrary1`, `kMegaStageBytesThreshold = 4096u` + carril gigante dedicado; sanitizador GPU-side `kIndirectSanitizerHlsl` cubriendo `Dispatch`/`Draw`/`DrawIndexed`/`DispatchMesh` (`g_mode==0..3`) y `GroupMemoryBarrier()`; `seh_probe_read_exact`; protección `WAIT_TIMEOUT` en `Dx12Swapchain`; y filtro MRT en `dx12_stage_inspector.cpp`.
- Archivos afectados: `src/gpu_dx12/dx12_pipeline.{h,cpp}`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `src/gpu_dx12/dx12_cmdlist_draw.{h,cpp}`, `src/shader_dxil/hlsl_emitter.cpp`, `src/gpu_dx12/dx12_dxgi_x.cpp`, `src/gpu_dx12/dx12_swapchain.{h,cpp}`, `src/gpu_dx12/dx12_stage_inspector.cpp`.
- Verificacion: 0 `DEVICE_HUNG`, 0 `0xC0000005` y 0 `0xC0000374` en Gate 2A (901.13 s) y Gate 2B.2 (1780.63 s); en `f=5399` (`render_pass_graph_f5399.json`), `DB_DEPTH_CONTROL` activó `depth_enable=True` en `261/262` ops sobre `0x1eb1bd0000` (147 con `depth_write=True`), `DISPATCH` Compute real alcanzó 96.73% (`829/857`) y `DRAW`/`DRAW_INDEXED` real 99.1% (`108/109`).
- Invariante anti-regresion: Mantener los 3 ABIs por etapa (`0x4D330008`/`0x4D330009`/`0x4D33000A`), clave `DB_DEPTH_CONTROL` en `PipelineLibrary`, sanitizador GPU-side `ExecuteIndirect` para todos los `g_mode`, `seh_probe_read_exact` y `kMegaStageBytesThreshold = 4096u`.

### [#28] Precompilador Offline isa_cache/, Aceleración DXC (select()/Load4), Prelaunch PS1 y Popup Vice City

- ID: #28
- Fecha: 2026-12-16 – 2026-12-17
- Categoria: Ronda 3 (`v0.11-dx12 / R3`)
- Commit: No registrado
- Sintoma: Los mega-shaders RDNA2 tardaban hasta 643.5 s en DXC en frío (por explosión de ternarios `? :` con cortocircuito en HLSL 2021 y doble validación `dxil.dll`), bloqueando el arranque del mundo 3D; durante `ModeA`, el audio de cinemática fugaba `~2.44 s` antes del telón, `WorkingSetSize` activaba falsamente el freno `ram_hard` y al salir del primer telón el juego podía volver a bloquear en los frames `1..14`.
- Causa raiz y descartes: `hlsl_emitter.cpp`/`hlsl_emitter_mesh.cpp` emitían miles de ternarios `? :` y validaciones por DWORD que disparaban los pases `Dxil Erase Dead Region` (82.2%) y `ViewID` (92.4%) en DXC, agravado por doble `validator->Validate()` en `dxil_compiler.cpp`; el hilo de audio arrancaba `SPATIAL::AUDIBLE_START` durante la carga post-onboarding antes de llegar a `PresentX` / `ModeA ENTER`; y `query_process_memory_mb` tomaba `max(PrivateUsage, WorkingSetSize)` (inflado por archivos mapeados del juego).
- Solucion: Caché inmutable `isa_cache/` + biblioteca `mendoza_shader_dxil` + ejecutable `mendoza_shader_precompile.exe` (protocolo `PRECOMPILE_START/STEP/DONE`, cap `giant_slots <= 6`, alias `VS`); consola roja/Vice City `tools/Mendoza_GTAVI_Prelaunch.ps1` + `Jugar_Mendoza_GTAVI.bat` + disparo en `src/launcher/launcher_main.cpp` (omitido con `MENDOZA_SKIP_PRELAUNCH=1`); optimización DXC `select()` branchless + `Load4`/`Store4` + firma única; Popup Vice City 2 modos con fuentes TrueType pre-baked, silencio preventivo post-onboarding y transición directa a solo popup flotante (Modo B) tras el primer `ModeA`; y guard RAM sobre `PrivateUsage` + guardado periódico de `dx12_pipeline_library.bin`.
- Archivos afectados: `src/shader_dxil/isa_cache.{h,cpp}`, `CMakeLists.txt`, `tools/shader_precompile_main.cpp`, `tools/Mendoza_GTAVI_Prelaunch.ps1`, `Jugar_Mendoza_GTAVI.bat`, `src/launcher/launcher_main.cpp`, `src/shader_dxil/hlsl_emitter.cpp`, `src/shader_dxil/hlsl_emitter_mesh.cpp`, `src/shader_dxil/dxil_compiler.cpp`, `src/shader_dxil/dxil_translator.cpp`, `src/gpu_dx12/dx12_precompile_ui.{h,cpp}`, `src/gpu_dx12/dx12_bink_overlay.{h,cpp}`, `src/audio/xaudio2_shim.{h,cpp}`, `src/os_vfs/xgameruntime_shim.{h,cpp}`, `src/gpu_dx12/dx12_pipeline.cpp`.
- Verificacion: `mendoza_dxil_microtest.exe` 4/4 PASS; mega-`CS` `155.4 KB` bajó a 24.66 s; `Mendoza_GTAVI_Prelaunch.ps1` cerró `1683/1683` (154 nuevos en 675.46 s, 0 fallos; en caliente 0.14 s); Gate 2A capturó 13 PNGs Modo A (`0.0% -> 57.2%`) y Modo B `[EN VIVO]`; Gate 2B.2 drenó `ModeA` `246/246` (`dxil=0`, `pending=0`, 0 fuga de audio previa, `dx12_pipeline_library.bin = 131.0 MB`, `isa_cache = 1751`, `shader_cache = 6047`) y alcanzó `[StageInspector] PROBE DONE frame=5399` (`stage2_gbuf0.png` = 80.00% sobre `0x1c5a2a0000`, `nan=0`, `error_count=0`, `VRAM=4883 MB`, `Private final=11179.6 MB`); Gate 1 `DEBUG=1` (91.23 s): 0 errores y 0 warnings D3D12, 0 DRED, `InvDesc=0`, 61.9–62.0 FPS, Bink2 4K `~15.0 s`, 0 disparos de `ModeA`/mute.
- Invariante anti-regresion: Preservar `isa_cache/` independiente del ABI, `MENDOZA_SKIP_PRELAUNCH=1` para Gate 1, silencio preventivo solo tras `has_post_onboarding_gamesave()` (nunca en Bink2 4K/Onboarding), transición directa a solo popup Modo B tras el primer `ModeA` y 0 sondas `[TEMP-DIAG-*]` en `src/`.

### [#29] Corrupción de Glifos (Layout == 0x100u), Techo 128 MB PipelineLibrary, Prewarm 0 y Pico RAM 16 373 MB

- ID: #29
- Fecha: 2026-12-18
- Categoria: Ronda 3b (`v0.11-dx12 / R3b`)
- Commit: No registrado
- Sintoma: En la primera corrida Gate 2 de R3b:
  - (1) Los glifos de UI y subtítulos salían corruptos (`subtitle_check` `frames_overlapped = 2`).
  - (2) `dx12_pipeline_library.bin` dejaba de guardarse en silencio al pasar de 128 MB (127.93 MB).
  - (3) `trigger_proactive_prewarm_from_manifest()` encolaba 0 PSOs post-Bink2.
  - (4) Las variantes gigantes en paralelo llevaban la RAM privada a 16 373 MB (al límite de 16 384 MB).
- Causa raiz y descartes:
  - (1) `dx12_resource_tracker.cpp` / `dx12_detile.cpp` trataban texturas lineales Scarlett (`Layout == 0x100u`) como tiled y no propagaban `last_cpu_row_pitch` (`src_row_pitch`) al shader detile.
  - (2) `dx12_pipeline_cache.cpp` (`load_pipeline_library` y `save_pipeline_library`) imponía un límite duro silencioso de 128 MB.
  - (3) `trigger_proactive_prewarm_from_manifest()` saltaba todos los PSOs con `rec.dxil_ready == true` aunque les faltara su variante nativa (`compute_pso` / `gfx_variants`).
  - (4) `can_take_variants_now()` dejaba hasta 4 variantes gigantes simultáneas con `ram_hard = 15 360 MB`.
- Solucion: Layout lineal `Layout == 0x100u` + `src_row_pitch` (`kDetileShaderAbiVersion = 2u`) y sidecar `isa_<stage>_<hash16>.fattr` sin tocar `src/shader_dxil/`; `OMSetBlendFactor`/`OMSetStencilRef` con restauración y `kMaxDispatchGroupsAxis = 4096u`; techo 512 MB con `warn`; prewarm de variantes nativas faltantes de `rec.dxil_ready` y cap de variantes gigantes `<= 2u` (`1u` para DXIL `>= 1 MB`, `ram_hard = 13 312 MB`, `ram_soft_ok = 11 264 MB`); decodificación `DST_SEL_*`/`Shader4ComponentMapping`.
- Archivos afectados: `src/gpu_dx12/dx12_resource_tracker.{h,cpp}`, `src/gpu_dx12/dx12_detile.{h,cpp}`, `src/gpu_dx12/dx12_detile_shader.h`, `src/gpu_dx12/dx12_fetch_attrs_io.h`, `src/gpu_dx12/dx12_cmdlist_draw.cpp`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `src/gpu_dx12/dx12_pipeline.cpp`, `src/gpu_dx12/dx12_slot70.{h,cpp}`.
- Verificacion: `build-relwithdebinfo` 0 errores, `mendoza_dxil_microtest.exe` 4/4 PASS; Gate 2 caliente (210.87 s, `OK 0x00000000`, `f=4080`, 62.0 FPS, 0 errores): `subtitle_check` `present = true, frames_overlapped = 0`, prewarm proactivo encoló +192 variantes nativas en 2 tandas (`cs=140/gfx=52` y `cs=184/gfx=8`), `dx12_pipeline_library.bin` creció y persistió a 150.9 MB (154 516 KB, 290 stores), pico RAM privada bajó de 16 373 MB → 9 823.1 MB (-6.4 GB), `VRAM_total = 1 793 MB`, `Loading mute ON` con 0 fugas en Mode A (`151/257` al corte de 210 s). Pendiente con `ANTIGRAVITY`: causa raíz de 3 defectos visuales UI residuales (iconos negros, párrafo `f3240` ausente y rectángulo negro inferior izquierdo) con evidencia primaria en `.agent_bridge/r3b_v011/evidencia_ui/`.
- Invariante anti-regresion: Mantener `Layout == 0x100u` como lineal + `kDetileShaderAbiVersion >= 2u`, techo 512 MB en `PipelineLibrary` con `warn`, prewarm de variantes nativas de `rec.dxil_ready`, cap `1u` para variantes DXIL `>= 1 MB` y 0 ediciones en `src/shader_dxil/` durante R3b.

### [#30] Blindaje A8_UNORM (_A8B1), Colores Originales (_TYPELESS), Ventana 4. BRILLO y SW_4KB_S v8 / xg_xs.dll

- ID: #30
- Fecha: 2026-12-18
- Categoria: Ronda 3b Parte 2 (`v0.11-dx12 / R3b`)
- Commit: No registrado
- Sintoma: En Onboarding (`f=2520..3240`):
  - (1) El párrafo completo de ADVERTENCIA SOBRE FOTOSENSIBILIDAD / AVISOS LEGALES desaparecía (RT `A8_UNORM` quedaba en 0).
  - (2) Los fondos y pantallas de calibración perdían los colores Vice City originales y faltaba la ventana 4. BRILLO.
  - (3) El swizzle `SW_4KB_S` en `dx12_detile_shader.h` y `xg_get_texel_element_offset_bytes()` desalineaba `bpe=2/4` y aplicaba doble detiling sobre copias de `xg_copy_into_subresource()`.
- Causa raiz y descartes:
  - (1) RDNA2 enruta `A8_UNORM` (`COLOR_8 + SWAP_ALT_REV`) al canal 0 (`COLOR`) y bit `RED` de `CB_TARGET_MASK`, dejando inerte la ecuación `ALPHA` (`SrcBlendAlpha=ZERO, DestBlendAlpha=ONE`), que es la única evaluada por DX12 PC en `A8_UNORM`.
  - (2) Los RTs/SRVs `UNORM`/`UNORM_SRGB` (`R8G8B8A8`, `B8G8R8A8`, `BC1/2/3/7`) no se promovían a `*_TYPELESS` y las vistas RTV/SRV no preservaban el formato solicitado.
  - (3) `register_untracked_texture()` no reemplazaba VAs recicladas de UI cuando `guest_res != nullptr` (bloqueando 4. BRILLO), y `write_srv()` / `flush_dirty_sw4kbs_locked()` no cubrían `Texture1D`/`Texture3D`.
  - (4) `SW_4KB_S` invertía bits 6/7 en `bpe=2/4` y `xg_copy_into_subresource()` dejaba activo `kDx12ResFlagTiledSw4kbS` tras copiar datos lineales.
- Solucion: Traducción general `COLOR -> ALPHA` + `D3D12_COLOR_WRITE_ENABLE_ALPHA` + tag anti-stale `_A8B1`; promoción `_TYPELESS`; `is_compatible_typeless_view()` y `Texture1D`/`Texture3D`; `resolve_rtv_view_format()`, `aux_stride_fmt & 0xFFFFu`, `frame_stencil_cleared_dsvs_` y soporte `Texture1D`; reciclaje de VAs untracked no `RT|DS|Buffer`; `SW_4KB_S v8` (`kDetileShaderAbiVersion = 8u`) y su inverso + limpieza de flag tiled en `dx12_stubs.cpp`.
- Archivos afectados: `src/gpu_dx12/dx12_pipeline_cache.cpp`, `src/gpu_dx12/dx12_memory.cpp`, `src/gpu_dx12/dx12_descriptors.cpp`, `src/gpu_dx12/dx12_cmdlist_draw.{h,cpp}`, `src/gpu_dx12/dx12_resource_tracker.cpp`, `src/gpu_dx12/dx12_slot70.cpp`, `src/gpu_dx12/dx12_detile_shader.h`, `src/gpu_dx12/dx12_stubs.cpp`.
- Verificacion: `build-relwithdebinfo` 0 errores, `mendoza_dxil_microtest.exe` 4/4 PASS (0 cambios nuevos en `src/shader_dxil/`), 0 sondas `[TEMP-DIAG-*]` en `src/`. Corrida Onboarding `SW_4KB_S v8` hasta `f=3240` (82.52 s, `exit=0x00000000`, 61.9 FPS, `error_count=0`, `VRAM=1 766.0 MB`, `Private RAM=9 885.8 MB`): párrafo ADVERTENCIA SOBRE FOTOSENSIBILIDAD 100% legible, colores Vice City, ventana 4. BRILLO, pantalla ¿TERMINAR CON LA CONFIGURACIÓN? (flamenco/piscina) e iconos de mando (`A`/`B`/`L`/Menú) restaurados y archivados en `.agent_bridge/r3b_v011/final/`. Pendiente transferido a auditoría `ANTIGRAVITY` por orden del usuario: rayas verticales sutiles en fondos (`f=2520/2880/3240`), flechas `</>` recortadas (`64×64 R16_UNORM`) + 3 iconos pequeños en `f=3240`, relleno blanco del botón seleccionado en AVISOS LEGALES, aliasing `2560×1440` (`rfmt=95 -> vfmt=77`) y ejecución de cierre Bloque 3 (Prelaunch, Gate 2A `ModeA EXIT`, Gate 2B `f >= 4500`, Gate 1 `DEBUG=1`).
- Invariante anti-regresion: Preservar `COLOR -> ALPHA` + `ALPHA` write mask + sufijo `_A8B1` para RTs `A8_UNORM`, promoción `_TYPELESS` en `UNORM`/`SRGB` sin romper compatibilidad de vistas, `kDetileShaderAbiVersion >= 8u` sincronizado entre `dx12_detile_shader.h` y `dx12_stubs.cpp`, y 0 sondas `[TEMP-DIAG-*]` en `src/`.

### [#31] Blindaje TEXTURE1D->TEXTURE2D / TEXTURE3D->null, VAs Solapadas, D3D12_CLEAR_VALUE y Guarda DEBUG=1 Prewarm

- ID: #31
- Fecha: 2026-12-18
- Categoria: Ronda 3b Cierre Definitivo (`v0.11-dx12 / R3b`)
- Commit: No registrado
- Sintoma: En la auditoría adversarial de R3b Parte 2 y en la validación de Gate 1 `DEBUG=1`:
  - (1) Exponer SRVs `D3D12_SRV_DIMENSION_TEXTURE1D` (21 texturas UI `W×1`) y `TEXTURE3D` (11 LUTs `17×17×17`) contra `Texture2D<float4>` en `hlsl_emitter.cpp` violaba D3D12 en `DEBUG=1`.
  - (2) 4. BRILLO sufría `srv_fmt_mismatch` por VAs recicladas/solapadas de familias incompatibles (`BC6H->BC3`, `BC3->BC1`) con riesgo de `OBJECT_DELETED_WHILE_STILL_IN_USE` al retirar recursos en vuelo.
  - (3) `dx12_memory.cpp` emitía 141 warnings `id=820/821` en Gate 1 `DEBUG=1` por omitir `pOptimizedClearValue` en RTs `_TYPELESS` y DSVs.
  - (4) `trigger_proactive_prewarm_from_manifest()` encolaba 192 variantes nativas (`141 CS + 51 GFX`) al terminar Bink2 bajo `DEBUG=1`, reteniendo `lib_mtx_` por 12.9 s (`f=1898`), disparando 574 fallbacks y rompiendo temporalmente las pantallas post-Bink2 (`f=1895` verde, `f=1980` sin fondo/letras).
- Causa raiz y descartes:
  - (1) `hlsl_emitter.cpp:161-174` (bloqueado en R3b) solo declara `Texture2D<float4>` en `ResourceDescriptorHeap[]`.
  - (2) `register_untracked_texture()` y `dx12_slot70.cpp` no detectaban rangos solapados ni incompatibilidad de familia DXGI en VAs recicladas.
  - (3) `create_default_resource()` no asignaba `D3D12_CLEAR_VALUE` para `R8G8B8A8_TYPELESS`/`B8G8R8A8_TYPELESS` ni para `ALLOW_DEPTH_STENCIL`.
  - (4) `trigger_proactive_prewarm_from_manifest()` carecía de la guarda `debug_layer_enabled` ya presente en `process_job()`.
  - Descartes: en Bloque 1.3 (`bpe=2`, tope 1 intento), el dump 8 192 B de `0x1A45B2B000` resultó ser ruido `64×64 R16_UNORM` y las capturas finales (`f=1980/2340/2520/2700`) confirmaron que las flechas `<` / `>` ya se ven centradas y nítidas sin tocar `bpe=16`; `dx12_memory.cpp` quedó descartado como causa del daño visual en `f=1895/1980` (era el stall de prewarm bajo `DEBUG=1`).
- Solucion: Promoción `TEXTURE1D (W×1) -> D3D12_RESOURCE_DIMENSION_TEXTURE2D` + `SRV_DIMENSION_TEXTURE2D` y `TEXTURE3D -> null SRV`; detección de rangos solapados no `RT|DS|Buffer` con retiro estricto vía `enqueue_deferred_native_release()` (`kDeferredRetireLatencyFrames = 4ULL`) y `dxgi_format_family` / `try_replace_incompatible_texture_va()`; `D3D12_CLEAR_VALUE` para RTs `_TYPELESS` y DSVs; y guarda `if (Dx12ContextManager::instance().ctx().debug_layer_enabled) return 0u;` en `trigger_proactive_prewarm_from_manifest()`. 0 ediciones nuevas en `src/shader_dxil/`.
- Archivos afectados: `src/gpu_dx12/dx12_slot70.cpp`, `src/gpu_dx12/dx12_descriptors.cpp`, `src/gpu_dx12/dx12_cmdlist_draw.cpp`, `src/gpu_dx12/dx12_resource_tracker.cpp`, `src/gpu_dx12/dx12_memory.cpp`, `src/gpu_dx12/dx12_pipeline.cpp`.
- Verificacion:
  - `build-relwithdebinfo`: 0 errores; `mendoza_dxil_microtest.exe`: 4/4 PASS (ABIs `0x4D330008`/`0x4D330009`/`0x4D33000A` intactos); 0 `[TEMP-DIAG-*]` en `src/`, 0 `tmp_*`.
  - Prelaunch (`Mendoza_GTAVI_Prelaunch.ps1`): `1874/1874`, 0 fallos, 0.17 s (`.agent_bridge/r3b_v011/final/prelaunch_final.log`).
  - Gate 2A (`--onboarding-to-world --subtitles --timeout 450`): `OK (0x00000000)`, 450.56 s, `f=4320`, 62.0 FPS, `error_count=0`, `device_lost=0`, `subtitle_check: present=true, frames_overlapped=0`, `VRAM=1 900.0 MB`, `Private RAM=11 227.6 MB`, `ModeA` `170/208` (`dxil=0`), `dx12_pipeline_library.bin = 245.3 MB`.
  - Gate 2B caliente (`--onboarding-to-world --subtitles --timeout 450`): `OK (0x00000000)`, 451.10 s, `ModeA EXIT` limpio en `f=4222` (`elapsed=257.6 s`, `drained=206`, `pending=0 (cold=0 cache=0 var=0)`, `timed_out=0`), `ModeA audio unmuted immediately`, `[AudioTelemetry]` post-Mode A activo (`aud=144000`, `pk=0.007`, `acp(sub=108)`, `xapu(enq=4318 deq=4310)`, `xma_nz=71/350`), alcanzó `f=6600` (`> 4500`) con `f=4440 -> 16.1 FPS`, `f=4500 -> 31.9 FPS`, `f=6600 -> 31.9 FPS` (vs línea base 0.6 FPS / 371 pendientes / 51 469 fallbacks), `dxil_ok=1768`, `dx12_pso=1259`, `device_lost=0`, `error_count=0`, `subtitle_check: present=true, frames_overlapped=0`, `dx12_pipeline_library.bin = 282.2 MB`, `VRAM=4 075.0 MB <= 7 054 MB`, `Private RAM=15 280.0 MB <= 16 384 MB`.
  - Gate 1 `DEBUG=1` final (`MENDOZA_SKIP_PRELAUNCH=1`, `--press-a --timeout 90`): `OK (0x00000000)`, 90.74 s, `f=3180`, 62.2 FPS (`avg_last5=62.04`, `max=63.4`), 0 `[D3D12-DEBUG][ERROR]`, 0 `[D3D12-DEBUG][WARNING]`, 0 `OBJECT_DELETED_WHILE_STILL_IN_USE`, 0 `InvDesc`, 0 `DRED`/PageFault, 0 `ModeA`/mute, `video_rendering_verified=true` (Bink2 4K 14.8 s, audio `pk=0.299`), `VRAM=1 855.0 MB`, `Private RAM=8 312.3 MB`; capturas `f=1980/2340/2520` verificadas visualmente limpias.
- Invariante anti-regresion: Mantener `TEXTURE1D (W×1)` como `TEXTURE2D` y `TEXTURE3D` en null SRV hasta que `hlsl_emitter.cpp` soporte `Texture3D<float4>` en Ronda 4; retirar todo `ID3D12Resource*` reemplazado únicamente vía `enqueue_deferred_native_release()` (`kDeferredRetireLatencyFrames >= 4ULL`); conservar `D3D12_CLEAR_VALUE` en RTs `_TYPELESS` y DSVs; y nunca ejecutar `trigger_proactive_prewarm_from_manifest()` con `debug_layer_enabled == true`.

### [#32] Workers PSO Estrangulados, 4 Oleadas ModeA, Pantalla Negra, Brújula Negra (tr=0) y Popup Compacto

- ID: #32
- Fecha: 2026-12-20
- Categoria: Ronda 3c (`v0.11-dx12 / R3c`)
- Commit: No registrado
- Sintoma: En la prueba manual en vivo tras R3b:
  - (1) Los workers de compilación PSO quedaban estrangulados a 1 gigante / 1 mega / 2–4 ligeros bajo el uso base 3D (`11.5–15.2 GB`), `dx12_pipeline_library.bin` se serializaba 15 veces durante `ModeA` bloqueando `lib_mtx_` y `--bake-pso` era un stub vacío.
  - (2) `ModeA` re-entraba en 4 oleadas bloqueantes (18m 43s totales en `f=5651/5652/5655/5662`) y silenciaba el audio repetidamente.
  - (3) La pantalla de carga en `ModeA` salía negra al sobrescribir `last_valid_loading_guest_va_` con el primer RT 3D negro.
  - (4) La brújula de HUD Dinámico salía negra y los fondos UI mostraban rayas verticales `lag=128/256/512 px`.
  - (5) El popup Vice City resultaba demasiado grande en pantalla.
- Causa raiz y descartes:
  - `dx12_pipeline.cpp` usaba umbrales `ram_soft_ok=11 264 MB`/`ram_hard=13 312 MB`, `eff_lim=1u` para megas, guardado cada 25 s dentro de `ModeA`, `kMaxProactiveVariants=192u` y carecía de guarda `device_lost_count() > 0u` tras `DEVICE_REMOVED`; `dx12_pipeline_cache.cpp` imponía techo 512 MB sin telemetría `lib_miss`; y `tools/shader_precompile_main.cpp` no instanciaba un dispositivo DX12 headless para poblar `cache/dx12_pipeline_library.bin`.
  - `dx12_bink_overlay.cpp` permitía re-entrar a `ModeA` mientras `world3d_frames_seen_ < 60` y capturaba `last_valid_loading_guest_va_` sin filtrar draws 3D (`dx12_draws >= 500u`) ni conservar una copia GPU dedicada.
  - Con pasada determinista única `[TEMP-DIAG-UI4]` (`f=2450 BASE23` vs `f=2516 HUD25`, retirada al 100%), se comprobó que la brújula (`va=0x1CD2A2A000`, `BC3_UNORM`) quedaba sin registrar (`tr=0`) porque una textura untracked previa invadía su página 4 KiB; las rayas verticales se acotaron al pixel shader `ps=0x8A9328353D388E99` (`pso=0x6EEC6A480BC68FEB`), diferido a Ronda 4 por candado anti-edición en `src/shader_dxil/`.
  - Hallazgo residual documentado: en la segunda corrida caliente de `mendoza_shader_precompile --bake-pso`, `ID3D12PipelineLibrary1::LoadPipeline()` para Mesh Shaders (`MS` vía `D3D12_PIPELINE_STATE_STREAM_DESC`) devolvió `E_INVALIDARG (0x80070057)` en el driver NVIDIA pese a estar almacenados en la librería (aun con `std::memset` a cero en `MeshPsoStream`); en runtime, la librería sí cargó (328.1 MB, `lib_hit=541..733`) reduciendo `ModeA` a 36.1 s.
- Solucion: Módulo compartido `src/gpu_dx12/dx12_pso_shared.h` (Root Signature SM 6.6, sanitizadores, `MeshPsoStream` zero-init, claves `make_lib_key_w`/`_A8B1`/`RECTLIST` y `kMaxPipelineLibraryBytes=2048 MB`); workers `10/4/2` bajo cap RAM, fin de guardado periódico en `ModeA`, `kMaxProactiveVariants=4096u`, guarda `device_lost_count() > 0u` y telemetría `lib_miss`; horneador DX12 headless `--bake-pso` y `-BakePso` por defecto; candado strict ONE-SHOT `mode_a_completed_` + snapshot GPU dedicada `kLoadingSnapshotSrvSlot=6` + guardia `dx12_draws >= 500u`; fix 4.1 de recorte de tail 4 KiB y registro perezoso `Slot70`; y escalado proporcional -27% del popup Vice City. 0 ediciones en `src/shader_dxil/`.
- Archivos afectados: `src/gpu_dx12/dx12_pso_shared.h`, `src/gpu_dx12/dx12_pipeline.{h,cpp}`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `src/gpu_dx12/dx12_queue_fence_x.cpp`, `tools/shader_precompile_main.cpp`, `CMakeLists.txt`, `tools/Mendoza_GTAVI_Prelaunch.ps1`, `Jugar_Mendoza_GTAVI.bat`, `src/launcher/launcher_main.cpp`, `src/gpu_dx12/dx12_bink_overlay.{h,cpp}`, `src/gpu_dx12/dx12_guest_blit.cpp`, `src/gpu_dx12/dx12_resource_tracker.cpp`, `src/gpu_dx12/dx12_slot70.cpp`, `src/gpu_dx12/dx12_precompile_ui.cpp`.
- Verificacion:
  - `build-relwithdebinfo`: 0 errores; `mendoza_dxil_microtest.exe`: 4/4 PASS (ABIs `0x4D330008`/`0x4D330009`/`0x4D33000A` intactos); 0 `[TEMP-DIAG-*]` y 0 `tmp_*` en `src/`.
  - Prelaunch `-BakePso` en frío (`.agent_bridge/r3c_v011/prelaunch_bakepso_cold.log`): `EXIT=0`, `2056/2056` DXIL (111 nuevos, 160.19 s) + `2224/2224` PSOs horneados (0 fallos) -> `cache/dx12_pipeline_library.bin = 303.6 MB`.
  - Gate 2A (`.agent_bridge/r3c_v011/gate2a_runtime.log` + `cold_progress/`): `OK (0x00000000)`, 451.43 s, `f=6282`, `ModeA_ENTER=1` / `ModeA_EXIT=1` (194.2 s en `f=4408`, `drained=258`, `pending=0`), `MUTE_ON=1`/`MUTE_OFF=1` (0 re-muteos), `lib_hit=733`, pantalla de carga 100% visible (0% negra) y popup compacto verificados en `cold_progress_001..004.png`, `VRAM=5 236 MB <= 7 054 MB`, `Private RAM=16 279 MB <= 16 384 MB`.
  - Gate 2B caliente (`.agent_bridge/r3c_v011/gate2b_runtime.log`): `OK (0x00000000)`, 260.92 s, `f=5244` (`> 4500`), `ModeA_ENTER=1` / `ModeA_EXIT=1` en 36.1 s (`259/260` en `< 15 s`, `drained=260`, `pending=0`, 0 re-muteos, audio vivo `pk=0.234..0.269`), `dx12_pipeline_library.bin = 320.5 MB`, `lib_hit=541`, `VRAM=4 923 MB <= 7 054 MB` (pico transitorio `Private RAM=16 703.7 MB` en carga 3D `t=228s`, estabilizado en `16 385.8..16 529.5 MB`; en `f=5244` `DEVICE_REMOVED 0x887A0001` de Ronda 4 con solo 1 aviso `0x887A0005` gracias a la guarda en workers).
  - Gate 1 `DEBUG=1` final (`.agent_bridge/r3c_v011/gate1_runtime.log`): `OK (0x00000000)`, 91.17 s, `f=2760`, 62.1 FPS (`max=63.2`), 0 `[D3D12-DEBUG][ERROR]`, 0 `[D3D12-DEBUG][WARNING]`, 0 DRED, `device_lost=0`, `InvDesc=0`, `lib_hit=19`, `lib_miss=0`, `fb=0` (`37 230/37 230` draws reales), Bink2 4K 15.0 s, 0 `ModeA`/mute, `VRAM=2 134 MB`, `Private RAM=8 456.1 MB`.
- Invariante anti-regresion: Mantener `src/gpu_dx12/dx12_pso_shared.h` como única fuente de verdad entre runtime y `--bake-pso`, candado strict ONE-SHOT `mode_a_completed_` (`<= 1` `ModeA` por sesión), snapshot GPU dedicada `kLoadingSnapshotSrvSlot=6` protegida por `dx12_draws < 500u`, guarda `device_lost_count() > 0u` en workers PSO, y 0 sondas `[TEMP-DIAG-*]` en `src/`.

### [#33] Spam Rojo y Bloqueo Win32 ante DEVICE_REMOVED, Pantalla Gris sin Spinner y Fixes H1/H2/H3

- ID: #33
- Fecha: 2026-12-20
- Categoria: Ronda 3c.1 (`v0.11-dx12 / R3c.1`)
- Commit: No registrado
- Sintoma: En la prueba manual en vivo tras R3c y su auditoría adversarial:
  - (1) Ante `DXGI_ERROR_DEVICE_REMOVED (0x887A0001)` en 3D, `dump_dred_report()`, `Dx12Swapchain` y `launcher_main.cpp` inundaban la consola en bucle infinito mientras las esperas bloqueantes congelaban clics/cierre Win32.
  - (2) Tras confirmar Términos del Servicio, el juego mostraba una pantalla gris plana `#20202C` sin spinner (`f=4500..6120`) y `ModeA` disparaba tarde sobre el primer frame 3D negro.
  - (3) `-BakePso` caliente fallaba `ID3D12PipelineLibrary1::LoadPipeline()` con `E_INVALIDARG (0x80070057)` en Mesh Shaders (H1) y dejaba `lib_miss` altos.
  - (4) `dx12_precompile_ui.cpp` dibujaba subtítulo a `15.5f` en fuente bloqueada a `12.0f` (H2).
  - (5) Los flushes periódicos cada 300 frames / post-Bink2 y umbrales de workers empujaban la RAM privada de Gate 2B por encima del techo 16 384 MB (16 703.7 MB, H3).
- Causa raiz y descartes:
  - `Dx12ContextManager::dump_dred_report()` carecía de guarda one-shot; `Dx12Swapchain::end_frame_and_present()` no marcaba `valid_ = false` tras `DEVICE_REMOVED`/`RESET`/`UINT64_MAX`; `Dx12CommandExecutor` seguía enviando listas tras `device_lost_count() > 0u`; `render_and_present()` y esperas de fence no bombeaban `PeekMessageW`/`DispatchMessageW` en el hilo dueño del HWND; y `launcher_main.cpp` imprimía bloques de 18 líneas por cada First-Chance repetida.
  - En `dx12_bink_overlay.cpp`, `snap.pending_total < kModeABurstThreshold` se evaluaba antes de `trigger_proactive_prewarm_from_manifest()`, y durante caché caliente (`ModeA` sin pendientes) el guest RT plano `#20202C` quedaba expuesto sin spinner hasta entrar a 3D. Además se confirmó en `gate2b_mendoza_runtime.log` que el Bink2 `2560x1440` (`bnk=0x1C36C50800`, `hdr=0x44452`, `fnum=0`) se registra después de entrar a 3D (`t=206s`), descartando que sea el arte de la pantalla de carga pre-3D.
  - En H1 (`MS LoadPipeline 0x80070057`), `MeshPsoStream` y las claves de `PipelineLibrary` tenían divergencias de estructura/canonicalización y faltaba deduplicación Compute (`CS2`) y sello rápido `cache/dx12_pipeline_library.stamp`.
  - En H3, `dx12_pipeline.cpp` disparaba `async_flush_requested_` cada 300 frames / post-Bink2 / `dirty >= 64` y mantenía `kRamSoftCapMb`/`kRamHardCapMb` demasiado altos junto a buffers `cs_dxil` retenidos tras crear `compute_pso`.
- Solucion:
  - Bloque 1: `dump_dred_report()` one-shot + rate-limit `on_debug_message()` tras 64 errores; `valid_ = false` ante `DEVICE_REMOVED`/`RESET`/`UINT64_MAX` + bombeo Win32 `MsgWaitForMultipleObjects`/`PeekMessageW`; corte temprano en `execute_guest_command_lists()` si `device_lost_count() > 0u`; y rate-limit First-Chance `<= 2` por `(code, addr)`.
  - Bloque 2 + H2: Helper `draw_loading_backdrop_and_spinner()` con telón Vice City, fuente `12.0f` (H2) y spinner animado (`sp_r = 22.0f`, degradado `#FF2E97 -> #00F0FF`), activado tanto en `ModeA` como de forma continua durante la carga gris post-Términos (`!st.bink_active && !st.in_3d_world && loading_screen_frames_seen_ >= 3u && st.dx12_draws <= 20u`) hasta entrar al mundo 3D; prewarm antes de umbral en `ModeA` y guardia anti-negro en snapshot.
  - Bloque 3 (H1): `MeshPsoStream` (`M5`) + `CanonicalRtSignature` + paridad `PS = nullptr` + clave Compute deduplicada `CS2` + pre-promoción `VS->CS` + sello rápido `cache/dx12_pipeline_library.stamp`.
  - Bloque 4 (H3): Eliminados flushes cada 300 frames / post-Bink2 / `dirty >= 64` (guardado solo en `ModeA EXIT` y `shutdown()` con `out.shrink_to_fit()`), umbrales `kRamSoftCapMb = 13312u` / `kRamHardCapMb = 14336u`, pausa de `worker_loop()` ante `device_lost_count() > 0u` y liberación de `cs_dxil` al materializar `compute_pso`. 0 ediciones nuevas en `src/shader_dxil/`.
- Archivos afectados: `src/gpu_dx12/dx12_context.{h,cpp}`, `src/gpu_dx12/dx12_swapchain.{h,cpp}`, `src/gpu_dx12/dx12_cmdlist_draw.cpp`, `src/gpu_dx12/dx12_bink_overlay.{h,cpp}`, `src/launcher/launcher_main.cpp`, `src/gpu_dx12/dx12_precompile_ui.{h,cpp}`, `src/gpu_dx12/dx12_guest_blit.cpp`, `src/gpu_dx12/dx12_pso_shared.h`, `src/gpu_dx12/dx12_pipeline.cpp`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `tools/shader_precompile_main.cpp`.
- Verificacion:
  - `build-relwithdebinfo`: 0 errores; `mendoza_dxil_microtest.exe`: 4/4 PASS (ABIs `0x4D330008`/`0x4D330009`/`0x4D33000A` intactos); 0 `[TEMP-DIAG-*]` y 0 `tmp_*` en `src/`.
  - Prelaunch `-BakePso` caliente (`.agent_bridge/r3c1_v011/prelaunch_bakepso_warm.log`): 0.26 s totales (0.01 s PSOs), `1826/1826` hits (100%, 0 FAIL, 0 MS FAIL) y `2415/2415` DXIL hits (348.2 MB).
  - Gate 2B caliente final (`.agent_bridge/r3c1_v011/gate2b_mendoza_runtime.log` + `gate2b_captures/`): `OK (0x00000000)`, 210.98 s, `f=7020` (37.3 FPS finales), pantalla Vice City + spinner continuo en `f=4500..6240` desapareciendo al entrar a 3D (`f=6295`, `draws=2312`, confirmado por el usuario con audio inicial del mundo), `ModeA ENTER=0 / EXIT=0` (caché caliente), `SavedLib=0`, `lib_hit=1294->1358` con solo `+4 lib_miss` al entrar a 3D (`f=6300`), `Private RAM pico = 14 958.4 MB <= 16 384 MB`, `VRAM total pico = 4 907.0 MB <= 7 054 MB`, y 1 solo reporte DRED ante `0x887A0001` en `f=6311` (`error_count=3`, 0 spam rojo ni bloqueo Win32).
  - Gate 1 `DEBUG=1` final (`.agent_bridge/r3c1_v011/gate1_mendoza_runtime.log`): `OK (0x00000000)`, 90.62 s, `f=2700`, 62.1 FPS (`avg_last5=61.98`, `max=62.2`), 0 `[D3D12-DEBUG][ERROR]`, 0 `[D3D12-DEBUG][CORRUPTION]`, 0 `[D3D12-DEBUG][WARNING]`, 0 DRED, `device_lost=0`, `InvDesc=0`, `ModeA=0`, `lib_hit=19`, `lib_miss=0`, `fb=0` (`34 026/34 026` draws reales), Bink2 4K 15.0 s (`video_rendering_verified=true`, audio `pk=0.299`), `VRAM=1 981.0 MB`, `Private RAM=8 760.4 MB`.
- Invariante anti-regresion: Conservar `dump_dred_report()` one-shot, `valid_ = false` + bombeo Win32 ante `DEVICE_REMOVED`, telón Vice City + spinner animado (`12.0f`) durante la carga pre-3D hasta `in_3d_world`, paridad de claves `G4`/`M5`/`CS2` + sello `dx12_pipeline_library.stamp` entre runtime y `--bake-pso`, guardado de `PipelineLibrary` restringido a `ModeA EXIT` / `shutdown()`, y `kRamSoftCapMb=13312` / `kRamHardCapMb=14336`.

### [#34] Guardado Atómico, Cierre Ordenado, Watchdog Adaptativo y Fixes Lifter/DX12/VFS/Bink2 (ABI 0x4D33000B)

- ID: #34
- Fecha: No registrada
- Categoria: `v0.12-dx12 / Fase 1` (`MENDOZA_FORCE_3D_VIS` y cierre Hard-Stop)
- Commit: `97e5814`
- Sintoma: En la transición a `v0.12-dx12`:
  - (1) El guardado de `dx12_pipeline_library.bin`/`.abi`/`.stamp` y los cierres automatizados podían interrumpir compilaciones activas o dejar archivos parciales.
  - (2) La auditoría 3D (`--audit-3d`) detectó fallbacks en Mesh Shaders clave y defectos del lifter RDNA2→DXIL (`V_MBCNT_LO/HI`, `S_BITCMP0/1`, `S_CMPK_*`, `V_CMPX_*`/`EXEC`, presupuesto LDS de Mesh, `MeshAllocReq`, `ps_v2_pos_fixed_pt`, 3.ª coord `MIMG` / `Img3dSrv` / `Img2dArraySrv`).
  - (3) El runtime presentaba `ID3D12DeviceX` slot 71 sin ruta, `Dx12CopySkip` (`src_fmt=19 -> dst_fmt=39`), `BCPack mode=6` (`lighting.ttpf`) sin trazabilidad de cabecera, y destello verde transitorio post-Rockstar.
  - (4) `StageInspector` requería `max_mrt_count >= 3` para `GBuf0` y disparo automático `MENDOZA_FORCE_3D_VIS` al entrar a `in_3d_world`.
- Causa raiz y descartes:
  - El lifter carecía de semántica exacta en `MbcntLo`/`MbcntHi`/`ExecFromMask64` (usando `sv_gidx & 63u` sin `WaveGetLaneIndex`), operadores `S_CMPK_*`, selección de palabra alta/baja en `S_BITCMP0/1_B64` y predicado `IrRegFile::EXEC` en `V_CMPX_*` para proteger exports de etapa `Mesh` (`if (_exec != 0u)`).
  - La ruta `src_fmt=19 -> dst_fmt=39` fallaba como `COPY_TEXTURE_REGION` incompatible y requería pase GPU de copia de plano depth (`depth_plane_copy.hlsl`).
  - `BCPack mode=6` (`lighting.ttpf`, `hdr=0xFABC3131_783A3AFA`) es BC6H HDR y se difirió explícitamente a Fase 2 con log único y zero-fill seguro.
  - Descarte / hallazgo abierto post-Fase 1 (no parchado por Hard-Stop): en la corrida mundo 3D persiste `DEVICE_REMOVED reason=0x887A0001` en `f=4906` (`trigger=wait_slot_completed_max`, `target=5263`, `last_pso=0x4A444A01A5C399FD`, `last_op_kind=3`, `DRED PageFault VA=0x0`), seguido de `persist=458752/458752` y `shutdown_mode="forced"` tras `[Mendoza] Graceful shutdown triggered`.
- Solucion:
  - Bloque 1 (Atomicidad + Graceful Shutdown + Watchdog Adaptativo): `atomic_write_file_w` con `CreateFileW` + `FlushFileBuffers` + `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`; cierre ordenado fuera de `DllMain` (`WM_CLOSE` + `Local\MendozaGracefulShutdown_<pid>` + heartbeat `logs/watchdog_heartbeat.json` + espera 15 000 ms); Watchdog Adaptativo en `tools/run_test.py`.
  - Bloque 2 (Lifter + DX12/VFS/Bink2 + Microtests): fixes de `V_MBCNT_LO/HI`, `S_BITCMP0/1`, `S_CMPK_*`, `V_CMPX_*`/`EXEC` con `if (_exec != 0u)`, Mesh 128 hilos (`<= 30 720 B`), `MeshAllocReq` `0x7FFu`, `ps_v2_pos_fixed_pt`, 3.ª coord `MIMG` + `Img3dSrv`/`Img2dArraySrv`; `ID3D12DeviceX` slot 71, pase GPU `depth_plane_copy.hlsl` `19->39`, `post_bink4k_black_hold_frames_ = 3u`, log único `BCPack mode=6`, ajustes de pipeline/cache/swapchain/descriptors y 4 microtests nuevos.
  - Bloque 3 (`StageInspector`): `max_mrt_count >= 3` para `GBuf0` y disparo `MENDOZA_FORCE_3D_VIS` al entrar a `in_3d_world`.
  - Bloque 4 (ABI + Rehorneado): bump único global de ABI a `0x4D33000Bu` y rehorneado limpio desde cero conservando `isa_cache/`.
- Archivos afectados: `src/gpu_dx12/dx12_pso_shared.h`, `src/launcher/launcher_main.cpp`, `tools/run_test.py`, `src/shader_dxil/{dxil_compiler.h,hlsl_emitter.cpp,hlsl_emitter_mesh.cpp,isa_cache.cpp,rdna2_ir.h,rdna2_ir.cpp,rdna2/rdna2_decoder.cpp}`, `src/gpu_dx12/dx12_device_x.cpp`, `src/gpu_dx12/dx12_cmdlist_draw.{h,cpp}`, `src/gpu_dx12/dx12_bink_overlay.{h,cpp}`, `src/os_vfs/dstorage_shim.cpp`, `src/gpu_dx12/dx12_cmdlist_record.{h,cpp}`, `src/gpu_dx12/dx12_descriptors.{h,cpp}`, `src/gpu_dx12/dx12_slot70.cpp`, `src/gpu_dx12/dx12_swapchain.cpp`, `src/gpu_dx12/dx12_pipeline.cpp`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `tools/shader_precompile_main.cpp`, `tools/dxil_microtest.cpp`, `src/gpu_dx12/dx12_stage_inspector.{h,cpp}`.
- Verificacion:
  - `build-relwithdebinfo`: 0 errores y despliegue en raíz; `mendoza_dxil_microtest.exe`: 100% PASS (8/8 + 4 fallbacks); 0 `[TEMP-DIAG-*]` en `src/`; 0 `tmp_*` en raíz; 0 `.tmp*` en `cache/`.
  - `--audit-3d` (`.agent_bridge/fase1_v012/audit_3d_before.txt`, `audit_3d_after.txt`): los 4 MS clave en `fb_total=0` y `ms_thr=128 verts=128 prims=256`.
  - Prelaunch `-BakePso` frío y caliente (`.agent_bridge/fase1_v012/prelaunch_cold_bakepso.log`, `prelaunch_warm_bakepso.log`): frío `PRECOMPILE_DONE|2420|0|0|4039.26` y `PRECOMPILE_PSO_DONE|1836|0|0|1935.88|262.9` (0 FAIL, 0 MS FAIL); caliente `PRECOMPILE_DONE|0|2420|0|0.20` y `PRECOMPILE_PSO_DONE|0|1836|0|0.01|262.9` (100% hits, `.abi=4d33000b`).
  - Corrida mundo 3D (`.agent_bridge/fase1_v012/world3d_run/`): `run_status=TIMEOUT`, `exit=0x00000000`, `duration=796.57s`, `extensions_used=4`, `effective_timeout_sec=780.0s`, `frame=16798..16800`, `Private RAM pico = 15 580.7 MB <= 16 384 MB`, `VRAM total pico = 5 388.0 MB <= 7 054 MB`, `ModeA` one-shot completado en `f=4144` (107.7 s, `drained=230`), `ID3D12DeviceX slot 71 -> S_OK`, 0 `Dx12CopySkip 19->39` (quedaron 12 `src_fmt=3 -> dst_fmt=78`), `BCPack mode=6 hdr=0xFABC3131_783A3AFA`, `MENDOZA_FORCE_3D_VIS` activado (`11:20:16.272`), `subtitle_check: present=true, frames_overlapped=0`. Hallazgos abiertos: `DEVICE_REMOVED 0x887A0001` en `f=4906` (`last_pso=0x4A444A01A5C399FD`, `last_op_kind=3`, `DRED PageFault VA=0x0`), sin `stage_probe_*.json` / `stage1_depth.png`, 3 `Dx12ClrDrop` (`DSV dim=1 fmt=55`, `RTV dim=3 fmt=115`), `persist=458752/458752` y `shutdown_mode="forced"` tras `Graceful shutdown triggered`.
  - Gate 1 `DEBUG=1` (`.agent_bridge/fase1_v012/gate1_debug/`): `OK (0x00000000)`, `duration=96.25s`, `shutdown_mode="graceful"` (`Graceful shutdown triggered` → `Goodbye.` en 3.98 s), `frame=2700` (61.8 FPS, 61.9 en `f=2760`), 0 `[D3D12-DEBUG][ERROR]`, 0 `[D3D12-DEBUG][CORRUPTION]`, 0 warnings en ejecución (67 avisos `Live Object`/`Live Producer` exclusivamente al terminar proceso: `Process is terminating. Using simple reporting.`), 0 DRED, `device_lost=0`, `InvDesc=0`, `fb=0` (32 622/32 622 draws reales), `lib_hit=19`, `lib_miss=0`, Bink2 4K 14.99 s (`11:34:12.537 -> 11:34:27.527`, pico 62.8 FPS), audio intacto (`SPATIAL::AUDIBLE_START`, `sa pk=0.299`), 0 destello verde post-Rockstar (`verify_frame_001950.png` inspeccionado visualmente: negro puro con HUD; `verify_frame_001980.png`: INTERFAZ DE NAVEGACIÓN limpia), `Private RAM pico = 8 462.6 MB`, `VRAM total pico = 1 847.0 MB` (`Dx12M2 peak=396 MB`).
- Invariante anti-regresion: Mantener `atomic_write_file_w` en artefactos de caché, cierre ordenado fuera de `DllMain` (`WM_CLOSE` + evento `Local\MendozaGracefulShutdown_<pid>`), Watchdog Adaptativo en `tools/run_test.py`, `sv_gidx & 63u` en `MbcntLo`/`MbcntHi`/`ExecFromMask64`, guarda `if (_exec != 0u)` para exports de etapa `Mesh`, presupuesto LDS Mesh `<= 30 720 B`, ABI unificado `0x4D33000Bu`, y `post_bink4k_black_hold_frames_ = 3u`.

### [#35] Higiene de Cierre, Watchdog, Diagnóstico 3D y Fix DEVICE_REMOVED 0x887A0001 (is_compatible_typeless_view)

- ID: #35
- Fecha: No registrada
- Categoria: `v0.12-dx12 / FASE 2` (sonda `[TEMP-DIAG-SVPOS]` retirada)
- Commit: `97e5814`
- Sintoma:
  - (1) Deadlock de `Dx12PipelineManager::worker_loop()` al perder GPU (`device_lost > 0`) bloqueando `shutdown()` (`shutdown_mode="forced"`).
  - (2) Watchdog Adaptativo otorgando 4 prórrogas (796.57 s) con `device_lost == 2` y frames zombi (`dx12_draws=0`).
  - (3) 67 warnings `Live Object`/`Live Producer` al salir en Gate 1 `DEBUG=1`.
  - (4) Spam `[VFS] GetFileAttributesW failed (err=0x2)` en sondeos `.graceful_shutdown`/`.watchdog_capture_req`.
  - (5) `?` en título ImGui por em-dash UTF-8 `—`.
  - (6) `DEVICE_REMOVED 0x887A0001` (`DXGI_ERROR_INVALID_CALL`) en `f=4723/4906` con `Depth`/`GBuf0` negros (`stage_probe_f4706`: `depth/gbuf0/gbuf1/scenecolor = 0.00%`).
  - (7) `-BakePso` caliente de cierre con 14 PSO `FAIL` (`hr=0x80070057`, `kind=3` MS/GFX).
- Causa raiz y descartes:
  - (1)–(2) `worker_loop()` no comprobaba `stop_workers_` antes de `Sleep`/`sleep_for`; `tools/run_test.py` prorrogaba sin exigir avance real (`completed_pso`/`dxil_ok`) y sin abortar ante `device_lost > 0`.
  - (3)–(5) `perform_graceful_shutdown_and_exit()` no invocaba `shutdown_gpu_resources()` ni `Dx12ContextManager::shutdown()`; el sondeo VFS pasaba por `Hooked_GetFileAttributesW`; `dx12_guest_blit.cpp:300` usaba em-dash UTF-8 fuera de ASCII ImGui.
  - (6) Causa raíz primaria de `0x887A0001`: `CreateShaderResourceView` con `BC1_UNORM (0x47)` sobre recurso `R32_TYPELESS (0x27)` (`[D3D12-DEBUG][ERROR] id=28`, `f=4723`); `is_compatible_typeless_view()` aceptaba combinaciones no compatibles. Descartes: no fue `DEVICE_HUNG (0x887A0006)` ni `PageFault VA=0x0` (`DRED` vacío con `DebugLayer=OFF`); no fue `ClearRtv id=538` (corregido aparte y revalidado); `indirect_ngg_draw_compat` extendido a `DispatchMesh Z==0` no eliminó el `0x887A0001` por sí solo.
  - (7) Los 14 PSO `FAIL` (`hr=0x80070057`) corresponden a `kind=3` (MS/GFX) con `nrtv=1/7` (`rtv0=0`), `StorePipeline failed`; no bloquean la pasada caliente (0 DXIL nuevos, 0 PSO nuevos).
  - Hallazgo Fase 3 (`[TEMP-DIAG-SVPOS]`, `src/shader_dxil/` congelado): los `MESH` (`PSO 0xB119F949C9590779` `ms=0xA6414260C617ABB6`, `PSO 0xF86F9838DA7C1501` `ms=0xCBA23436222D89A8`, `n=11`, `fb=0`) emiten primitivas al clipper (`CI=81152`, `CP=75264`), pero `PSI=0`, `de=0 dw=0`, `c0..c15=0x00000000` y `cbv/srv=0x11E00000` (dummy); `dxc -dumpbin` confirma `dx.op.setMeshOutputCounts`, `dx.op.storeVertexOutput.f32` (`SV_Position` `outputSigId=0`), `cbufferLoadLegacy` y `rawBufferLoad`. Los `DRAW`/`DRAW_IDX` sí rasterizan (`PSI=83025920`/`33177600`); el pase depth (`op=28`, `PSO 0x0513DBA1D262303A`) tiene `de=0 dw=0 se=1 CI=1 CP=1 PSI=0`.
- Solucion:
  - `worker_loop()` comprueba `stop_workers_` antes de `Sleep`/`sleep_for`; `shutdown_dx12_present_pipeline_unlocked()` / `shutdown_gpu_resources_from_present()` / guard atómico en `begin_gpu_shutdown()`.
  - Watchdog Adaptativo en `tools/run_test.py`: `device_lost_abort`, exigencia de avance real de compilación, cierre ordenado y guardado atómico.
  - `perform_graceful_shutdown_and_exit()` invoca `shutdown_gpu_resources()` + `Dx12ContextManager::shutdown()`, título Win32 `[GPU DEVICE_REMOVED 0x%08X]` y sondeo VFS crudo `raw_get_file_attributes_w()`; `shutdown_gpu_resources()` limpia `Dx12StageInspector` + `Dx12RenderPassGraph`; ASCII `-` en `dx12_guest_blit.cpp:300` y separadores ASCII + estado abortado en `dx12_precompile_ui.cpp`.
  - `indirect_ngg_draw_compat` para `DispatchMesh Z==0`; DRED 1.2 AutoBreadcrumbs/PageFault + `SetName`; `recent_ops_`, log `FAILED(close_hr)`, `ScopedGameWatchdogHold`, desvío `Load*Pipeline` bajo `DebugLayer=ON` y fallback `DispatchMesh Z==0`.
  - `is_compatible_typeless_view()`: validación de los 22 formatos `*_TYPELESS` con `default: return false;` -> `default_concrete_for_typeless(res_fmt)` y log acotado `s_mismatch_logs < 16u`.
  - Sonda temporal `[TEMP-DIAG-SVPOS]` (con `D3D12_QUERY_TYPE_PIPELINE_STATISTICS` y fallback automático) retirada al 100% (0 coincidencias `TEMP-DIAG|svpos_diag` en `src/`).
- Archivos afectados: `src/gpu_dx12/dx12_pipeline.cpp`, `tools/run_test.py`, `src/gpu_dx12/dx12_bink_overlay.cpp`, `src/gpu_dx12/d3d12_device_dx12.cpp`, `src/os_vfs/virtual_fs.{h,cpp}`, `src/gpu_dx12/dx12_guest_blit.cpp`, `src/gpu_dx12/dx12_precompile_ui.cpp`, `src/gpu_dx12/dx12_cmdlist_record.cpp`, `src/gpu_dx12/dx12_context.cpp`, `src/gpu_dx12/dx12_cmdlist_draw.cpp`, `src/gpu_dx12/dx12_descriptors.cpp`.
- Verificacion:
  - `build-relwithdebinfo`: 0 errores en todos los targets; `mendoza_gtavi.dll` desplegado en raíz (`15:20:00`, `3 423 232 B`).
  - `mendoza_dxil_microtest.exe`: 100% PASS (8/8 + 4 fallbacks, `abi=0x4D33000B`).
  - Gate 1 `MENDOZA_DX12_DEBUG=1` (`.agent_bridge/fase2_v012/gate1_debug/`): `OK (0x00000000)`, 112.05 s, `shutdown_mode="graceful"`, `f=3300` (62.1 FPS), `ERROR=0/CORRUPTION=0/WARNING=0/LIVE_OBJECT=0`, `VFS_SENTINEL=0`, `DRED=0`, `device_lost=0`, `InvDesc=0`, Bink2 4K 15.00 s, `AUDIBLE_START`, `RAM=8 468.7 MB`, `VRAM=1 979.0 MB`.
  - `DebugLayer=ON` 3D post-fix `id=28` (`.agent_bridge/fase2_v012/debug3d_probe/after_fix_id28/`): `f=4556`, `dx12_draws=1970..4497`, `device_lost=0`, 0 errores/`DEVICE_REMOVED`, 0 corrupción; `Private RAM pico=13 595.8 MB`, `VRAM=5 873.0 MB`.
  - Corrida mundo 3D (`.agent_bridge/fase2_v012/world3d_run/`): `f=5098`, `w3d_f=241`, `device_lost=0`, `VRAM pico=6 012.0 MB`, `Private RAM pico=16 436.5 MB` (+52.5 MB sobre presupuesto, documentado), `shutdown_mode="forced"` con `--graceful-sec 25`. `stage_probe_f4706.json`: `depth` (`0x1eb1bd0000`, `writes=88`, `real_pct=100%`), `gbuf0` (`0x1f52d30000`, `writes=5`), `gbuf1` (`0x1f51e30000`, `writes=5`), `scenecolor` (`0x1f64670000`, `writes=1`) en `non_clear_pct=0%`; `post0` (`0x1f99610000`, `writes=1`) 50.625%.
  - Sonda `[TEMP-DIAG-SVPOS]` (`.agent_bridge/fase2_v012/svpos_probe.txt`): 51 líneas, `ops=134`, `mrt=128`, `dsv_only=6`, `batches=6`, `stats1=0`; corrida `early_stop_matched`, `exit=0x00000000`, 115.13 s, `f=4758`, `dx12_draws=3265`, `in_3d_world=true`, `device_lost=0`, `VRAM=4 456.0 MB`, `RAM=13 966.4 MB`.
  - Prelaunch `-BakePso` caliente (`.agent_bridge/fase2_v012/prelaunch_warm_bakepso.log`): `PRECOMPILE_START|2765|2765|0`, `PRECOMPILE_DONE|0|2765|0|11.09` (0 DXIL nuevos, 0.25 s en ejecución directa previa); `PRECOMPILE_PSO_START|1966|1952|14`, `PRECOMPILE_PSO_DONE|0|1952|14|10.56|286.3` (0 PSO nuevos, 14 FAIL persistentes `hr=0x80070057` `kind=3` MS/GFX). `cache/dx12_pipeline_library.bin` `300 242 026 B` (~286.3 MiB), `.abi = 4d33000b`.
  - Limpieza: 0 `[TEMP-DIAG-*]` en `src/`, 0 `tmp_*` en raíz, 0 `.tmp*` en `cache/`; 0 ediciones de Fase 2 en `src/shader_dxil/` (mtime máximo `09:45:40`, ABI `0x4D33000Bu` intacto; los 7 archivos modificados en `git status` son de Fase 1).
- Invariante anti-regresion: Mantener `stop_workers_` en ambos guards de `worker_loop()`, `device_lost_abort` y exigencia de avance real de compilación en el Watchdog Adaptativo, cierre ordenado fuera de `DllMain` con `shutdown_gpu_resources()` + `Dx12ContextManager::shutdown()`, `raw_get_file_attributes_w()` en sondeos centinela, ASCII puro en textos ImGui, `is_compatible_typeless_view()` con `default: return false;` y fallback `default_concrete_for_typeless()`, y 0 referencias `[TEMP-DIAG-*]` en `src/`.

### [#36] Espejo MS+PS, Dictamen 2560x1440 (PSI=0 -> Fase 4), Claves _S<hash>, Gates DXC y Blindaje del Telón

- ID: #36
- Fecha: No registrada
- Categoria: `v0.12-dx12 / FASE 3`
- Commit: `97e5814`
- Sintoma:
  - (1) `resolve_op_roots()` dejaba `s[8..15]` en cero para `DispatchMesh` aunque los Pixel Shaders leen `s[8..15]`.
  - (2) 14 FAIL en `-BakePso` y 32 `StorePipeline failed hr=0x80070057` en runtime + 18 `WARNING id=971/972` en Gate 1 `DEBUG=1` por colisiones de clave sin `BlendState` y fallbacks `FB_*` guardados/cargados con clave de librería.
  - (3) `world3d_run` tardaba en cerrar por workers DXC fríos (`shutdown_mode="forced"`).
  - (4) Riesgo de reaparición del telón `MENDOZA | GTA VI` tras la primera transición.
- Causa raiz y descartes:
  - `src/gpu_dx12/dx12_cmdlist_draw.cpp:resolve_op_roots()` copiaba `op.consts[0..15]` solo a `s[16..31]` para `is_mesh_op` (el MS lee `s[16..31]`, pero el PS lee `s[8..15]`). Tras aplicar el espejo `MS+PS` (518 MS ISA auditados, `VIOLATION_FILES=0`) y el fix `w2/w3` en `dx12_slot70.cpp`, la sonda `[TEMP-DIAG-2560]` (`.agent_bridge/fase3_v012/probe_2560_analysis.txt`) demostró que `DRAW`/`DRAW_IDX` rasterizan (`PSI=5 529 600` y 32), mientras los Mesh Shaders tienen `CP > 0 -> PSI = 0` por bugs en `src/shader_dxil/` congelado (`storePrimitiveOutput=0` en `ms_6_6_6d890a6c3aa63e75_4d33000b.dxil` y `v_cmpx_gt_i32_e32` en `hlsl_emitter_mesh.cpp` → Fase 4). Hipótesis descartada: que `w2/w3` causara `CP=0` en `0x7C94D6DA808DA1E9` / `0x6F1748A4FF91F37A` (se mantuvieron en `CP=0`).
  - Las claves `G4`/`G4R2`/`M5` en `ID3D12PipelineLibrary1` colisionaban porque no incluían `BlendState` + `DepthStencilState` sanitizados (`0x80070057` / `WARNING id=972`), y los fallbacks `FB_GFX`/`FB_MS`/`FB_CS` pasaban clave de librería con `allow_store=false` (`WARNING id=971`).
  - Los workers DXC fríos carecían de throttle por presión de RAM privada (`>14500`/`>15600 MB`) y `shutdown()` esperaba demasiado por compilaciones frías descartables.
- Solucion:
  - Bloque 1: espejo `MS+PS` (`s[8..15]` + `s[16..31]`) en `dx12_cmdlist_draw.cpp`, fix `w2/w3` en `resolve_guest_desc32_inplace`; sonda `[TEMP-DIAG-2560]` / `Probe2560` retirada al 100% (0 coincidencias en `src/`).
  - Bloque 2: `compute_pso_state_key_h()`, `apply_state_key_suffix()` con `BlendState`+`DepthStencilState` sanitizados y `.stamp v=2`; claves `_S<hash>`, fallbacks `FB_*` con `std::wstring{}`, `allow_store`, auto-recompactación `E_INVALIDARG`; `record_runtime_pso_variant()`, Candado 2; `--bake-pso` con `_S<hash>`, `runtime_pso_variants.bin`, `.stamp v=2`.
  - Bloque 3: gates DXC frío (`>14500`/`>15600 MB`), `cold_blocked_for`, `only_zero`, `kShutdownWorkerWaitMs=2000u`, `wants_fast_exit()`.
  - Bloque 4: `loading_backdrop_shown_` + `loading_backdrop_retired_` irreversible.
  - `src/shader_dxil/` CONGELADO (0 ediciones, `max_mtime=2026-12-20 09:45:40`, ABI `0x4D33000Bu`).
- Archivos afectados: `src/gpu_dx12/dx12_cmdlist_draw.cpp`, `src/gpu_dx12/dx12_slot70.cpp`, `src/gpu_dx12/dx12_pso_shared.h`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `src/gpu_dx12/dx12_pipeline.{h,cpp}`, `tools/shader_precompile_main.cpp`, `src/gpu_dx12/dx12_bink_overlay.{h,cpp}`, `src/gpu_dx12/d3d12_device_dx12.cpp`, `src/gpu_dx12/dx12_guest_blit.cpp`.
- Verificacion:
  - `build-relwithdebinfo`: 0 errores; `mendoza_gtavi.dll` (`3 442 688 B`), `mendoza_shader_precompile.exe` (`617 984 B`), `mendoza_dxil_microtest.exe` 100% PASS (8/8 + 4 fallbacks, `abi=0x4D33000B`).
  - Prelaunch `-BakePso` post-fix (`.agent_bridge/fase3_v012/prelaunch_cold_bakepso_v2.log` + `prelaunch_warm_bakepso.log`): frío 3027 DXIL, 2609 PSOs elegibles (`skipped_corrupt=421`, `added_runtime_variants=546`, `321 108 364 B`); caliente `PRECOMPILE_START|3027|3027|0`, `PRECOMPILE_PSO_START|2609|2609|0`, `PRECOMPILE_PSO_DONE|0|2609|0|0.02|306.2`, `PRECOMPILE_DONE|0|3027|0|0.30` (`WARM_WALL_S=0.839 s`, 0 FAIL, 0 MS FAIL).
  - Persistencia 2 arranques (`.agent_bridge/fase3_v012/persistence_2boots/`): `boot1` `OK (0x00000000)`, 203.04 s, `graceful` (`Goodbye.` 1.08 s), `RAM=15301.2 MB`, `VRAM=4971.0 MB`, `ModeA=1.5 s` (99 drained), 463 variantes; `bakepso_after_boot1.log` 1856 OK / 0 FAIL; `boot2` cargó 6801 claves (463 variantes), `ModeA=4.0 s` (`drained=434`, `cold=0`, `stores=79`), drenaje `[EN VIVO]` activo (2408 PSOs, `device_lost=0`, `VRAM=6495.0 MB`), cerró `TIMEOUT`/`forced` (`RAM=17634.2 MB`).
  - Gate 1 `MENDOZA_DX12_DEBUG=1` post-fix (`.agent_bridge/fase3_v012/gate1_debug_v2/`): `OK (0x00000000)`, 117.02 s, `shutdown_mode="graceful"` (`Goodbye.` 6.42 s), `f=3368` (`last10_avg=61.94 FPS`, `max=62.2 FPS`), `ERROR=0 CORRUPTION=0 WARNING=0 LIVE_OBJECT=0 StorePipeline_fail=0 device_lost=0`, Bink2 4K 13.91 s (`f=1138..1860`), `AUDIBLE_START=3`, `VFS_GetFileAttr=38`, `RAM=8661.1 MB`, `VRAM=1793.0 MB`.
  - Corrida mundo 3D post-fix (`.agent_bridge/fase3_v012/world3d_run_v2/`): `OK (0x00000000)`, 730.85 s, `shutdown_mode="graceful"` (`Goodbye.` 0.31 s, 0.63 s final), `StorePipeline_fail=0`, `id971_972=0`, `lib_store=206/206` en `f=3900` (`Saved 855 runtime PSO variants`, `dx12_pipeline_library.bin` `347 466 340 B`, `.stamp v=2`), `VRAM=6604.0 MB` (`<= 7054 MB`), `Cold_DXC_throttled=16` (`dxc_us n=0`). `stage_probe_f4409.json` + `stage_quad_2x2.png` + `stage1..4_*.png` capturados (`depth`/`gbuf0`/`gbuf1`/`scenecolor`/`post0` con `real_pct=100`, `non_clear_pct=0`, coherente con `src/shader_dxil/` congelado). `verify_frame_004661.png` confirma Bink2 2560×1440 nítido sin reaparición del telón. Hallazgos fuera de alcance (Hard-Stop → Fase 4): `DXGI_ERROR_DEVICE_HUNG (0x887A0006)` en `f=4751` (`trigger=wait_slot_post_max`, `last_pso=0x10607079BEE6FD27`, `BreadcrumbNode[7] op[29]=42 (FAULT/NEXT)`, `PageFaultVA=0x0`), `Private RAM pico=18030.6 MB` (`rss=16066.6 MB`, streaming 3D sostenido), `ModeA elapsed=314.1 s` (`var=706`, `stores=206` por nuevas claves `_S<hash>`), y `subtitle_check` `frames_overlapped=2` (falsos positivos sobre Bink2).
  - Limpieza: 0 `[TEMP-DIAG-*]` / `Probe2560` / `MENDOZA_DIAG_2560` en `src/`, 0 `tmp_*` en raíz, 0 `cache/*.tmp*`, 0 procesos activos.
- Invariante anti-regresion: Mantener `compute_pso_state_key_h()`/`apply_state_key_suffix()` (`_S<hash>` Blend+DS sanitizados) sincronizados entre `dx12_pipeline_cache.cpp` y `tools/shader_precompile_main.cpp`, fallbacks `FB_*` sin clave de librería (`std::wstring{}`), `.stamp v=2`, gates DXC frío (`>14500`/`>15600 MB`), `kShutdownWorkerWaitMs=2000u`, blindaje irreversible `loading_backdrop_shown_` + `loading_backdrop_retired_`, y 0 `[TEMP-DIAG-*]` en `src/`.

### [#37] Regresión de Menús Negros (fix1-fix3) y Agotamiento de Slots Persistentes (fix3 + fix4)

- ID: #37
- Fecha: 2026-12-21
- Categoria: Parcial `FASE 4 v0.13-dx12` (`fix1`–`fix4`)
- Commit: `fed9c5c`
- Sintoma: Tras `fix1`, las pantallas de menús (`f=2518..4320`) cayeron a negro (`non_bg=4.17%`, `mean_rgb=(1.1,1.3,1.5)`, solo HUD ImGui) frente a `tdi2` (88.20%–88.87%), recuperándose solo en `f=4500` (88.47%). Además, en `fix1` el contador `persist` se agotó hasta `458752/458752` (`f=5400`) y `VRAM` en `f=60..4200` subió exactamente +174 MB (425/543/551 MB vs 251/369/377 MB en `tdi2`).
- Causa raiz y descartes:
  - (1) Agotamiento de slots persistentes (`fix3`): `dx12_slot70.cpp` llamaba a `alloc_persistent_slot()` 1:1 en vistas de buffer/textura y escribía `GuestDescKind::RawBuf` sin `w[2..3]` (`span`, `stride | 0x80000000u`). Descarte: corregir solo `persist` (`fix3`, `persist=0..1/458752`) NO devolvió los menús (4.17% en `f=2546..4320`).
  - (2) Promoción prematura de pool dinámico CPU `> 32 MiB` (`fix4`): `fix1` añadió `|| srv_allow_uav` en `want_promote_srv` (`src/gpu_dx12/dx12_cmdlist_draw.cpp:2163-2170`) y elevó `kSlot70MaxPromoteBytes` a 256 MiB (`src/gpu_dx12/dx12_slot70.cpp:290`). Eso promovió `0x1D1D110000` (`182 452 224 B` = 174.0 MB exactos, `allow_uav=1`, `dirty=0`, `gpu_w=0`) en `f=1`, disparando `DBUF_UPLOAD_UAV` troceado en `f=2..12` y `SRV_DIRTY` en `f=2`.
- Solucion:
  - `fix3` + `fix4`: caché/reuso `g_persist_tex_cache` / `alloc_or_reuse_persist_tex_slot()` para texturas, vistas de buffer dejadas lazy (`heap_idx = 0`) para resolverse vía anillo dinámico con `RawBuf` válido, y `kSlot70MaxPromoteBytes` restaurado de 256 MiB a 128 MiB.
  - `fix4`: `srv_allow_uav` sustituido por `srv_gpu_written` (`(rr.state_flags & kDx12ResFlagGpuWritten) != 0`) en el bypass de 32 MiB de `want_promote_srv`. (`src/shader_dxil/` congelado, 0 ediciones.)
- Archivos afectados: `src/gpu_dx12/dx12_slot70.cpp`, `src/gpu_dx12/dx12_cmdlist_draw.cpp`.
- Verificacion:
  - `build-relwithdebinfo`: 0 errores (`mendoza_gtavi.dll` `3 518 464 B`, `21/12/2026 05:28:43 p. m.`).
  - `world3d_run_fix4` (`.agent_bridge/fase4_v013/mendoza_runtime_fix4.log`, `test_summary_fix4.json`): 0 `DBUF_UPLOAD_UAV` sobre `0x1D1D110000`; `Dx12M2` en `f=60/2400/3000/4200` vuelve a `0/251 MB`, `0/369 MB`, `0/369 MB`, `0/377 MB` (igualando `tdi2` en VRAM y con `persist=0..2/458752`); `PresentX-Verify` menús restaurados (`f=2520..4320: 87.55%–88.84%`, `f=3060: 66.14%` en transición, `f=2880: 4.76%`, `f=4500..5040: 88.47%`), `AUDIBLE_START` OK (20 eventos, `peak=0.0002..0.1455`), `inv_desc=0`, `fail=0`.
  - Hallazgos abiertos (devueltos a `ANTIGRAVITY`): `DXGI_ERROR_DEVICE_REMOVED (0x887A0005)` en `f=5706` (`trigger=wait_slot_completed_max`, `last_pso=0x3F776603E4F5E808`, `last_op_kind=6`, `ind=0x1C638AC000`, `[-3..-1]` con `ind=0x1D1D110000`, `DRED head=null`, `PageFaultVA=0x0`), `PrivRAM=16 384.7 MB` / `rss=19 918.4 MB`, `VRAM=4 926.0 MB`, `World3D` `guest_blit=5.86%` (`ind_why(narg=1863..2021)` / `dim0=1769..1925`), `DispatchMesh on compute PSO pso=0x5290217C32C0A98B`, 36 sondas `[TEMP-DIAG-IND]` aún en `src/` para auditar esta DLL, y gates Bloque 4 (`world3d_run` verde sin `device_lost`, `persistence_2boots`, Gate 1 `DEBUG=1`).
- Invariante anti-regresion: No promover buffers `> 32 MiB` en `want_promote_srv` por el flag `ALLOW_UNORDERED_ACCESS` si no tienen `kDx12ResFlagGpuWritten` ni alias; mantener `kSlot70MaxPromoteBytes <= 128 MiB` y vistas de buffer en `dx12_slot70.cpp` lazy (`heap_idx = 0`) con `alloc_or_reuse_persist_tex_slot()` para texturas.

### [#38] Estabilidad device_lost = 0 bajo Evicción LRU, Sub-lotes <= 1024 y Guard DispatchMesh on compute PSO

- ID: #38
- Fecha: 2026-12-21
- Categoria: `FASE 4b-1 v0.13-dx12`
- Commit: `fed9c5c`
- Sintoma: En `world3d_run_fix4` (`f=5706`), el juego caía en `DXGI_ERROR_DEVICE_REMOVED (0x887A0005)` (`trigger=wait_slot_completed_max`, `last_pso=0x3F776603E4F5E808`, `DRED head=null`, `PageFaultVA=0x0`), en `fix2` (`f=5465`) aparecía `DXGI_ERROR_DEVICE_HUNG (0x887A0006)` con command lists gigantes, y en `fix4` (`f=5400`) se registraron 8 avisos `[Dx12Pipeline] DispatchMesh on compute PSO pso=0x5290217C32C0A98B`.
- Causa raiz y descartes:
  - (1) UAF GPU en evicción LRU (`0x887A0005`): los descriptores persistentes de textura (`g_persist_tex_cache`) no retenían `ID3D12Resource*`, los hits con `w[1] != 0` en `patch_table_entry` y `alloc_or_reuse_persist_tex_slot` no actualizaban `last_used_frame`, `evict_cold_resources_lru()` desalojaba/liberaba recursos (`kDeferredRetireLatencyFrames=4`) aún referenciados por slots persistentes o tablas cacheadas (`root_table_slots_`/`frame_root_cache_`/`frame_table_by_hash_`), y `resolve_guest_desc32_inplace()` liberaba `native_res->Release()` justo después de escribir un descriptor dinámico sin retenerlo en `slot_refs_[slot]`.
  - (2) Lotes monolíticos excesivos (`0x887A0006`): `execute_batch` enviaba miles de operaciones GPU en un único `Close()`/`ExecuteCommandLists()`, aumentando la latencia de ejecución frente al TDR de Windows.
  - (3) `DispatchMesh` ilegal sobre PSO Compute: `cmd_record_dispatch_mesh`, `cmd_record_execute_indirect` y `resolve_mesh_pso` permitían que un PSO `is_compute && !is_mesh` cayera al fallback Mesh PSO.
- Solucion:
  - Nuevo `Dx12DescriptorManager::write_null_slot(uint32_t slot, bool is_uav) const` público para sobrescribir slots persistentes desalojados.
  - `touch_va_lru(uint64_t gpu_va)`, `kDeferredRetireLatencyFrames` elevado a `6ULL`, y llamadas a `dx12_slot70_on_resource_evicted(base_va, res)` en `register_resource()`, `register_untracked_texture()`, `unregister_resource()`, `evict_host_imported_buffers_sync()` y `evict_cold_resources_lru()`.
  - Bitset `g_persist_slot_evicted` + `g_persist_evict_epoch`, `dx12_slot70_on_resource_evicted()`, `dx12_slot70_is_persist_slot_valid()`, `dx12_slot70_persist_evict_epoch()`, `base_va`/`is_uav` en `PersistTexCacheEntry` (3 call sites de `alloc_or_reuse_persist_tex_slot()`), `AddRef` seguro en `g_raw_desc_frame_cache` (siempre limpiado vía `strip_raw_entry_for_tls()` en `g_tls_raw_cache`), retiro diferido vía `retire_raw_cache_refs_locked()` + `deferred_release_raw_refs()`, y parámetro `out_keep_refs` en `resolve_guest_desc32_inplace()` / `resolve_raw_desc32_cached()`.
  - Seguimiento de `persist_evict_epoch_` para invalidar `frame_root_cache_`, `frame_table_by_hash_` y `root_table_slots_`, validación `dx12_slot70_is_persist_slot_valid(w[1])` + `tracker.touch_va_lru(gd_va)` en hits persistentes, retención `&slot_refs_[slot]` en `resolve_guest_desc32_inplace()`, y particionado `flush_sub_batch()` con `kMaxOpsPerSubBatch = 1024u` (transición de `ind_san_bufs_[slot]` a `COMMON`, `Close()`/`ExecuteCommandLists()`/`signal_upload_fence`/`Signal`, rotación de `slot`, reset de cursores/cachés locales/`invalidate_draw_state()`).
  - Drop guard en `cmd_record_dispatch_mesh()`, reclasificación `DispatchMesh -> Dispatch` en `cmd_record_execute_indirect()`, y retorno `nullptr` (`*out_is_fallback = false`) en `resolve_mesh_pso()` para PSOs solo-compute.
  - Congelados intactos (0 ediciones en FASE 4b-1): `src/shader_dxil/`, `shader_cache/`, `isa_cache/`, `dx12_bink_overlay.cpp`, `dx12_guest_blit.cpp`.
- Archivos afectados: `src/gpu_dx12/dx12_descriptors.{h,cpp}`, `src/gpu_dx12/dx12_resource_tracker.{h,cpp}`, `src/gpu_dx12/dx12_slot70.{h,cpp}`, `src/gpu_dx12/dx12_cmdlist_draw.{h,cpp}`, `src/gpu_dx12/dx12_cmdlist_record.cpp`, `src/gpu_dx12/dx12_pipeline.cpp`.
- Verificacion:
  - `build-relwithdebinfo`: 0 errores (`ninja: no work to do. BUILD_EXIT=0`), `mendoza_gtavi.dll` desplegada en raíz (`3 792 384 B`, `21/12/2026 09:03:52/53 p. m.`).
  - `world3d_run` (`.agent_bridge/fase4b1_v013/{mendoza_runtime.log,test_summary.json,world3d_run_stdout.txt}`): `RUN_EXIT=0`, `duration_sec=501.97s` (`effective_timeout=480s`, `ext 1/4`), `frame=6115` (`>= 5800`), `device_lost=0` (0 `0x887A0005`, 0 `0x887A0006`, 0 `DEVICE_REMOVED`) pese a 33 lotes `LRU deferred-evicted` (`evict=365` en `f=6000`), 0 `DispatchMesh on compute PSO`, `D3D12-DEBUG ERROR/WARNING=0`, `StorePipeline fail=0`, `inv_desc=0`, `persist=7/458752` (`f=6000`), `PrivRAM pico=16 358.3 MB <= 16 384 MB` (`RSS=20 688.5 MB`), `VRAM total pico=4 927.0 MB` (`Dx12M2 peak=3 535 MB <= 7 054 MB`), menús 88.20%–88.87% (`f=2700..3240`, `f=3600..3960`, `f=4140..5760`), Bink2 4K OK (`video_rendering_verified=true`, `cinematic_frames_ok=34`, `max_non_bg_pct=99.97%`), `AUDIBLE_START=28`.
  - Nota honesta de cierre (`shutdown_mode`): el cierre `graceful` interno completó en 2.18 s (`21:12:44.638` -> `21:12:46.814`, guardando `runtime_pso_variants.bin` 1106, `dx12_pipeline_library.bin` `448 507 988 B`, `IsaCache +15/+45`, `Goodbye.` y `process_exit=true` en `21:12:48.257`, `exit_code=0x00000000`, `device_lost_abort=false`), pero `tools/run_test.py` marcó `"shutdown_mode": "forced"` porque `launcher_proc.poll()` no retornó antes de `--graceful-sec 20` (501.97 s).
  - Limpieza: 0 `tmp_*`, 0 `cache/*.tmp*`, 0 procesos activos, 36 `[TEMP-DIAG-IND]` preservadas para FASE 4b-2.
- Invariante anti-regresion: Todo descriptor persistente desalojado debe invalidarse vía `dx12_slot70_on_resource_evicted()` + `write_null_slot()` y bumping de `g_persist_evict_epoch` / `g_raw_cache_epoch`; `g_tls_raw_cache` jamás almacena punteros `ID3D12Resource*` crudos; todo `resolve_guest_desc32_inplace()` dinámico debe pasar `&slot_refs_[slot]`; mantener `kMaxOpsPerSubBatch = 1024u` en `execute_batch` y bloquear cualquier `DispatchMesh` sobre PSOs `is_compute && !is_mesh`.

### [#39] Estabilidad de Memoria, Dedup slot_refs_, Cierre graceful Real y Validación Bloque 4

- ID: #39
- Fecha: No registrada
- Categoria: `FASE 4b-2 v0.13-dx12`
- Commit: `2149698`
- Sintoma: Tras FASE 4b-1 (`fed9c5c`), la corrida `world3d_run` tenía solo -25.7 MB de holgura en `PrivRAM` (16 358.3 / 16 384 MB, `RSS=20 688.5 MB`), `slot_refs_` acumulaba punteros `ID3D12Resource*` duplicados (pico 201 047 en `f=7163`), `tools/run_test.py` marcaba `shutdown_mode="forced"` por bloqueo tras guardar la librería/salir, y los primeros intentos con Puntos 1–3 subieron `PrivRAM` a 16 452.6 MB además de `disp_fb=9738`/`vs_no_raw`. Adicionalmente, el mundo 3D seguía mostrando `StageInspector non_clear_pct=0%` (`PSI=0%`).
- Causa raiz y descartes:
  - (1) Retención de DXIL en memoria CPU y falta de recarga desde caché (`dx12_pipeline.cpp`): `vs/ms/ps/cs_dxil` permanecían en memoria tras compilar/cargar desde caché (`!used_fallback_dxil`), y `cs_6_6`/blobs ISA no se recargaban vía `try_load_cached` / `IsaCache::load_stage_blob` (+732.7 MB de `PrivRAM` evitables).
  - (2) Duplicación en `slot_refs_` (`dx12_cmdlist_draw.{h,cpp}`): `keep_ref` y `resolve_guest_desc32_inplace()` empujaban punteros repetidos sin deduplicación, inflando `slot_refs_` a `>200k` entradas por slot.
  - (3) Orden de `fast_exit_after_shutdown_` y telemetría de escritura en shutdown (`dx12_pipeline.cpp`, `dx12_pipeline_cache.cpp`, `dx12_pso_shared.h`): `fast_exit_after_shutdown_` no se activaba antes de `save_pipeline_library()` cuando `!debug_layer_on`, y `atomic_write_file_w()` carecía de `FILE_FLAG_SEQUENTIAL_SCAN`; la escritura atómica real de 432.5 MB toma 22.59 s (`Serialize` 267 ms), por lo que requería `--graceful-sec 45`.
  - (4) Descartes / candados verificados: `src/shader_dxil/` congelado sin cambios; `D3D12_BUFFER_UAV_FLAG_RAW` y alineación 16 B (`FirstElement % 4 == 0`) conservados en `dx12_descriptors.cpp` (los 4 avisos `Aligned RAW UAV` de `world3d_run` son offsets guest múltiplos de 4 B: `0x46349C`, `0x4AB834`, `0x5B79B4`, `0x10EEF44`, alineados legalmente a 16 B); `mapped-ro`/lock contention descartado.
- Solucion:
  - Puntos 1–3 (`kSlot70MaxUavPromoteBytes=256 MiB` solo para `want_uav==true`, sync dirty CPU→GPU por sub-rango UAV, `mapped-ro`, topes `kMaxDefaultSlabCount=4` y `kMaxAliasGpuTotalBytes=192 MiB`).
  - Recarga `try_load_cached("cs_6_6", ...)` y `IsaCache::load_stage_blob`, liberación + `shrink_to_fit()` de `vs/ms/ps/cs_dxil` cuando `!used_fallback_dxil`, alineación de comentarios 13600/14600, y `fast_exit_after_shutdown_.store(true, ...)` antes de `save_pipeline_library()` cuando `!debug_layer_on`.
  - Deduplicación de `slot_refs_` vía `slot_ref_sets_` (`std::unordered_set<ID3D12Resource*>` con `Release()` en duplicados) y `pending_desc_refs` + `drain_pending_desc_refs()`.
  - Logs de latencia `Serialize`/`Atomic write`, `FILE_FLAG_SEQUENTIAL_SCAN` en `atomic_write_file_w()`, y ruta `wants_fast_exit()` en `perform_graceful_shutdown_and_exit()`.
  - Limpieza completa de sondas `[TEMP-DIAG-F4B2]` (35 -> 0 coincidencias en `src/`). `src/shader_dxil/` con 0 cambios.
- Archivos afectados: `src/gpu_dx12/dx12_slot70.{h,cpp}`, `src/gpu_dx12/dx12_resource_tracker.{h,cpp}`, `src/gpu_dx12/dx12_memory.cpp`, `src/gpu_dx12/dx12_dxgi_x.cpp`, `src/gpu_dx12/dx12_queue_fence_x.cpp`, `src/gpu_dx12/dx12_pipeline.{h,cpp}`, `src/gpu_dx12/dx12_cmdlist_draw.{h,cpp}`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `src/gpu_dx12/dx12_pso_shared.h`, `src/gpu_dx12/dx12_bink_overlay.cpp`.
- Verificacion:
  - `build-relwithdebinfo`: 0 errores; `mendoza_gtavi.dll` desplegada (`3 923 456 B`, `SHA256=C6C5C82B280951CE086DA4CA0B6BB15C23C3730A592B82DA6005E26C48FF5949`, `PARITY=True`). `mendoza_dxil_microtest.exe`: 13/13 PASS (`failed=0`). `-BakePso`: `EXIT=0`, `PRECOMPILE_PSO_DONE|2|3106|0|68.35|431.4`, `PRECOMPILE_DONE|0|3296|0|77.88`.
  - `world3d_run` (`.agent_bridge/fase4b2_v013/world3d_run.log`, `world3d_test_summary.json`): `OK (0x00000000)`, 286.59 s, `shutdown_mode="graceful"` (`Serialize 432.5 MB` en 267 ms, `Atomic write ok=1 err=0` en 22 590 ms, `Saved 1118 runtime PSO variants`, `[Mendoza] Goodbye.`), `error_count=0`, `frame=6234`, `device_lost=0`, 0 `DispatchMesh on compute PSO`, `Reclassifying ExecuteIndirect=8`, `StorePipeline_fail=0`, `inv_desc=0`, 0 crashes (`0xC0000005`/`0x887A0005`/`0x887A0006`), `PrivRAM pico=16 205.9 MB <= 16 384 MB`, `RSS pico=15 189.3 MB`, `VRAM pico=5 342.0 MB <= 7 054 MB`, menús 88.11%–88.87%, Bink2 4K 14.70 s (`cinematic_frames_ok=29`, `distinct=29`, `max_non_bg_pct=99.98%`, `max_uniq_qcol=923`), subtítulos `present=true` / `frames_overlapped=0`, audio OK (`AUDIBLE_START=22`, `xapu enq=23608 deq=23608`, `xma_nz=92/350`). `Dx12M3 f=6000`: `gfx=736 cs=1169 mesh=824 fail=0 lib_hit=2413 lib_miss=0 lib_store=0 fb=0 draws=92710 real=92710 disp=11197 mesh=15 clr=6094 detile=64 inv_desc=0`. Hallazgo Hard-Stop fuera de alcance (congelado `src/shader_dxil/`): `StageInspector` (`stage_probe_f6234.json`, `stage_quad_2x2.png`, `stage1..4_*.png`) registra `real_pct=100`, `nan_count=0`, `inf_count=0`, `non_clear_pct=0%` en los 5 stages (`depth` w=2001, `gbuf0` w=834, `gbuf1` w=834, `scenecolor` w=1, `post0` w=1), además de `12x Skipping promotion` (`PrivRAM 14880..14886 / 14800 MB`), `8x Dx12AliasBuf CREATE FAILED` y `World3D-Perf` 1.4–2.3 fps (`f=6172..6232`).
  - `persistence_2boots` (`.agent_bridge/fase4b2_v013/persist_boot1.*`, `persist_boot2.*`): `boot1` `OK (0x00000000)`, 85.78 s, `graceful`, `f=3263`, `err=0`, `ModeA=0`, `lib_hits=2125`, `lib_stores=0`, `fallbacks=0`, `StorePipeline_fail=0`, `PrivRAM=10 911.7 MB`, `RSS=7 727.1 MB`, `VRAM=1 800.0 MB`; `boot2` `OK (0x00000000)`, 85.45 s, `graceful`, `f=3414`, `err=0`, `ModeA=0`, `lib_hits=2125`, `lib_stores=0`, `fallbacks=0`, `dxc_us=n:0`, `StorePipeline_fail=0`, `PrivRAM=11 093.3 MB`, `RSS=7 870.4 MB`, `VRAM=1 800.0 MB`.
  - Gate 1 `MENDOZA_DX12_DEBUG=1` (`.agent_bridge/fase4b2_v013/gate1_debug.*`): `OK (0x00000000)`, 112.71 s, `graceful`, `f=3246`, `avg_fps_last5=61.96` (`max=63.0`), `err=0`, `DBG_ERR=0`, `DBG_CORR=0`, `DBG_WARN=0`, `LIVE_OBJECT=0`, `StorePipeline_fail=0`, `VFS_SPAM=0` (`VFS_GetFileAttr=0`), `device_lost=0`, `inv_desc=0`, `DispatchMesh on compute PSO=0`, Bink2 4K 14.69 s (`11:43:58.782` -> `11:44:13.468`, `cinematic_frames_ok=13`, `distinct=13`, `max_non_bg_pct=99.95%`), audio `AUDIBLE_START=3`, 0 popup/bloqueo, `PrivRAM=7 608.7 MB`, `RSS=4 451.9 MB`, `VRAM=1 847.0 MB`.
  - Limpieza: 0 `[TEMP-DIAG-*]` en `src/`, 0 `tmp_*` en raíz, 0 `cache/*.tmp*`, 0 procesos activos, 0 cambios en `src/shader_dxil/`, `HEAD=fed9c5c` (sin escrituras Git).
- Invariante anti-regresion: Mantener liberación + `shrink_to_fit()` de `*_dxil` cuando `!used_fallback_dxil`, deduplicación `slot_ref_sets_` con `Release()` en duplicados, `fast_exit_after_shutdown_` antes de `save_pipeline_library()` cuando `!debug_layer_on` (conservando ruta completa `LIVE_OBJECT` cuando `debug_layer_on`), `--graceful-sec >= 45` para escrituras atómicas de ~432 MB, y candado `D3D12_BUFFER_UAV_FLAG_RAW` + `FirstElement % 4 == 0` en `dx12_descriptors.cpp`.

### [#40] Diagnóstico GPU 0x1D1D110000 / PIPELINE_STATISTICS1, Reuso de Slabs DEFAULT e Higiene --graceful-sec

- ID: #40
- Fecha: 2026-12-22
- Categoria: `FASE 5 Rama B v0.13-dx12`
- Commit: Sin commit (`HEAD=2149698`)
- Sintoma: Al entrar al mundo 3D (`f=4721..6234`), `StageInspector` continuaba en `non_clear_pct=0.00%` en `depth` (`0x1EB1BD0000`), `gbuf0` (`0x1F52D30000`), `gbuf1` (`0x1F51E30000`) y `post0` (`0x1F99610000`), junto con `12x Skipping promotion` y `8x Dx12AliasBuf CREATE FAILED`, y se requería verificar por readback GPU si `0x1D1D110000` contenía `{gx, gy, gz} > 0` y los contadores hardware `MSI/MSP/CI/CP/PSI`.
- Causa raiz y descartes:
  - (1) Readback GPU `0x1D1D110000` y `PIPELINE_STATISTICS1` (`sonda_r1_f5157.log`): en `f=5157` (`fence_ok=1`, `qtype=PIPELINE_STATISTICS1`, `q_used=1127/8192`, `overflow=0`, `ind_1d1d(total=779 gfx=773 disp=6 san=779 unsan=0)`), 24/24 argumentos capturados (`FIRST16 idx=0..15` = 6 `DISP` + 10 `MESH`; `EXTRA_GFX idx=16..23` = 8 `MESH`) reportaron `delta=0 san=1 has_cnt=0 gpu_count=0 pre={0,0,0,0} post={0,0,0,0}`. Sobre `DEPTH(0x1EB1BD0000,nrt=0)` (`q_slots=641`, `dir_mesh=28 ind_mesh=477 ind_draw=136`): `IAV=0 IAP=0 VSI=0 MSI=105728 MSP=0 GSI=0 GSP=0 CI=0 CP=0 PSI=0`; sobre `GBUF0(0x1F52D30000)` (`q_slots=486`, `dir_mesh=173 ind_mesh=313`): `IAV=0 IAP=0 VSI=0 MSI=103809 MSP=1 GSI=0 GSP=0 CI=1 CP=1 PSI=0`. Descarte confirmado: el sanitizador GPU (`kIndirectSanitizerHlsl`) no está poniendo a 0 argumentos válidos (`pre == post == {0,0,0,0}`, `delta=0`); Compute Culling deja en 0 los argumentos indirectos de `0x1D1D110000` y los mesh shaders directos invocados (`MSI=105728` / 103809) emiten 0–1 primitivos (`MSP=0` / 1, `PSI=0`).
  - (2) Presión `PrivRAM` en entrada 3D (`sonda_r1_f5157.log`, `sonda_r2_f4779.log`): aun intentando reuso de slabs `DEFAULT` existentes (`allow_new_slab=false`) antes de rechazar por `over_priv`/`over_vram` y recalibrando `kPrivRamHardPromoteMb=15500` / `kPrivRamSmallBufHardMb=15950`, el salto de `PrivRAM` hasta 15 565–16 142.9 MB en entrada 3D mantuvo `12x Skipping promotion` (`PrivRAM 15418..15565 / 15500 MB`), `8x Dx12AliasBuf CREATE FAILED` (0.2..1.4 MB en `sonda_r2`, 0.3..4.0 MB en `sonda_r1`) y `Reused existing slab: 0`. En `sonda_r2` (`f=4779`), `StageInspector` registró `depth=0.00%`, `gbuf0=0.00%`, `gbuf1=0.00%`, `post0=0.00%` y `scenecolor=2.39014%` (`0x1f69f50000`, `fmt=9`, `min=-0.023702`, `max=0.0177816`, `mean=2.41558e-05`, `nan=0`, `writes=2`).
  - (3) Escritura atómica de librería (`prev_run_f4862.log`): `Serialize (432.5 MB)` en 143 ms y `Atomic write ID3D12PipelineLibrary1 (432.5 MB, ok=1, err=0)` en 579 ms (vs 22 590 ms en FASE 4b-2); se conserva `--graceful-sec 45.0` como margen seguro ante latencia de disco/AV.
- Solucion:
  - En `try_alloc_from_default_slab_locked` y `create_default_resource`: parámetro `allow_new_slab` para intentar reuso de slabs `DEFAULT` ya comprometidos bajo `over_vram || over_priv` antes de saltar promoción; umbrales recalibrados `kPrivRamSoftPromoteMb=13600`, `kPrivRamHardPromoteMb=15500`, `kPrivRamRtHardPromoteMb=15750`, `kPrivRamSmallBufHardMb=15950`; guarda de nuevo slab `cur_vram_mb + 64 <= vram_budget_mb_` y `cur_priv_mb + 64 <= kPrivRamHardPromoteMb`.
  - Retirados `#include <psapi.h>` y `#include <algorithm>` sin uso en `dx12_queue_fence_x.cpp`.
  - `--graceful-sec` por defecto elevado de 15.0 a 45.0 en `tools/run_test.py`.
  - Sonda temporal `[TEMP-DIAG-F5]` ejecutada, archivada en `.agent_bridge/fase5_v013/` y retirada al 100% (0 coincidencias en `src/`, 0 diff final en `dx12_cmdlist_draw.cpp`). `src/shader_dxil/` congelado (0 cambios).
- Archivos afectados: `src/gpu_dx12/dx12_memory.{h,cpp}`, `src/gpu_dx12/dx12_queue_fence_x.cpp`, `tools/run_test.py`, `src/gpu_dx12/dx12_cmdlist_draw.cpp` (sonda retirada).
- Verificacion:
  - `build-relwithdebinfo` limpio post-retiro: 0 errores (`BUILD_EXIT=0`); `mendoza_gtavi.dll` desplegada en raíz (`3 924 480 B`, `22/12/2026 14:02:21`, `SHA256=23A8DF4C2E3A50C5D639D00EFA894AD68B0E932166D8D8B3FDAF0D831FDA0D48`, `DLL_PARITY=True`).
  - `mendoza_dxil_microtest.exe`: 13/13 PASS (`MICROTEST_EXIT=0`, `seen=13, ok=13, failed=0`).
  - Corridas archivadas en `.agent_bridge/fase5_v013/`: `prev_run_f4862.log` (`Atomic write 432.5 MB` en 579 ms), `sonda_r1_f5157.log` (`early_stop_matched`, `exit=0x0`, 137.13 s, `device_lost=0`, `PrivRAM=15 928.0 MB <= 16 384`, `RSS=13 124.6 MB`, `VRAM=5 170.0 MB <= 7 054`, `f=5157`), `sonda_r2_f4779.log` + `stage_probe_f4779.json` (`early_stop_matched`, `exit=0x0`, 133.26 s, `device_lost=0`, `PrivRAM=16 142.9 MB <= 16 384`, `RSS=14 701.8 MB`, `VRAM=5 443.0 MB <= 7 054`, `f=4779`).
  - Higiene final: 0 `[TEMP-DIAG-*]` en `src/`, 0 `tmp_*` en raíz, 0 `cache/*.tmp*`, 0 procesos activos, 0 cambios en `src/shader_dxil/`, `HEAD=2149698` (sin escrituras Git). Cierre inmediato bajo Rama B (Hard-Stop).
- Invariante anti-regresion: Intentar siempre sub-asignación en slabs `DEFAULT` existentes (`allow_new_slab=false`) antes de rechazar por `over_vram || over_priv`, mantener `--graceful-sec >= 45.0` en `tools/run_test.py` y 0 `[TEMP-DIAG-*]` en `src/`, y no reabrir hipótesis descartadas sobre el sanitizador GPU borrando argumentos en `0x1D1D110000` (el origen de `pre == post == {0,0,0,0}` y `MSP=0..1 / PSI=0` está aguas arriba en Compute Culling / Mesh Shaders y/o promoción bajo presión `PrivRAM`).

### [#41] Fix Skipping promotion (174 MB) para Buffer UAV y Sonda Binaria GPU vs CPU de 0x1D1D110000

- ID: #41
- Fecha: No registrada
- Categoria: `Micro-FASE 6 v0.13-dx12` (causa raíz en `src/gpu_dx12/`, Hard-Stop sin commit)
- Commit: Sin commit (`HEAD=2149698`)
- Sintoma: Al entrar a 3D con el fix de FASE 5 (`#40`), `0x1D1D110000` (174 MB) seguía leyéndose `{0,0,0,0}` en GPU (`sonda_r1_f5157.log`: 24/24 args `pre=post={0,0,0,0}`; `DEPTH MSI=105 728 -> MSP=0`; `GBUF0 MSI=103 809 -> MSP=1, CI=1, CP=1, PSI=0`) y en `sonda_r2_f4779.log` (`f=4756`) reaparecía `Skipping promotion (174 MB)` en `dx12_memory.cpp` (`PrivRAM 15 418 + 174 > 15 500 MB`), con `narg=240` en `f=4756` y `narg=230` en `f=4757`.
- Causa raiz y descartes:
  - (1) Punto 1 (`Skipping promotion` UAV): `create_default_resource()` en `src/gpu_dx12/dx12_memory.cpp` trataba el buffer UAV `BUFFER | ALLOW_UNORDERED_ACCESS` de 174 MB como buffer normal frente a `kPrivRamHardPromoteMb=15500`, rechazando su promoción bajo `PrivRAM 15 418 MB`.
  - (2) Punto 2 (sonda binaria `[TEMP-DIAG-F6]`): en `sonda_f6_r2_runtime.log`, el recurso `res=0x135BA3D6090` (`heap=1` DEFAULT, `0xAE00000` = 174 MB, `gva=0x1D1E70FD60`) fue leído por GPU en ceros (`eq_cpu=0` en `csi7_1d1d_t32`, `csi4/5_1d1d_t64/t96`, `cs6_1d1d_t192`) mientras la CPU alias tenía datos válidos (`csi7_1d1d_t32 cpu_dw=[0x015F9D60,0x015E9D60,0x015F5D60,0x3F800000,...]`; `csi4/5_1d1d_t64 cpu_dw=[0x3F45E823,0x3F20CE29,0xBDB4C361,0x452155B9,...]`; `csi5_1d1d_t96 cpu_dw=[0x00000000,0xFFFFFFFF,0xFFFFFFFF,0x007F4B80,...]`; `cs6_1d1d_t192 cpu_dw=[0,0,0,0x3F800000,...]`), y los staging `heap=2` leyeron coherente (`eq_cpu=1`; `cs6 TBL_GPU +0x20=[0x007F4B80,0x7F7F007F,0x7F7F007F,0x007F4B80]`, `+0x30=[0xFFFFFFFF,0x00190200,0x00000033,0xFF7FFF00]`). En `src/gpu_dx12/`: `Dx12ResourceTracker::acquire_native_resource()` (`dx12_resource_tracker.cpp:515-526`) crea el recurso DEFAULT en ceros y marca `kDx12ResFlagDirtyCpuWrite` si hay `cpu_ptr`, pero no sube el contenido al crear; `Dx12ResourceTracker::mark_gpu_written()` (`dx12_resource_tracker.cpp:599-607`) borra `kDx12ResFlagDirtyCpuWrite` en `BUFFER` + `ALLOW_UNORDERED_ACCESS` al primer bind UAV (`dx12_cmdlist_draw.cpp:2871`, que además borra `g_dbuf_prog[bva]` en `2873-2875`), y `collect_dirty_promoted_vas()` (`dx12_resource_tracker.cpp:652-657`) excluye UAV `GpuWritten` sin sub-rangos; `notify_range_cpu_write()` (`920-937`) solo registra sub-rangos si `GpuWritten` ya estaba activo, de modo que las escrituras previas a la primera promoción/bind UAV se pierden y la GPU lee `{0,0,0,0}` (`MSP=0`, `vcnt=1 < 3`).
  - (3) Límites de la corrida r2 y descartes: `MESH_DIR` no se alcanzó (`mesh=0`, 0 `MESH_DIR/MESH_DESC/MSHDR/DONE`): tras `f=4500..5616` el juego permaneció en fase pre-3D/menú (`PresentX` `blev` draws cayeron de ~235 a ~0 en `f=5620`; `World3D-Perf w3d_f` no avanzó más allá de `f=5323`) y abortó en `f=5616` por `DEVICE_REMOVED` (`0x887A0005`, `trigger=wait_slot_completed_max`, `last_op` `DrawIndexed ind=0x1D1D110000`, `DRED PageFaultVA=0x0 head=null`). No hay evidencia contra `src/shader_dxil/` (100% congelado, 0 cambios). Descartes confirmados: sanitizador GPU (`pre == post`, `delta=0`), `Dx12AliasBuf CREATE FAILED` como causa única de `MSP=0`.
- Solucion:
  - Punto 1 (`Skipping promotion` UAV): `kPrivRamUavBufHardMb=16050ULL`, detección `is_uav_buf` y prioridad `is_rt_or_ds` > `is_uav_buf` > `is_small_buf` > `kPrivRamHardPromoteMb`, con `uav={}` en el aviso `Skipping promotion`.
  - Sonda temporal `[TEMP-DIAG-F6]` implementada, ejecutada en 2 corridas y retirada al 100% (0 coincidencias `[TEMP-DIAG-*]` y 0 diff neto en ambos archivos).
  - Sin fix adicional en `dx12_resource_tracker.cpp` en esta ronda: por regla de Hard-Stop (Caso 1 con bug identificado y solución no trivial bajo chunking `kMaxDirtyBufBytesPerFrame=16 MB` / presión `PrivRAM`), se reporta el mecanismo exacto y se detiene para dictamen de `ANTIGRAVITY`. `src/shader_dxil/`, `shader_cache/` e `isa_cache/` 100% congelados.
- Archivos afectados: `src/gpu_dx12/dx12_memory.{h,cpp}`, `src/gpu_dx12/dx12_descriptors.cpp` (sonda retirada), `src/gpu_dx12/dx12_cmdlist_draw.cpp` (sonda retirada).
- Verificacion:
  - Punto 1 verificado en `sonda_f6_r2_runtime.log` (`lines 1419..1432`): 0 skips de 174 MB; solo 12 avisos de 1/4/15 MB con `uav=0` (`rt_ds=0 buf=0`) en `PrivRAM 15525..15713 MB`.
  - `build-relwithdebinfo` limpio post-retiro: 0 errores (`BUILD_EXIT=0`); `mendoza_gtavi.dll` desplegada en raíz (`SHA256=2C17D4E2BEE0E9ED8BA137353A5B9B95ABF29B5D8EAD542B128EA7FFA77B177A`, `PARITY=True` contra `build-relwithdebinfo\bin\mendoza_gtavi.dll`).
  - `mendoza_dxil_microtest.exe`: `EXIT=0`, 0 `[FAIL]`, `DxilTranslator Shutdown (seen=11, ok=11, cache_hits=0, failed=0, mega=0)` + `Fallbacks signed` (11 líneas `[PASS]` + fallbacks, 13 bloques de prueba; evidencia en `.agent_bridge/fase6_v013/microtest_final.txt`).
  - Corridas archivadas en `.agent_bridge/fase6_v013/`:
    - `sonda_f6_runtime.log` + `sonda_f6_test_summary.json` (`early_stop_matched` en `f=4840`: `RUN_EXIT=0`, `device_lost=0`, `PrivRAM=15 025.2 MB`, `VRAM=5 295.0 MB`, `[TEMP-DIAG-F6] DONE f=4840 mesh=0 cs=6 cs_dir=4 cs_ind=2 cs_1d1d=6 rb_bytes=0`).
    - `sonda_f6_r2_runtime.log` + `sonda_f6_r2_test_summary.json` (`RUN_EXIT=0`, `run_status=OK`, `exit=0x00000000`, 215.16 s, `frame=5640`, `fps=10.8`, `device_lost_abort=True` en `f=5616`, `PrivRAM pico=16 004.9 MB <= 16 384`, `VRAM pico=6 450.0 MB <= 7 054`, `RSS pico=18 300.2 MB > 16 384 MB` durante el cierre, `error_count=22`; 4 `CS_DIR`, 6 `CS_IND`, 223 `TBL_GPU`, 0 `MESH_DIR`).
  - Higiene final: 0 `[TEMP-DIAG-*]` en `src/`, 0 `tmp_*` en raíz, 0 `cache/*.tmp*`, 0 procesos activos (`game_scarlett_master`/`mendoza_launcher`), 0 cambios en `src/shader_dxil/`, `HEAD=2149698` (sin escrituras Git). Cierre inmediato bajo Hard-Stop.
- Invariante anti-regresion: Mantener `kPrivRamUavBufHardMb=16050ULL` con prioridad `is_rt_or_ds` > `is_uav_buf` > `is_small_buf` > `kPrivRamHardPromoteMb` (siempre acotado por `vram_budget_mb_` y `PrivRAM <= 16 384 MB`), conservar `uav={}` en `Skipping promotion` para trazabilidad, no volver a borrar `kDx12ResFlagDirtyCpuWrite` en `mark_gpu_written()` mientras el upload inicial de un buffer UAV promovido esté pendiente (ni excluir UAV `GpuWritten` en `collect_dirty_promoted_vas()` sin sub-rangos), y no reabrir hipótesis sobre `src/shader_dxil/` sin evidencia binaria nueva con `MESH_DIR` capturado.

### [#42] Sync UMA Incremental Lock-Free (Coalescing gap=0, Blindaje !slice.is_overflow) y Cierre FASE 7d (Gate 2 + Gate 1 DEBUG=1 0/0/0/0)

- ID: #42
- Fecha: 2026-12-24
- Categoria: `FASE 7 -> FASE 7d v0.13-dx12` (Fix-Forward de coherencia UMA, blindaje Upload Ring, rendimiento lock-free y validacion completa Gate 2 + Gate 1 `DEBUG=1`)
- Commit: Commit local checkpoint FASES 5-7d (base `2149698`)
- Sintoma: Tras `#41`, el pool UAV promovido `DEFAULT` de 174 MiB (`0x1D1D110000` / `0x1D31A10000`) se leia en ceros desde GPU (`eq_cpu=0`) pese a contener datos validos en RAM CPU. Al introducir el sync UMA incremental en FASE 7 aparecieron dos bloqueos derivados resueltos en Fix-Forward: (1) `DXGI_ERROR_DEVICE_HUNG (0x887A0006)` en `f=5621` (`op[482]=3`, `up ov=23 stalls=2`) al cachear slices `is_overflow` y omitir invalidacion de cache en wrap dentro de `flush_sub_batch()`; (2) stall de 34.23 s en `f=4321` con watchdog `0xC0000005` (`game_scarlett_master.exe+0x23CF683`) por `VirtualQuery` por pagina bajo `map_mtx_` global; y (3) en FASE 7c, fuga de contador `uma_sync_metadata_bytes_` al alcanzar `METADATA_CAP_HIT`, presupuesto compartido `frame_dbufs_used_`, falta de coalescing multi-pagina y `CAP HIT` en telemetria.
- Causa raiz y descartes:
  - (1) `Dx12Slot70` cacheaba entradas del Upload Ring con `slice.is_overflow == true` (buffer staging efimero liberado tras submit) en `g_raw_desc_frame_cache` / `g_tls_raw_cache`, y `flush_sub_batch()` hacia wrap del Upload Ring sin llamar `dx12_slot70_on_upload_ring_wrap()`, provocando UAF de direccion GPU y `DEVICE_HUNG`.
  - (2) En FASE 7b, `prepare_uma_sync_plan()` recorria 44 544 paginas llamando `VirtualQuery` por pagina mientras retenia el lock global `map_mtx_`, bloqueando hilos del juego durante 34.23 s hasta disparar el watchdog interno de RAGE.
  - (3) En FASE 7c, `ensure_uma_sync_state()` omitia devolver `retired_old` en rutas de fallo/eviccion (`uma_sync_metadata_bytes_` leaking), `sync_incremental_promoted_uav()` compartia el contador `frame_dbufs_used_` con uploads de buffers ordinarios, y sin coalescing contiguo entre paginas adyacentes el presupuesto de 1 MiB/plan fragmentaba el sync del pool UAV de 174 MiB.
  - (4) Descartes confirmados en evidencia primaria (`corrida_a_r3`, `gate2_clean`, `gate1_debug`): los `gpu_lost=6` en M1/M2 de `corrida_a_r3` eran 12 lineas `cpu_nz=0 gpu_nz=0 eq=true` (0 datos perdidos); `MSP=0.0` en 112/112 mesh draws NO se debe a que el pool UAV de 174 MiB este vacio (`M1/M2 eq_cpu=34/34`, `neq_cpu=0`, args indirectos `{gx=33/623/16}` vivos, `s17=6/6` con `s17_eq=5`); `alias_fail=4283` NO se debe al techo de VRAM (`6 081 / 7 054 MB`) sino a `PrivRAM > kPrivRamSmallBufHardMb (15 950 MB)`; y `scenecolor=12.5%` en `gate2_clean` NO fue regresion por retiro de sondas.
- Solucion:
  - Blindaje Upload Ring / `Slot70` (`dx12_slot70.{h,cpp}`, `dx12_cmdlist_draw.cpp`): prohibido cachear cualquier `slice.is_overflow == true` en `g_raw_desc_frame_cache` y `g_tls_raw_cache`; llamada obligatoria a `dx12_slot70_on_upload_ring_wrap()` en `flush_sub_batch()`.
  - Sync UMA incremental lock-free por pagina 4 KiB + bitset 64 B (`dx12_resource_tracker.{h,cpp}`, `dx12_cmdlist_draw.{h,cpp}`): `std::shared_ptr<UmaSyncState>` con `state_mtx` fino por recurso (nunca adquiriendo `map_mtx_` bajo `state_mtx`), escaneo `VirtualQuery` por region completa (`MEM_COMMIT`), hashing en bloques `uint64_t`, manejo explicito de transiciones `non-zero -> zero` (`prev_nonzero` vs `curr_nonzero`) sin tocar lineas GPU-only (`curr_nz == 0 && prev_nz == 0`), asignacion estricta `try_allocate_upload_no_overflow()`, coalescing multi-pagina solo con contiguedad exacta (`prev.end == next.start`, `kDirtySubRangeMergeGap = 0ULL`), commit transaccional por prefijo de paginas emitidas, cierre TOCTOU de `is_gpu_written_uav`, liberacion garantizada via `retire_uma_sync_state()` en todas las rutas de fallo/eviccion, y presupuesto separado `frame_uma_syncs_used_`.
  - Telemetria acumulada sin `CAP HIT` (`dx12_memory.{h,cpp}`, `dx12_resource_tracker.{h,cpp}`, `dx12_cmdlist_draw.cpp`, `dx12_bink_overlay.cpp`): contadores exactos en `Shutdown` (`uma_total`, `uma(sc/ms/mb/ops/z/nosl/mcap)`, `skip(rt/uav/buf/tex/priv_over16050/priv_max)`, `alias_fail`).
  - Retiro del 100% de sondas `[TEMP-DIAG-*]` en `src/` (`0` coincidencias) y preservacion intacta de `src/shader_dxil/`, `shader_cache/` e `isa_cache/`.
- Archivos afectados: `src/gpu_dx12/dx12_resource_tracker.{h,cpp}`, `src/gpu_dx12/dx12_cmdlist_draw.{h,cpp}`, `src/gpu_dx12/dx12_slot70.{h,cpp}`, `src/gpu_dx12/dx12_memory.{h,cpp}`, `src/gpu_dx12/dx12_bink_overlay.cpp`.
- Verificacion:
  - Build final limpio sin sondas (`0` `[TEMP-DIAG-*]` en `src/`): `build-relwithdebinfo` 0 errores; paridad SHA-256 unica en raiz, `build-relwithdebinfo\bin\`, `gate2_clean` (`before`/`after`) y `gate1_debug` (`before`/`after`) = `4D855790422A3B4AD0FB93E970AD8D97106F4E095A1556FA84FBAEEB0E3DAFA4` (`3 957 760 B`, `2026-12-24 15:41:19`, `MATCH=True`).
  - `mendoza_dxil_microtest.exe`: `seen=13 ok=13 failed=0` (`13/13 PASS` + `Fallbacks signed`, `abi=0x4D33000B`).
  - Corrida A r3 (`.agent_bridge/fase7d_v013/corrida_a_r3/`, DLL con sonda `0B6AC57F...57301`, `290.44 s`, `early_stop_matched`, `exit=0x0`, `f=4474`, `in_3d_world=true`, `device_lost=0`, `ERR=0`, `PrivRAM=15 902.5 MB`, `VRAM=5 814.0 MB`): pool UAV 174 MiB con `M1 eq_cpu=34/34`, `M2 eq_cpu=34/34`, `neq_cpu=0`, `cpu_stable=68`, `lines64_zeroed=19525`; args indirectos `{gx=33,1,1}`, `{gx=623,1,1}`, `{gx=16,1,1}` preservados incluso GPU-only `op=55` (`0x10638AC000`); `s17=6/6` (`s17_eq=5`, `0x1D06230000` `vcnt=126 pcnt=96` vs `0x1C6C810000` stale por `alias_buf_fingerprint()`); `MSP=0.0` en 112/112 mesh draws; `DEPTH dir_draw (n=41)` `PSI=406405.5`.
  - Corrida B Gate 2 limpio (`.agent_bridge/fase7d_v013/gate2_clean/`, DLL `4D855790...DAFA4`): `OK 0x0`, `363.96 s`, `graceful/Goodbye`, `f=4906`, `dx12_draws=3564`, `in_3d_world=true`, `device_lost=0`, `ERR=0`, `DBG_ERR=0`, `DBG_WARN=0`, `up(ov=0 stalls=0 wraps=60..69)`, `PrivRAM_peak=16 150.8 MB` (`priv_max=16 177 <= 16 384`), `RSS_peak=13 554.6 MB`, `VRAM_tot_peak=6 081.0 MB <= 7 054`, `Atomic write 433.1 MB ok=1 err=0`, `Shutdown`: `uma_total(exec_us=765669 uma_syncs_last_frame=0) uma(sc=45400 ms=165135.1 mb=363.8 ops=71982 z=111511 nosl=0 mcap=0) skip(rt=2742 uav=7 buf=4295 tex=5316 priv_over16050=3142 priv_max=16177) alias_fail=4283`.
  - Corrida C Gate 1 `DEBUG=1` (`.agent_bridge/fase7d_v013/gate1_debug/`, misma DLL `4D855790...DAFA4` sin recompilar): `OK 0x00000000`, `197.77 s`, `graceful/Goodbye`, `f=8280`, `avg_fps_last5=61.94`, `max_fps_seen=62.7`, `DBG_ERR=0`, `DBG_CORRUPTION=0`, `DBG_WARN=0`, `LIVE_OBJ=0`, `STORE_PIPE_FAIL=0`, `DRED_FALLOS=0`, `device_lost=0`, `invalid_desc=0`, `overflows=0`, `ERR=0`, Bink2 4K `450/450` (`14.76..15.00 s`, `avg=52.42 FPS`, `sk=0/0`, `0` popups), audio intacto (`AUDIBLE_START` x3 `pk=0.299`, `err=0`, `xapu enq=150 deq=150`), `PrivRAM_peak=7 636.9 MB`, `RSS_peak=4 477.0 MB`, `VRAM_tot_peak=1 740.0 MB`, capturas `verify_frame_001440.png` y `verify_frame_008280.png` verificadas visualmente limpias.
- Invariante anti-regresion: Nunca cachear `slice.is_overflow == true` en caches de `dx12_slot70.cpp`; llamar siempre `dx12_slot70_on_upload_ring_wrap()` en `flush_sub_batch()`; nunca adquirir `map_mtx_` bajo `state->state_mtx` ni ejecutar `VirtualQuery` por pagina bajo `map_mtx_`; mantener `kDirtySubRangeMergeGap = 0ULL` (coalescing solo con `prev.end == next.start`, prohibido puentear lineas GPU-only `curr_nz == 0 && prev_nz == 0`), commit transaccional por prefijo de paginas emitidas, `try_allocate_upload_no_overflow()`, devolucion de `uma_sync_metadata_bytes_` via `retire_uma_sync_state()` en toda ruta de fallo/eviccion y presupuesto separado `frame_uma_syncs_used_`.

### [#43] Aceleracion UMA, Slot70/Dx12AliasBuf, Dynamic Ring con Fence, Drenaje frame+1 y Estabilidad de Memoria Host (FASES 8-10)

- ID: #43
- Fecha: 2026-12-25
- Categoria: Rendimiento UMA, Descriptores Bindless, Estabilidad de Lifetimes y Presupuesto Host (`v0.13-dx12`, FASES 8-10, `src/shader_dxil/` 100% congelado)
- Commit: checkpoint local FASES 8-10 (sobre base `27fe273da06fbd0fb389a0405043fe9e2254f3b9`, sin `git push`)
- Sintoma: Tras FASE 7d (`#42`) persistian cuatro cuellos en `src/gpu_dx12/`: (1) barridos UMA lentos (`165.1 s` en Gate 2 y `30.2 s` en Gate 1) por escaneo completo repetido de `174 MiB` y `VirtualQuery` no cacheado; (2) corrupcion/truncado en `dx12_slot70.cpp` (formato `0x1688u` sin alineacion 4 B, `lazy_w3` usando `width` como stride en `+0x20`, ruta `trk=false` omitiendo `Dx12AliasBuf` y cayendo a Upload Ring `4096 B` con `stride=0`), `alias_buf_fingerprint()` sin cubrir offsets internos y tormenta de `alias_fail=9 982`; (3) resets sin fence del Dynamic Descriptor Ring `[1..65 535]`, ventanas de wrap intra-sub-batch del Upload Ring, `retire_frame = frame + 3` con head-of-line blocking y cooldown omitido en mismo frame (`Pressure=1 520` lineas), que disparaban picos `PrivRAM=16 981.3 MB` / `RSS=16 781.3 MB` (`> 16 384 MB`); y (4) `Post-ExecuteCommandLists DEVICE_REMOVED hr=0x887A0005` en FASE 8 (`f=6357`) y FASE 9 (`f=4694`, `w3d_f=76`). Adicionalmente, la sonda `Corrida A` de FASE 9 (`w3d_f=17`) resolvio el misterio de `DEPTH dir_draw` (`PSI > 0` con `depth=0%` en StageInspector) y confirmo `MSP=0` en `451/451` mesh draws pese a `s17 route=tracked eq=true`.
- Causa raiz y descartes:
  - UMA: multiples barridos completos por frame de recursos sin sucios y llamadas repetidas a `VirtualQuery` sin cache por region.
  - Slot70 / `Dx12AliasBuf`: 3 defectos puntuales en `dx12_slot70.cpp` (Bugs A/B/C), toma de `g_alias_gpu_buf_mtx` alrededor de `create_default_resource()` y `upload_alias_buf_chunks()` impidiendo que `trim_alias_gpu_buf_cache()` reclamara VRAM e introduciendo jerarquia fragil hacia `g_raw_cache_mtx`, y ausencia de backoff/cache negativo multi-frame bajo presion `PrivRAM`.
  - Lifetimes y memoria host: Dynamic Ring y `deferred_native_releases_` sin acople fino a `pending_or_next_gpu_fence()`, `recycle_completed_locked()` sin propagar `bool head_reset` hacia `did_wrap`/`upload_ring_epoch_`, `retire_frame = frame + 3` con bucle `while (...) break` (HOL blocking), y `current_frame > last_ef` en `check_vram_budget_and_evict()` omitiendo cooldown en llamadas del mismo frame. El desglose por propietario confirmo que `guest_phys (7 119 MB) + unified (5 123 MB) = 12 242 MB` domina la huella host (78%), mientras `deferred_native (~2.2-2.6 GB)` son `AddRef()` temporales de `g_raw_desc_frame_cache` sobre recursos vivos y no fugas.
  - Descartes confirmados: misterio `DEPTH dir_draw` resuelto (`op=37, 229..237` usan `DepthWriteMask=0 StencilEnable=1`; el fullscreen `op=0 batch=18` corre tras `si_depth_cap_op=231`); los `77` warnings de `gate2_debug_diag` (`w3d_f=22`) son 100% benignos (`61x id=820` + `16x id=821` clear value mismatch, `0` `[D3D12-DEBUG][ERROR]`); `0x887A0005` no se reprodujo en ninguna de las 5 corridas de FASE 10 (hasta `w3d_f=181`), por lo que queda acotado como mitigado/no reproducido y vigilado permanentemente (no declarado erradicado sin captura positiva).
- Solucion:
  - FASE 8: escaneo UMA targeted sobre `dirty_cpu_ranges` + cache `com_query_mem_region_cached` + telemetria `scan_us`/`uma_pre`; correccion de Bugs A/B/C en `dx12_slot70.cpp`; liberacion de `g_alias_gpu_buf_mtx` antes de `create_default_resource()`, fingerprint 64 KiB y cache negativo por frame.
  - FASE 9: Dynamic Descriptor Ring `[1..65 535]` por tramos atados al fence GPU (`kMaxDynSlotsPerSubBatch=16384u`, `aux_wait_mtx_` independiente de `exec_mtx_`); cierre de wrap intra-sub-batch del Upload Ring y registro de `HRESULT` en `CreateCommittedResource()`; `pending_or_next_gpu_fence()`, `apply_cached_exact()` + `keep_persist_va_ref`, diferimiento de `write_null_slot()`/`free_persistent_slot()`; fallback seguro cuando `target_pages > 4096u` (`dirty_subranges_overflow`) y backoff multi-frame en `Dx12AliasBuf`.
  - FASE 10: trampa permanente `post_exec_hr` (justo tras `ExecuteCommandLists`, antes de `signal_upload_fence`/`Signal`) vs `post_sig_hr` con `LocalVRAM`, `NonLocalVRAM` (`query_nonlocal_vram_usage_mb()`), `PrivRAM`, `RSS` y `GlobalMemoryStatusEx` (`AvailPF`/`AvailPhys`); desglose compacto por propietario en `[Dx12Memory] Pressure` cuando `PrivRAM > 15 500 MB` o `RSS > 15 500 MB`; `retire_frame = frame + 1` con `sub_fence > 0`, deduplicacion `deferred_native_unique_` y `drain_retired_deferred()` sin HOL blocking; fix de cooldown `current_frame >= last_ef`; `recycle_completed_locked()` devolviendo `bool head_reset` con `upload_idle_reset_count_` y `upload_ring_epoch_` fuera de `mtx_`; y las 3 llamadas a `upload_alias_buf_chunks()` fuera de `g_alias_gpu_buf_mtx`.
- Archivos afectados: `src/gpu_dx12/d3d12_device_dx12.cpp`, `src/gpu_dx12/dx12_bink_overlay.{h,cpp}`, `src/gpu_dx12/dx12_cmdlist_draw.{h,cpp}`, `src/gpu_dx12/dx12_com_wrappers.h`, `src/gpu_dx12/dx12_context.{h,cpp}`, `src/gpu_dx12/dx12_descriptors.{h,cpp}`, `src/gpu_dx12/dx12_dxgi_x.cpp`, `src/gpu_dx12/dx12_memory.{h,cpp}`, `src/gpu_dx12/dx12_pipeline.h`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `src/gpu_dx12/dx12_resource_tracker.{h,cpp}`, `src/gpu_dx12/dx12_slot70.{h,cpp}`, `src/os_vfs/memory_emulation.{h,cpp}`. (`0` cambios en `src/shader_dxil/`.)
- Verificacion:
  - DLL limpia unica final (`0` `[TEMP-DIAG-*]` en `src/`, `0` errores de build, paridad SHA-256 raiz == `build-relwithdebinfo\bin\` en `.agent_bridge/fase10_v013/sha256_final_clean.txt`): `4EFF893A64F9D4488DEBDF2BDE3F189D25C0AF67AF5F4FA6D0F8AF9E30ABE95D` (`3 992 064 B`).
  - `mendoza_dxil_microtest.exe` (`.agent_bridge/fase10_v013/microtest_final.log`): `seen=13 ok=13 failed=0` (`13/13 PASS` + `4` fallbacks firmados, `abi=0x4D33000B`).
  - Gate 2 limpio (`.agent_bridge/fase10_v013/gate2_clean/`, `w3d_f=151`, `264.09 s`): `OK 0x00000000`, `graceful/Goodbye`, `ERR=0`, `WIN_SYS=0`, `WIN_APP=0`, `device_lost=0`, `PrivRAM_peak=15 891.0 MB <= 16 384`, `RSS_peak=15 850.3 MB <= 16 384`, `VRAM_total_peak=5 759.0 MB <= 7 054`, `priv_over16050=0`, `up(ov=0 stalls=0 wraps=112)`, `dyn_peak=26 654`, `dyn_fence_waits=0`, `invalid_desc=0`, `alias_fail=0`, `Pressure=26`, `subtitle_check` (`present=true`, `frames_with_text=7`, `frames_overlapped=0`), `Atomic write 435.9 MB ok=1 err=0`.
  - Gate 2 con StageProbe (`.agent_bridge/fase10_v013/gate2_stage_probe/`, misma DLL, `w3d_f=181`, `211.76 s`): `OK 0x00000000`, `graceful/Goodbye`, `ERR=0`, `WIN_SYS=0`, `WIN_APP=0`, `device_lost=0`, `PrivRAM_peak=16 017.3 MB <= 16 384`, `RSS_peak=14 781.7 MB <= 16 384`, `VRAM_total_peak=5 840.0 MB <= 7 054`, `up(ov=0 stalls=0 wraps=87)`, `dyn_fence_waits=0`, `invalid_desc=0`, `alias_fail=3`, `stage_probe_f4957.json` (`scenecolor=2.36% nan=0 inf=0`, `depth/gbuf0/gbuf1/post0=0%`), `subtitle_check` (`present=true`, `frames_with_text=6`, `frames_overlapped=0`).
  - Gate 1 `DEBUG=1` real (`.agent_bridge/fase10_v013/gate1_debug/`, misma DLL, `MENDOZA_DX12_DEBUG=1`, `ID3D12Debug6` / `DebugLayer=ON` / `GBV=OFF`, `204.0 s`, `frame=8460`): `OK 0x00000000`, `graceful/Goodbye`, `ERR=0`, `WIN_SYS=0`, `WIN_APP=0`, `d3d12_debug_errors=0`, `warnings=0`, `device_lost=0`, `invalid_desc=0`, `overflows=0`, `wraps=227`, `idle_resets=312`, `dyn_peak=205`, `dyn_fence_waits=0`, `uma.ms=553.7 ms`, `PrivRAM_peak=7 614.1 MB`, `RSS_peak=4 460.5 MB`, `VRAM_total_peak=1 848.0 MB`, Bink2 4K `450/450` en `14.99 s` a `61.9 FPS` (`sk=0/0`), audio intacto (`pk=0.201..0.299`, `sa err=0`, `xapu enq=150 deq=150`), `verify_frame_001440.png` y `verify_frame_008460.png` verificadas visualmente limpias.
  - Corridas diagnosticas de contraste: `gate2_debug_diag/` (`DebugLayer=ON`, `w3d_f=22`, `DBG_ERR=0`, `DBG_COR=0`, `DBG_WRN=77` benignos `id=820/821`, `device_lost=0`) y `gate2_rel_diag/` (`w3d_f=91`, `device_lost=0`), completando `5/5` corridas en FASE 10 con `device_lost=0`.
- Invariante anti-regresion: Mantener Dynamic Descriptor Ring estrictamente en `[1..65 535]` con tramos atados al fence GPU y `aux_wait_mtx_` independiente de `exec_mtx_`; no invocar `create_default_resource()` ni `upload_alias_buf_chunks()` bajo `g_alias_gpu_buf_mtx`; propagar `bool head_reset` de `recycle_completed_locked()` a `upload_ring_epoch_` y llamar `dx12_slot70_on_upload_ring_wrap()` siempre fuera de `mtx_`; mantener `retire_frame = frame + 1` con `sub_fence > 0`, `deferred_native_unique_` y drenaje sin HOL blocking en `drain_retired_deferred()`; conservar `current_frame >= last_ef` en `check_vram_budget_and_evict()` y mantener activa la trampa permanente `post_exec_hr`/`post_sig_hr` + `NonLocalVRAM`/`AvailPF` en `dx12_cmdlist_draw.cpp:3805-3855` para diagnosticar de inmediato cualquier eventual reaparicion de `0x887A0005`.

### [#44] MS -O3 (ABI 0x4D33000D), Estabilidad device_lost=0, up(ov=0 stalls=0), Recorte RSS/WorkingSet y Stride Tipado S23 (FASES 12-14)

- ID: #44
- Fecha: 2026-12-28
- Categoria: Compilacion DXIL MS `-O3` (`0x4D33000Du`), Estabilidad de Lifetimes/Upload Ring, Control de Working Set (RSS) y Stride Tipado `S23` (`v0.13-dx12`, FASES 12-14)
- Commit: checkpoint local FASES 12-14 (sobre base `742eb751c615f3ea1f6ea43d065b19ff73b72075`, sin `git push`)
- Sintoma: Tras FASE 11 (`742eb75`) el descongelamiento de Mesh Shaders con `-O3` (`0x4D33000Du`) destapo y resolvio secuencialmente cinco bloqueos: (1) los `ms_6_6` compilados con `-Od` (`0x4D33000Cu`) deshabilitaban optimizaciones con `@dx.nothing.a` causando `MSP = 0` en todos los mesh draws; (2) el primer `LoadGraphicsPipeline` sincrono sobre Mega MS `-O3` disparaba el watchdog de 30 s de RAGE (`0xC0000005`) y `cache/dx12_pipeline_library.bin` arrastraba claves huerfanas `4D33000C` (+88.5 MB); (3) en FASE 13 un drenaje de 0 frames entre sub-lotes reintrodujo `DEVICE_REMOVED 0x887A0005`, junto con `up(ov=4 stalls=2)` y un pico de `WorkingSetSize` (`RSS = 24 624.5 MB`, `AvailPhys = 1 302 MB`) pese a `PrivRAM <= 16 384 MB`; (4) `resolve_guest_desc32_inplace()` aceptaba recursos no-buffer (`4D445341`) cuando el guest pedia buffer `dim=1` (`KEYDRAW[1]/[7]`) y `guest_create_srv`/`guest_create_uav` dejaba `w3 = 0` (stride = 0) en buffers tipados no-RAW/no-typeless (`S23[0x93]`, `DXGI_FORMAT_R32_UINT`); y (5) el diagnostico primario en `w3d_f=17..31` confirmo `MSP > 0`, `CI > 0`, `CP > 0` (`CP = 256` en `122dbce224e2dc8e`, `CP = 964` en `0d14aa984faba179`) pero con `PSI = 0` y `depth/gbuf0/gbuf1 = 0.00%`, aislando la causa raiz final en `src/shader_dxil/`.
- Causa raiz y descartes:
  - Compilacion MS y PipelineLibrary: `dxil_compiler.cpp` compilaba `ms_6_6` con `-Od`; al forzar `-O3` sobre `0x4D33000Du`, las cargas sincronas en hilo principal excedian el watchdog de RAGE y el cold compile bajo `PrivRAM >= 15 500 MB` presionaba la memoria host.
  - Lifetimes y Upload Ring: bajar `retire_frame` a 0 frames y poner `cmd_list_recording_ = false` durante sub-lotes internos abrio una ventana UAF GPU (`0x887A0005`); ademas, sub-lotes sin tope de bytes del Upload Ring saturaban el anillo (`up ov=4 stalls=2`) y el wrap invalidaba caches no-upload.
  - Presion de Working Set (RSS): `g_phys_canon_base` (mapping compartido guest) y `library_map_view_` (`mapped-ro` de `dx12_pipeline_library.bin`) acumulaban paginas residentes no privadas elevando `RSS` hasta `24.6 GB` y reduciendo `AvailPhys` a `1.3 GB`.
  - Descriptores `dx12_slot70.cpp`: faltaba rechazar recursos `Dimension != D3D12_RESOURCE_DIMENSION_BUFFER` en `guest_wants_buf` y faltaba codificar `elem_bytes` en `aux_fmt_lo` (`kAuxFmtLoHasBufStride = 0x40000000u`) para buffers tipados no-RAW/no-typeless (`S23[0x93]` -> `w3 = 0x80000004`).
  - Descartes confirmados en evidencia primaria (`.agent_bridge/fase13_v013/diag_f13/` y `.agent_bridge/fase14_v013/diag_f14/f14_probe.txt`): `StencilEnable=1`, `DepthFunc=GREATER_EQ`, `ClearDSV`/`ClearRTV` tardio, sanitizer indirecto (`PRE==POST`), offload compute (`total_fb=0`), colapso de `s17+0xE0` (todo ceros, no colapsa `v32..v35`) y matrices de proyeccion en `s17+0x120+0x160` (`eq_cpu=1`, valores validos). El falso positivo `frames_overlapped=1` de `gate2_clean` se verifico visualmente sobre el FMV Bink2 Art Deco `verify_frame_005008.png`.
- Solucion:
  - `src/shader_dxil/dxil_compiler.{h,cpp}` (FASE 12, congelado en FASES 13-14): `kLifterAbiHashMs = 0x4D33000Du` (manteniendo `VS/PS/GS/CS = 0x4D33000Bu`) y `-O3` forzado exclusivamente para `ms_6_6`; precompilacion limpia de `654` MS `4d33000d` y `3 189` PSOs en `cache/dx12_pipeline_library.bin` (`431.2 -> 421.4 MB`, `M5_4D33000C = 0`, `0` fallos).
  - `src/gpu_dx12/dx12_pipeline.{h,cpp}` y `dx12_pipeline_cache.cpp`: offload asincrono de `Load*Pipeline` tras `bink_intro_finished_` con guarda `!is_bink_video_active()`, `cached_dxil_bytes` limpiado en promocion proactiva `VS->CS`, freno de cold compile bajo `PrivRAM >= 15 500 MB || AvailPhys < 2 048 MB`, y `trim_pipeline_library_working_set()`.
  - `src/gpu_dx12/dx12_resource_tracker.cpp`, `dx12_cmdlist_draw.cpp`, `dx12_cmdlist_x.cpp`, `dx12_memory.{h,cpp}`, `dx12_stage_inspector.{h,cpp}` y `src/os_vfs/memory_emulation.{h,cpp}`: restaurado piso seguro `frame_id >= retire_frame && completed_fence >= retire_fence` con `retire_frame = cur_frame + 1` y `cmd_list_recording_` preservado en sub-lotes internos; `kMaxUploadBytesPerSubBatch = 48 MiB` + `recycle_completed_uploads()`; `PROCESS_MEMORY_COUNTERS_EX2` + `VirtualUnlock` (`trim_phys_canon_working_set`, `trim_pipeline_library_working_set`) + valvula `EmptyWorkingSet` (`AvailPhys < 2 048 MB`); `retire_fence` en `Dx12StageInspector::deferred_releases_`; limpieza de `bound_cbv_heap` en `cmd_reset`/`cmd_clear_state` y retiro de `#include <fstream>`.
  - `src/gpu_dx12/dx12_slot70.{h,cpp}`: `guest_wants_buf` rechazando vistas no-buffer (`Dimension != BUFFER`), `kAuxFmtLoHasBufStride = 0x40000000u` propagando `elem_bytes` en buffers tipados (`S23[0x93]` `w3 = 0x80000004`), `dx12_slot70_on_upload_ring_wrap()` selectivo solo a slices Upload Ring, cache negativo condicional en `allow_promote`, sin `mark_gpu_written` especulativo en `s23` y `retire_frame + 1` en `alloc_or_reuse_persist_tex_slot`.
- Archivos afectados: `src/shader_dxil/dxil_compiler.{h,cpp}`, `src/gpu_dx12/dx12_cmdlist_draw.cpp`, `src/gpu_dx12/dx12_cmdlist_x.cpp`, `src/gpu_dx12/dx12_memory.{h,cpp}`, `src/gpu_dx12/dx12_pipeline.{h,cpp}`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `src/gpu_dx12/dx12_resource_tracker.cpp`, `src/gpu_dx12/dx12_slot70.{h,cpp}`, `src/gpu_dx12/dx12_stage_inspector.{h,cpp}`, `src/os_vfs/memory_emulation.{h,cpp}`, `AGENTS.md`.
- Verificacion:
  - Binario unico limpio (`0` `[TEMP-DIAG-*]` en `src/` y `tools/`, `build-relwithdebinfo` `0` errores, paridad SHA-256 raiz == `build-relwithdebinfo\bin\` pre y post corridas): `CA08179662B9FD4D6C6CFD46098638FAE0664E45CA45368E772577CB1C2171B0` (`4 004 864 B`).
  - `mendoza_dxil_microtest.exe`: `13/13 PASS` + `4` fallbacks firmados (`MICROTEST_RC=0`).
  - Corrida A `gate2_clean` (`.agent_bridge/fase14_v013/gate2_clean/`, `253.88 s`, `frame=5016`): `OK 0x00000000`, `graceful/Goodbye`, `error_count=0`, `device_lost=0`, `invalid_desc=0`, `up(ov=0 stalls=0 wraps=142)`, `VRAM_app_max=4 151 MB` (`vram_total_peak=5 661.0 MB <= 7 054`), `PrivRAM_peak=15 950.4 MB <= 16 384`, `RSS_peak=13 404.8 MB` (`3 780-4 975 MB` post-trim), `AvailPhys=2 445-4 078 MB`, `Atomic write 411.5 MB ok=1 err=0`.
  - Corrida B `gate2_stage_probe` (`.agent_bridge/fase14_v013/gate2_stage_probe/`, misma DLL, `221.48 s`, `frame=4969`, `w3d_f>=121`): `OK 0x00000000`, `graceful/Goodbye`, `error_count=0`, `device_lost=0`, `invalid_desc=0`, `up(ov=0 stalls=0 wraps=132)`, `VRAM_app_max=4 459 MB` (`vram_total_peak=6 003.0 MB <= 7 054`), `PrivRAM_peak=16 146.9 MB <= 16 384`, `RSS_peak=12 294.9 MB` (`<= 7 653 MB` post-trim), `stage_probe_f4837.json` (`depth writes=507 0.00%`, `gbuf0/1 writes=352 0.00%`, `scenecolor 2.40% nan=447`, `post0 0.00%`), `subtitle_check` (`frames_with_text=5`, `frames_overlapped=0`).
  - Corrida C `gate1_debug` (`.agent_bridge/fase14_v013/gate1_debug/`, misma DLL, `MENDOZA_DX12_DEBUG=1`, `201.43 s`, `frame=7512`): `OK 0x00000000`, `graceful/Goodbye`, `d3d12_debug_errors=0`, `runtime_warnings=0`, `ReportLiveDeviceObjects` `0` objetos hijos fugados (`Live ID3D12Device Refcount=3`), `device_lost=0`, `invalid_desc=0`, `VRAM_total_peak=1 801.0 MB`, `PrivRAM_peak=7 608.2 MB`, `RSS_peak=4 402.5 MB`, Bink2 4K `450/450` en `15.95 s` a `61.98 FPS` (`max=62.4`, `sk=0/0`), audio intacto (`sa err=0`, `xapu enq=150 deq=150`), `verify_frame_007380.png` limpio.
- Invariante anti-regresion: Mantener `-O3` obligatorio para `ms_6_6` (`kLifterAbiHashMs >= 0x4D33000Du`), conservar el piso seguro `frame_id >= retire_frame && completed_fence >= retire_fence` con `retire_frame = cur_frame + 1` y `cmd_list_recording_` intacto durante sub-lotes internos, mantener `kMaxUploadBytesPerSubBatch = 48 MiB` + `recycle_completed_uploads()` + `dx12_slot70_on_upload_ring_wrap()` selectivo, preservar `VirtualUnlock` (`g_phys_canon_base` y `library_map_view_`) + valvula `EmptyWorkingSet` (`AvailPhys < 2 048 MB`), mantener `guest_wants_buf` rechazando no-buffers y `kAuxFmtLoHasBufStride` (`0x40000000u`) en buffers tipados, y conservar la guarda `!is_bink_video_active()` + throttle de cold compile en `dx12_pipeline.cpp`.

### [#45] Lifter RDNA2->DXIL (7 Fixes + Remapeo SGPR Spill, ABI 0x4D33000F), Fix ODR/Ninja #deps, StageInspector UNORM/Normal, Compute Culling S23[0x93] y Estabilidad 4/4 (FASES 15-16)

- ID: #45
- Fecha: 2026-12-30
- Categoria: Lifter RDNA2->DXIL (`ABI 0x4D33000Fu`), Higiene de Build ODR/Ninja (`#deps > 0`), `Dx12StageInspector`, Compute Culling Bindless (`S23[0x93]`) y Estabilidad de Memoria Host/VRAM (`v0.13-dx12`, FASES 15-16)
- Commit: checkpoint FASES 15-16 (con `git push` autorizado sobre `main`, base `f55e5e8`)
- Sintoma: Tras FASE 14 (`f55e5e8`) persistian seis bloqueos acoplados: (1) el lifter RDNA2->DXIL tenia 7 defectos aritmeticos/de memoria (`S_LSHL{1..4}_ADD_U32`, shifts 64-bit, carry real en `S_ADD/SUB/ADDC/SUBB` y `V_ADD/SUB_CO[_CI]`, `VOP3 OMOD`, `V_READLANE_B32`/`V_WRITELANE_B32`, `buffer_load_format_x` 16-bit stride 2, `SQ_RSRC_IMG_1D` y `max_prims=256 > threads_x=128` con `SetMeshOutputCounts` fantasma), y la primera activacion de `V_READLANE_B32` + `-O3` en mega-CS provoco `DXGI_ERROR_DEVICE_HUNG` (`0x887A0006` / `nvlddmkm ID=153`); (2) Ninja reportaba `#deps 0` en `.ninja_deps` por desajuste de pagina de codigos en `msvc_deps_prefix = Nota: inclusión del archivo: `, dejando sin recompilar `.obj` dependientes tras editar `dx12_cmdlist_draw.h` y causando corrupcion ODR en `pending_or_next_gpu_fence()` inline (`deferred_native` congelado hasta `1 531 611 / 4 125.2 MB`, `PrivRAM` `17 386-20 197 MB`, `VRAM` `8 249 MB`); (3) `Dx12StageInspector` marcaba falso positivo `gbuf1 = 100.00%` por tolerancia `1e-4f` en 8-bit UNORM (`127/255` vs `0.5f`), sufria thrashing de texturas y bloqueaba auto-probe en `StageViewMode::Normal`; (4) `cs_884b5f1452b1f80e` (`226 KB` HLSL) caia en `-Od` bajo `is_giant_compute >= 128 KB` y ademas su dispatch compute carecia de `rs_directly_indexed` / `bound_cbv_heap`, manteniendo `S23[0x93]` (`0x1C634AC000`) en cero; (5) en FASE 16 preliminar, `Serialize(429 MB)` antes de liberar recursos GPU, caps de `PrivRAM` (`15500..16050`), `EmptyWorkingSet` sin guarda por `rss_after_trim_mb`, `drain_retired_deferred()` reentrante durante `cmd_list_recording_` y `comp=12` pausado por `Cold DXC throttled` generaban excesos de `PrivRAM`/`RSS`, 3 prorrogas falsas de watchdog y un `DEVICE_REMOVED 0x887A0005` en Corrida B; y (6) la sonda GPU `[TEMP-DIAG-F16]` aislo la causa raiz de `ce8cc80d989fbf0c` (`CP=192 -> PSI=0`, `V[i]=(0x80+i,0,0,0)`, `P[i]=(0,i,0)`) y `0e83a195550785e5` (`MSP=0`) en bucles `for` sin `[unroll]` sobre `s[]`/`v[]` que fuerzan `%alloca [136 x i32]`/`[111 x i32]` en `src/shader_dxil/`.
- Causa raiz y descartes:
  - Lifter y `DEVICE_HUNG`: bajar `V_WRITELANE_B32`/`V_READLANE_B32` de spill SGPR como `WaveReadLaneAt` en Wave32 junto con `-O3` sobre mega-CS (`157..159 KB` ISA) disparaba inflado SASS y TDR; remapeando los VGPR puros de spill a registros virtuales `s[]` (con guarda `mem_data_span`) y manteniendo `is_giant_compute >= 384 KB` HLSL en `-Od`, se elimino por completo `nvlddmkm ID=153` (`0` `waveReadLaneAt` en `ms_b3f6` y `ms_067a`) mientras `cs_884b5f1452b1f80e` (`226 KB` HLSL, `4 608 B` ISA) compilo en `-O3` puro (`0` `@dx.nothing.a`).
  - ODR y Ninja: `cl.exe` bajo shell UTF-8 emitia `Nota: inclusión del archivo:` con codificacion incompatible respecto a `rules.ninja` (CP_OEMCP / CP850), dejando `#deps 0` en `.ninja_deps`; al insertar `slot_sub_meta_` antes de `last_submitted_fence_` en `dx12_cmdlist_draw.h`, los `.obj` desfasados leian hashes PSO de 64 bits como `retire_fence`.
  - Compute Culling (`S23[0x93]`): `MendozaRootSignatureX` no propagaba `D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED`, `cmd_record_dispatch` / `cmd_record_execute_indirect(Dispatch)` no guardaban `bound_cbv_heap`, y `tgid_base` sobreescribia el SGPR bindless `s[7]` en lugar de desplazarse a `s[8]`.
  - Memoria/watchdog/StageInspector: `shutdown_gpu_resources_impl()` serializaba `429 MB` antes de soltar `Dx12ResourceTracker`/`Dx12MemoryManager`; `EmptyWorkingSet` no miraba `rss_after_trim_mb`; `drain_retired_deferred()` podia reentrar durante grabacion activa; y `precompile_progress()` exportaba trabajos cold pausados como `pending_dxil > 0` al watchdog.
  - Descartes confirmados en evidencia primaria: `gbuf1 = 100.00%` en FASE 15 era falso positivo matematico de cuantizacion 8-bit UNORM (`127/255 = 0.4980392` vs `0.5`, delta `0.00196 > 1e-4`); `cs_884b5f1452b1f80e` no usa `s_barrier` ni LDS (`0` en `dxc -dumpbin`); `0x887A0005` en Corrida B preliminar no fue TDR de CS `-O3` (DRED vacio, `0` eventos GPU Windows).
- Solucion:
  - `src/shader_dxil/` (`rdna2_decoder.cpp`, `rdna2_ir.{h,cpp}`, `hlsl_emitter.cpp`, `hlsl_emitter_mesh.cpp`, `dxil_compiler.{h,cpp}`) + `tools/dxil_microtest.cpp`: implementados los 7 fixes del lifter + remapeo virtual de spill SGPR (`V_WRITELANE_B32`/`V_READLANE_B32`) + clamp no-spill `WaveReadLaneFirst` + `max_prims <= 128` y `SetMeshOutputCounts` condicionado a exports reales + `SQ_RSRC_IMG_1D` + `is_giant_compute >= 384u * 1024u` (`ABI 0x4D33000Fu` sincronizado, `3 371` `.dxil` y `cache/dx12_pipeline_library.bin` `429.05 MB` con `3 203` PSOs y `0` fallos, `126` CS regenerados en `-O3`).
  - `CMakeLists.txt` + `tools/cl_oemcp_launcher.cmd` + `src/gpu_dx12/dx12_cmdlist_draw.{h,cpp}`: `CMAKE_CXX_COMPILER_LAUNCHER` fijando `chcp 850` para `/showIncludes` (`#deps 324..403` VALID en `.ninja_deps`); `last_submitted_gpu_fence()`, `pending_or_next_gpu_fence()` e `is_cmd_list_recording()` movidos fuera de linea; orden `slot_fences_`/`slot_sub_meta_` + `tid`/`slot_refs` antes de `report_device_removed_locked()`; `wait_slot_locked()` devolviendo `bool` y `s_exec_timeout_logged` separado de `s_exec_dred_dumped`; limpieza de `exec_gfx_consts` y `shared_lock` en `dx12_pipeline_cache.cpp`.
  - `src/gpu_dx12/` (Grupo C): `rs_directly_indexed` en `dx12_com_wrappers.h` / `dx12_objects_x.cpp`, propagacion `bound_cbv_heap` en `dx12_cmdlist_record.{h,cpp}`, mapeo `bindless_sgpr = s[7]` y `tgid_base = s[8]` en `dx12_cmdlist_draw.cpp`, y `GuestDescKind::Img1dSrv` en `dx12_descriptors.{h,cpp}` + `dx12_slot70.cpp`.
  - `src/gpu_dx12/` (StageInspector y estabilizacion): tolerancias UNORM 8-bit (`1/255 + 1e-4`) y `R10G10B10A2` (`1/1023 + 1e-4`), `stage_tex_pool_` (max 8), guarda `captured_frame == current_frame_`, auto-probe en `StageViewMode::Normal` sin `MENDOZA_FORCE_3D_VIS=1` y liberacion inmediata post-probe en `dx12_stage_inspector.{h,cpp}`; liberacion de recursos GPU previa a `Dx12PipelineManager::shutdown()` en `d3d12_device_dx12.cpp`; caps `PrivRAM` (`14900/15150/15300/15450 MB`), `EmptyWorkingSet` por `rss_after_trim_mb >= 15200 MB` y bloqueo de `drain_retired_deferred()` bajo `is_cmd_list_recording()` en `dx12_memory.cpp`; `cold_dxc_throttled` en `dx12_pipeline.{h,cpp}` + `dx12_bink_overlay.cpp`.
- Archivos afectados: `CMakeLists.txt`, `tools/cl_oemcp_launcher.cmd`, `tools/dxil_microtest.cpp`, `src/shader_dxil/dxil_compiler.{h,cpp}`, `src/shader_dxil/hlsl_emitter.cpp`, `src/shader_dxil/hlsl_emitter_mesh.cpp`, `src/shader_dxil/rdna2/rdna2_decoder.cpp`, `src/shader_dxil/rdna2_ir.{h,cpp}`, `src/gpu_dx12/d3d12_device_dx12.cpp`, `src/gpu_dx12/dx12_bink_overlay.cpp`, `src/gpu_dx12/dx12_cmdlist_draw.{h,cpp}`, `src/gpu_dx12/dx12_cmdlist_record.{h,cpp}`, `src/gpu_dx12/dx12_com_wrappers.h`, `src/gpu_dx12/dx12_descriptors.{h,cpp}`, `src/gpu_dx12/dx12_memory.cpp`, `src/gpu_dx12/dx12_objects_x.cpp`, `src/gpu_dx12/dx12_pipeline.{h,cpp}`, `src/gpu_dx12/dx12_pipeline_cache.cpp`, `src/gpu_dx12/dx12_slot70.cpp`, `src/gpu_dx12/dx12_stage_inspector.{h,cpp}`.
- Verificacion:
  - Build y verificacion estatica: `0` `[TEMP-DIAG-*]` en `src/` y `tools/`, `build-relwithdebinfo` `0` errores (19/19 targets), `#deps 324..403 (VALID)` en `.ninja_deps` con `0` `.obj` desfasados, paridad SHA-256 unica (`raiz == build-relwithdebinfo\bin\mendoza_gtavi.dll`): `6A9E42D5591E5C30E462D334E93516D4869AAB6A43B2D720E893FD527EF7A4ED` (`4 030 464 B`).
  - `mendoza_dxil_microtest.exe`: `22/22 PASS` + `4` fallbacks firmados (`ABI 0x4D33000Fu`).
  - Verificacion DXIL y GPU (`.agent_bridge/fase16_v013/f16_probe.txt`): `cs_6_6_884b5f1452b1f80e_4d33000f.dxil` en `-O3` (`33 636 B`, `0` `@dx.nothing.a`) escribiendo datos reales en `S23[0x93]` (`0x1C634AC000`, `gpu_nz=465/447`); mega-CS `5579b367181821a0` en `-Od` (`3 039 740 B`).
  - Corrida A `gate2_clean` (`.agent_bridge/fase16_v013/gate2_clean/`, `225.36 s`, `frame=5152`, `w3d_f=91`, `0` extensiones): `OK 0x00000000`, `graceful/Goodbye`, `ERR=0`, `device_lost=0`, `InvDesc=0`, `up(ov=0 stalls=0 wraps=104)`, `deferred_native` drenando en `3 343..7 884`, `VRAM_total_peak=5 276.0 MB <= 7 054`, `PrivRAM_peak=15 757.4 MB <= 16 384`, `RSS_peak=13 169.5 MB <= 16 384`, `Atomic write 429.1 MB ok=1 err=0`, subtitulos `7/7` nitidos (`0` solapados, `verify_frame_005148.png`).
  - Corrida B `gate2_stage_probe` (`.agent_bridge/fase16_v013/gate2_stage_probe/`, misma DLL, `221.99 s`, `frame=5668`, `w3d_f=61`, `0` extensiones, `Stage View: 0: NORMAL` sin `MENDOZA_FORCE_3D_VIS=1`): `OK 0x00000000`, `graceful/Goodbye`, `ERR=0`, `device_lost=0`, `InvDesc=0`, `deferred_native` drenando en `5..11 137`, `VRAM_total_peak=5 457.0 MB <= 7 054`, `PrivRAM_peak=15 910.2 MB <= 16 384`, `RSS_peak=13 227.2 MB <= 16 384`, `stage_probe_f5624.json` (`depth=0.00%`, `gbuf0=0.00%`, `gbuf1=0.00%` con 0 falso positivo UNORM, `scenecolor=2.67% nan=0`, `post0=0.00%`), subtitulos `8/8` nitidos (`0` solapados, `verify_frame_005665.png`, nota puntual `up(ov=22 stalls=1)` en `frame=5595`).
  - Corrida C `gate1_debug` (`.agent_bridge/fase16_v013/gate1_debug/`, misma DLL, `MENDOZA_DX12_DEBUG=1`, `198.25 s`, `frame=8100`): `OK 0x00000000`, `graceful/Goodbye`, `0` `[D3D12-DEBUG][ERROR]`, `0` runtime warnings, `ReportLiveDeviceObjects` `0` objetos hijos fugados (`Live ID3D12Device Refcount: 3`), `0` DRED, `device_lost=0`, `InvDesc=0`, `overflows=0`, `VRAM_total_peak=1 677.0 MB`, `PrivRAM_peak=7 551.2 MB`, `RSS_peak=4 381.3 MB`, Bink2 4K `450/450` en `15.0 s` a `62.1 FPS` (`avg_last5=62.0`, `sk=0/0`), audio intacto (`sa err=0`, `xapu 150/150`), `verify_frame_008100.png` limpio.
- Invariante anti-regresion: Mantener `last_submitted_gpu_fence()`, `pending_or_next_gpu_fence()` e `is_cmd_list_recording()` fuera de linea en `dx12_cmdlist_draw.cpp`; conservar `tools/cl_oemcp_launcher.cmd` en `CMakeLists.txt` y verificar `#deps > 0` en `.ninja_deps`; no ejecutar `drain_retired_deferred()` mientras `is_cmd_list_recording()` sea verdadero; liberar recursos GPU antes de `Dx12PipelineManager::shutdown()` cuando `!dev_lost`; conservar `is_giant_compute >= 384 KB` HLSL para proteger mega-CS en `-Od` y mantener `cs_884b5f1452b1f80e` en `-O3`; mantener `rs_directly_indexed` + desplazamiento `tgid_base + 1` en compute bindless; conservar las tolerancias UNORM y el pool acotado en `Dx12StageInspector`; y no exportar trabajos `cold_dxc_throttled` sin `inflight_cold_jobs` como compilacion activa al watchdog.
