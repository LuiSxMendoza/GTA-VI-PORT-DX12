# Bloqueos Superados — Mendoza | GTA VI (Backend DirectX 12 Nativo)

> **REGLA PERMANENTE DE GOBERNANZA (NO NEGOCIABLE):**
> 1. Este archivo es estrictamente *append-only*: toda sesión nueva debe leerlo al arrancar para no repetir hipótesis refutadas ni romper invariantes.
> 2. Prohibido cerrar una ronda con bloqueos resueltos o ejecutar `git commit`/`git push` sin actualizar en el mismo cambio `BLOQUEOS_SUPERADOS.md` y `SESION_ACTUAL.md` (más `ESTADO_PROYECTO.md`/`REPORTE_DX12.md`/`README.md` cuando cambie un hito).
> 3. Cada entrada debe registrar: síntoma, causa raíz comprobada (y descartes), fix/archivos, verificación medida e invariante anti-regresión.

Registro cronológico completo desde la mudanza al backend **DirectX 12 Nativo** (`M1–M2`) hasta el cierre de **Ronda 2d (`v0.11-dx12`, 2026-12-16)**. Todas las entradas tempranas anteriores al primer commit DX12 etiquetado (`200cf66`, `2026-12-14`) se reconstruyen fielmente a partir de `git log`, `REPORTE_DX12.md`, `ESTADO_PROYECTO.md`, `docs/RAGE_D3D12X_ABI.md` y el historial previo de este mismo archivo (marcadas explícitamente).

---

## I. Migración a DirectX 12 Nativo (`M1–M2`) `[reconstruido desde REPORTE_DX12 / RAGE_D3D12X_ABI]`

### 1. `[M1–M2]` Base DX12 Nativo (Agility SDK `618`), ABI D3D12.X, Detile GPU `SW_4KB_S` y Bink2 4K + Audio Inicial
- **Síntoma exacto:** Tras migrar fuera de Vulkan, el binario Scarlett (`game_scarlett_master.exe`) requería una capa nativa D3D12.X (`ID3D12DeviceX`, `DeviceSlot70`, `PresentX`, `xg_xs.dll`, `XCRDAPI.dll`) capaz de crear recursos, descifrar tiling `SW_4KB_S`, sostener `Bink2 4K` y audio sin slots COM sin implementar ni errores de validación.
- **Causa raíz comprobada (y descartes):** La ABI Scarlett usa slots COM propios (`CreateGraphicsPipelineStateX` slots 55/62, `DeviceSlot70` slot 70, `CreateCommittedResourceX` slot 127, `CreatePlacedResourceX` slot 133, `PresentX` slot 32, `Signal` Xbox slot 16, `IXGTextureAddressComputer` no-IUnknown con límite de 6 entradas de tiling en `0x1403442AF`), incompatibles con llamadas directas a `d3d12.dll` de PC sin traducción explícita de ABI y detiling GPU.
- **Fix y archivos tocados:** Backend nativo sobre Agility SDK `618` (`D3D12Core.dll 1.618.5.0`, `ID3D12Device10`, `EnhancedBarriers=TRUE`, DRED 1.2), `Dx12ResourceTracker`, `Dx12MemoryManager`, `Dx12DescriptorManager`, `DeviceSlot70`, `Dx12Detile` (`SW_4KB_S` en `cs_6_6` firmado `6 980 B`), `Dx12Swapchain` y `Dx12BinkOverlay` en `src/gpu_dx12/` + shims `d3d12_xs`/`xg_xs`/`xmem`/`XCRDAPI` en `src/shims/` y audio (`XAudio2Shim`, `XMA2`, `xapu.dll`, `chad.dll`) en `src/audio/`.
- **Verificación medida:** `[reconstruido desde REPORTE_DX12]` `DebugLayer: 0/0`, `GBV: 0/0`, `unimplemented_com_slots = []`, `detile_sw4kbs` (`cs_6_6`) operativo, Bink2 4K + audio inicial a `~60 FPS`, pico `1 713 MB` VRAM / `5 984 MB` RAM privada.
- **Invariante anti-regresión:** Mantener compatibilidad exacta de vtables D3D12.X documentada en `docs/RAGE_D3D12X_ABI.md`, `D3D12SerializeVersionedRootSignature` enmascarando flags Xbox a bits estándar (`& 0xFFF`) y tope de `<= 6` entradas en `XG::GetResourceTiling`.

---

## II. Lifter RDNA2→DXIL, Mesh Shaders y Primera UI Nativa (`M3–M4` + Rondas 1–9 pre-`v0.10-dx12`) `[reconstruido desde REPORTE_DX12 / BLOQUEOS_SUPERADOS]`

### 2. `[M3–M4]` Traductor Binario RDNA2 → IR SSA → HLSL SM 6.6 → DXIL y Mesh Shaders (`ms_6_6`)
- **Síntoma exacto:** Sin recompilación binaria de shaders RDNA2 (GFX10) de Xbox Scarlett a DXIL SM 6.6 firmado, ni los pases clásicos (`VS`/`PS`/`CS`) ni la geometría moderna 3D (`DispatchMesh`/`ExecuteIndirect`) podían ejecutarse en hardware DX12 de PC.
- **Causa raíz comprobada (y descartes):** Los PSOs de GTA VI entregan bytecode nativo RDNA2 dentro de blobs Scarlett (`0x4005D800` y variantes), incluyendo Mesh Shaders NGG (`S_SENDMSG(MSG_GS_ALLOC_REQ)`, `EXP_POS0`, `EXP_PARAM*`, `EXP_PRIM`) y acceso bindless SM 6.6.
- **Fix y archivos tocados:** Pipeline completo `rdna2_decoder` → `rdna2_cfg` → `rdna2_ir` → `hlsl_emitter` (`vs_6_6`, `ps_6_6`, `cs_6_6`, `gs_6_6`) y `hlsl_emitter_mesh` (`ms_6_6`) → `dxil_compiler` (DXC `1.8.2505.32` + `dxil.dll` signer) en `src/shader_dxil/`, ejecución `DispatchMesh` vía `ID3D12GraphicsCommandList6` + `ExecuteIndirect` en `src/gpu_dx12/dx12_cmdlist_draw.cpp`, `ID3D12PipelineLibrary1` persistente en `dx12_pipeline_cache.cpp` y suite `tools/dxil_microtest.cpp`.
- **Verificación medida:** `[reconstruido desde REPORTE_DX12]` `mendoza_dxil_microtest.exe` **`4/4 PASS`** (`VS=4 960 B`, `PS=4 400 B`, `CS=3 852 B`, `MS=4 152 B` + 4 fallbacks firmados), `DebugLayer: 0 err`, `DRED: 0`, `mesh = 2` iniciales.
- **Invariante anti-regresión:** Todo cambio en `src/shader_dxil/` exige `mendoza_dxil_microtest` `4/4 PASS` con firma DXIL válida (`verify_signed_dxil == true`) y gestión explícita de `kLifterAbiHash`.

### 3. `[M3–M4 / R1–R9]` Desbloqueo de Primera UI Nativa en `ppResources[0]` (`SELECTOR DE PERFIL (Y)` y `COPYRIGHT`)
- **Síntoma exacto:** Los pases de UI de Scaleform ejecutaban draws sobre `ppResources[0]` / `PRESENT_BB` sin producir vértices ni píxeles visibles correctamente proyectados.
- **Causa raíz comprobada (y descartes):** Faltaba mapear la ABI de Vertex Shader de Xbox (`cbuffer MendozaUserSgprs` `uint4[8]`, `IASetVertexBuffers`, prólogo de 24 B), bajar instrucciones RDNA2 críticas (`S_MOV_B64`, `S_BFE_*`, `VOP3P`, `MTBUF` GFX10) y soportar primitiva `D3D_PRIMITIVE_TOPOLOGY_RECTLIST` (enum `17` de Xbox inexistente en DX12 de PC) mediante Geometry Shader.
- **Fix y archivos tocados:** Emisión de `MendozaUserSgprs`, `MTBUF`, `S_MOV_B64`/`S_BFE_*`/`VOP3P` y primer GS `RECTLIST` (`gs_6_6`) en `src/shader_dxil/` y `src/gpu_dx12/dx12_pipeline.cpp` (`kLifterAbiHash = 0x4D330007u`).
- **Verificación medida:** `[reconstruido desde REPORTE_DX12]` UI nativa `SELECTOR DE PERFIL (Y)` (`f=2 017`) y `COPYRIGHT` (`f=2 880`) visibles en `ppResources[0]` con `InvDesc = 0`, `DebugLayer: 0 err`, `DRED: 0`.
- **Invariante anti-regresión:** Preservar `cbuffer MendozaUserSgprs` (`uint4 g_user_sgpr[8]`) en `cb0` y la emulación GS `RECTLIST` para topología Xbox `17`.

### 4. `[M3–M4 / R1–R9]` Presión de Memoria en `DeviceSlot70` (`-4.06 GB` VRAM y `-4.18 GB` RAM)
- **Síntoma exacto:** Al promover de forma ansiosa miles de recursos creados vía `DeviceSlot70`, el consumo escalaba a `5 990 MB` VRAM y `10 488 MB` RAM privada antes siquiera de salir del menú, amenazando el presupuesto de la RTX 3070 Ti 8 GB (`7 054 MB`).
- **Causa raíz comprobada (y descartes):** La mayoría de las vistas creadas por streaming en `DeviceSlot70` no se consumen inmediatamente en GPU; materializar slabs `DEFAULT` al crearlas desperdiciaba gigabytes de VRAM y RAM de respaldo.
- **Fix y archivos tocados:** *Lazy Promotion* en `src/gpu_dx12/dx12_slot70.cpp` y `src/gpu_dx12/dx12_resource_tracker.cpp` (`slabs: 16 → 0..1`, `promoted: 4 288 → 4`).
- **Verificación medida:** `[reconstruido desde REPORTE_DX12]` `VRAM_total` bajó de `5 990 MB` a `1 931–1 959 MB` (`-4.06 GB`) y `Private RAM` de `10 488 MB` a `6 308–6 599 MB` (`-4.18 GB`).
- **Invariante anti-regresión:** Mantener *Lazy Promotion* en `DeviceSlot70` y respetar siempre el presupuesto `VRAM <= 7 054 MB` / `RAM privada <= 16 384 MB`.

### 5. `[M3–M4 / R1–R9]` Cuello de `resolve_op_roots` (`6.26×`) y Corrupción de Índices Bindless (`Dynamic Descriptor Ring`)
- **Síntoma exacto:** Lecturas directas sobre memoria *Write-Combined* del Upload Ring hundían el rendimiento CPU en `resolve_op_roots`, mientras que índices de descriptor por encima de 16 bits provocaban `InvDesc > 0` / accesos fuera de rango en shaders de RAGE.
- **Causa raíz comprobada (y descartes):** Los shaders de RAGE enmascaran los índices dinámicos de descriptor con `S_AND_B32 s9, s9, 0xC000FFFF` (solo 16 bits bajos útiles: `[1..65 535]`); además, leer tablas desde memoria WC sin copia a stack L1 penalizaba en órdenes de magnitud cada draw.
- **Fix y archivos tocados:** Dynamic Descriptor Ring acotado estrictamente a `[1..65 535]` en `src/gpu_dx12/dx12_descriptors.cpp`; copia `local_tbl` en caché L1 anti-WC, `UploadedVbRange` e `ib_cache` en `src/gpu_dx12/dx12_cmdlist_draw.cpp`.
- **Verificación medida:** `[reconstruido desde REPORTE_DX12]` Aceleración `6.26×` en `resolve_op_roots` y **`InvDesc = 0`** sostenido en todas las corridas posteriores.
- **Invariante anti-regresión:** **Dynamic Descriptor Ring estrictamente dentro de `[1..65 535]`** (por `S_AND_B32 s9, s9, 0xC000FFFF`) y **mantener `local_tbl` anti-Write-Combined** al leer tablas del Upload Ring.

---

## III. Ciclo Nocturno `stable v0.10-dx12` (`2026-12-14`, commit `200cf66`, Rondas 1–13) `[reconstruido desde git log / REPORTE_DX12]`

### 6. `[v0.10-dx12 / R1]` Ceguera ante `[VEH-Breakpoint]` y Verificación de `XGameSave`
- **Síntoma exacto:** Los breakpoints `EXCEPTION_BREAKPOINT` dentro de `ntdll.dll` eran filtrados por módulo y quedaban sin stack walk ni minidump, mientras se desconocía si `XGameSave` completaba el guardado de `SettingsProfileSettings` tras Onboarding.
- **Causa raíz comprobada (y descartes):** `veh_handler.cpp` filtraba excepciones por módulo del ejecutable, ocultando corrupciones de heap detectadas dentro de `ntdll.dll`.
- **Fix y archivos tocados:** Eliminado filtro restrictivo en `src/diagnostics/veh_handler.cpp` con guarda atómica anti-reentrancia, tope de 2 `.dmp` con `EXCEPTION_POINTERS*` real y stack walk de 32 frames; logging con flush en `src/os_vfs/xgameruntime_shim.cpp`.
- **Verificación medida:** `[reconstruido desde REPORTE_DX12]` Trazas completas capturadas para `ntdll.dll+0x7F3A` y `XGameSave` verificado con `S_OK` en RAM al guardar `SettingsProfileSettings`.
- **Invariante anti-regresión:** Conservar captura VEH con `EXCEPTION_POINTERS*` real y tope de minidumps para evitar acumulación en `logs/`.

### 7. `[v0.10-dx12 / R2–R3]` Onboarding Inestable por Conteo de Frames y Latencia de `XInput` (`75.5 s → 18.73 s`)
- **Síntoma exacto:** La automatización de Onboarding dependía del número de frame (rompiéndose al variar los FPS) y el sondeo continuo de 4 slots `XInput` desconectados bloqueaba el hilo principal, alargando la intro Bink2 4K a `75.5 s`.
- **Causa raíz comprobada (y descartes):** `XInputGetState` sobre mandos desconectados incurre en latencia de kernel por llamada en Windows; dispararlo 4 veces por frame degradaba el *frame pacing*.
- **Fix y archivos tocados:** Migración de `InputBridge` a temporización por `steady_clock` desde `bink_end_frame` (`13/13` pasos deterministas: calibración, `COPYRIGHT`, casilla + `Confirmar` en `TÉRMINOS DEL SERVICIO`) y sondeo escalonado en `poll_xinput_locked()` (máx. 1 slot desconectado cada `2 000 ms`, `60 Hz` en slots conectados) en `src/input/input_bridge.cpp`.
- **Verificación medida:** `[reconstruido desde REPORTE_DX12]` `xinput_ms` bajó a `0.02–0.12 ms`, Bink2 4K bajó de `75.5 s` a `18.73 s` y Onboarding `13/13` pasó de forma 100% autónoma.
- **Invariante anti-regresión:** Mantener temporización de Onboarding por `steady_clock` y sondeo escalonado de slots `XInput` desconectados.

### 8. `[v0.10-dx12 / R4, R6]` Bink2 4K en Tiempo Real Exacto (`75.5 s → 15.00 s`, `450/450` @ `54.5–62.0 FPS`)
- **Síntoma exacto:** Incluso tras optimizar `XInput`, Bink2 4K tardaba `18.73–27.2 s` (`~27 FPS`) por subidas masivas redundantes en `DeviceSlot70` y recorridos `O(N)` del tracker de recursos.
- **Causa raíz comprobada (y descartes):** `decode_raw_sq_buf_rsrc()` aceptaba descriptores GFX10 V# inválidos/ruidosos generando `45–64 MB/submit` en `s70_vbuf`, y `Dx12ResourceTracker` recorría todos los recursos live (`6 600+`) por submit. *Descartado:* omitir `Dispatch`/`Copy*`/barreras/fences durante Bink2 (rompe integridad GPU y sincronización).
- **Fix y archivos tocados:** Validación estricta de V# GFX10 en `decode_raw_sq_buf_rsrc()` (`src/gpu_dx12/dx12_slot70.cpp`) y fast-path `O(1)`/`O(dirty)` con contadores atómicos y lista de VAs sucios en `src/gpu_dx12/dx12_resource_tracker.cpp`.
- **Verificación medida:** `[reconstruido desde git log 200cf66 / REPORTE_DX12]` `s70_vbuf` bajó de `45–64 MB` a `199–265 KB/submit` (`ops < 1 ms`); Bink2 4K **`15.00 s` exactos** (`450/450` @ `54.5–62.0 FPS`, `video_rendering_verified = true`, `0` drops) en `DEBUG=0` y `DEBUG=1`.
- **Invariante anti-regresión:** Durante Bink2 **NUNCA** omitir `Dispatch` (compute), `Copy*`, barreras ni `WriteBufferImmediate`/fences; conservar validación V# estricta y tracker `O(1)`/`O(dirty)`.

### 9. `[v0.10-dx12 / R5–R8]` `[VEH-Breakpoint] ntdll.dll+0x7F3A` (UAF `+0x1A4` en bloque `0x11A27`) — Mitigación Silenciosa
- **Síntoma exacto:** Corrupción de heap en `ntdll.dll+0x7F3A` causada por sobreescritura de 32 bytes (`MendozaPipelineStateX+0x10..+0x2F`, `magic="MENDOZA1"`) sobre un bloque liberado de tamaño `0x11A27` B.
- **Causa raíz comprobada (y descartes):** UAF en `+0x1A4` sobre bloques en el rango `[0x119C0..0x11A60]`. *Descartado:* activar Page Heap global (`gflags`) sobre `game_scarlett_master.exe` (riesgo inmediato de OOM en host de 24 GB). **Estado honesto:** mitigado silenciosamente, **NO** erradicado de raíz.
- **Fix y archivos tocados:** Aislamiento silencioso de heap para bloques `[0x119C0..0x11A60]` en `src/diagnostics/blk11a40_guard.{h,cpp}` (sin prefijos `[TEMP-DIAG-*]`).
- **Verificación medida:** `[reconstruido desde REPORTE_DX12]` **`0` `[VEH-Breakpoint]`** a lo largo de R8–R13 y en todas las corridas posteriores (`v0.10-dx12` y `v0.11-dx12`).
- **Invariante anti-regresión:** Conservar `blk11a40_guard` intacto hasta erradicar de raíz el UAF `+0x1A4`, y **NUNCA** activar Page Heap global (`gflags`).

### 10. `[v0.10-dx12 / R10]` `DXGI_ERROR_INVALID_CALL (0x887A0001)` y `device_lost` en Transición a Carga/3D
- **Síntoma exacto:** Al pasar de Onboarding a carga del mundo 3D, DirectX 12 devolvía `0x887A0001` (`DXGI_ERROR_INVALID_CALL`) disparando `device_lost`.
- **Causa raíz comprobada (y descartes):** `write_raw_buffer_uav()` y `write_raw_buffer_srv()` escribían `FirstElement`/offsets en vistas `R32_TYPELESS` RAW sin alinear estrictamente a múltiplos de 16 bytes exigidos por DX12.
- **Fix y archivos tocados:** Alineación estricta a 16 bytes en `write_raw_buffer_uav()` y `write_raw_buffer_srv()` en `src/gpu_dx12/dx12_descriptors.cpp`.
- **Verificación medida:** `[reconstruido desde REPORTE_DX12]` `device_lost = 0`, `0` errores `[D3D12-DEBUG]` en transición y mundo 3D.
- **Invariante anti-regresión:** Todo offset de buffer RAW UAV/SRV debe mantenerse alineado a 16 bytes.

### 11. `[v0.10-dx12 / R11]` Crash `0xC0000005` en `t = 200.3 s` (`MendozaFenceX` con `vtbl[31:0] == 0`)
- **Síntoma exacto:** Access Violation (`0xC0000005`) determinista a los ~`200.3 s` durante carga/3D al invocar un método sobre `MendozaFenceX` cuya mitad inferior de vtable había sido sobreescrita con `0`.
- **Causa raíz comprobada (y descartes):** Corrupción vecina en heap sobre el objeto `MendozaFenceX` y sobre estructuras de `MendozaCommandListX` cuando convivían en el heap estándar junto a escrituras `WriteValueImmediate`.
- **Fix y archivos tocados:** Aislamiento de cada `MendozaFenceX` en su propia página `VirtualAlloc(4096)`, guarda `[Dx12WviGuard]` en `src/gpu_dx12/dx12_queue_fence_x.cpp` y scratch inline en `MendozaCommandListX`.
- **Verificación medida:** `[reconstruido desde REPORTE_DX12]` `0` crashes `0xC0000005`, `0` AVs en corridas de 300 s, 360 s y 11m 25s.
- **Invariante anti-regresión:** Mantener cada `MendozaFenceX` aislado en página `VirtualAlloc(4096)` dedicada y conservar `[Dx12WviGuard]`.

### 12. `[v0.10-dx12 / R11]` Cajas Negras Opacas Detrás de Textos UI (Alpha Blending Nativo RDNA2)
- **Síntoma exacto:** Los glifos de Scaleform/Onboarding y menús aparecían encerrados en cajas negras opacas por falta de Alpha Blending en los PSOs creados desde blobs Scarlett `0x4005D800`.
- **Causa raíz comprobada (y descartes):** Los blobs Scarlett `0x4005D800` codifican `CB_BLEND0..7_CONTROL` en offsets `+0xD0..+0xEC` y `CB_TARGET_MASK` en `+0x78`, pero el parser dejaba `BlendEnable = FALSE` por defecto.
- **Fix y archivos tocados:** Decodificación real de `CB_BLEND0..7_CONTROL` (`+0xD0..+0xEC`) y `CB_TARGET_MASK` (`+0x78`) en `src/gpu_dx12/dx12_pipeline.cpp`.
- **Verificación medida:** `[reconstruido desde REPORTE_DX12]` Textos principales y botones limpios sin cajas negras (`r11_ui_blend.png`), `0` errores `[D3D12-DEBUG]` en `DEBUG=1`.
- **Invariante anti-regresión:** Nunca romper la decodificación de `CB_BLEND0..7_CONTROL` al tocar RTs de UI o formatos enteros (donde `BlendEnable` debe forzarse `FALSE` únicamente en RTs `UINT`/`SINT`).

### 13. `[v0.10-dx12 / R12–R13 + Corrida Manual 11m 25s]` Aceleración 3D (`-39×`), 6 Workers SJF y Estabilidad hasta Gameplay de Lucía
- **Síntoma exacto:** Al cruzar Onboarding y carga (~85 s), `exec_batch` 3D tomaba `2 319.77 ms` por frame y `real/draws` se estancaba en `9.2%`.
- **Causa raíz comprobada (y descartes):** Compilación síncrona/insuficiente de PSOs y sobrecosto de grabación por submit en el hilo ejecutor 3D.
- **Fix y archivos tocados:** Optimización de `exec_batch` (`src/gpu_dx12/dx12_cmdlist_draw.cpp`) y 6 workers SJF con deduplicación de stages y variantes asíncronas (`src/gpu_dx12/dx12_pipeline.cpp`, `dx12_pipeline_cache.cpp`).
- **Verificación medida:** `[reconstruido desde git log 200cf66 / REPORTE_DX12]` `exec_batch` 3D recortado **~39×** (`2 319.77 ms → p50 59.60 ms`, `f=6 840`, `16.4` avg / `29.6` max FPS en R12); R13 alcanzó `644` DXIL / `425` PSOs (`92` mesh) y `real/draws: 9.2% → 43.9%`; corrida manual de **11m 25s continuos** sobre `v0.10-dx12` llegó hasta el primer control jugable de Lucía (`Muévete con [L]` / `Mira alrededor con [R]` en `t=11:04`) con `0` crashes, `0` `[D3D12-DEBUG]` errors, `InvDesc = 0`, `6 700+` draws DX12 y `VRAM <= 3.9 GB`.
- **Invariante anti-regresión:** Mantener compilación asíncrona no bloqueante de PSOs y presupuestos `VRAM <= 7 054 MB` / `RAM <= 16 384 MB`.

---

## IV. Consolidación `pre-v0.11-dx12` y Fases 1–2 (`2026-12-15`, commit `8861f18`, Rondas 1–2c)

### 14. `[v0.11-dx12 / R1 + R2c]` Secuestro del Swapchain por TVs Bink2 In-World y Falso Veto a FMVs Art Deco `2560×1440`
- **Síntoma exacto:** En `t=05:30`, `09:26–11:02` y `11:12–11:24`, comerciales de TVs dentro del mundo (`Pindayho`, `rydeme`, `Eager Beaver Express`, `Chihuahua Hotdogs`, `1920×1088` / `736×1280`) disparaban `Bink2 Video: ACTIVE` tapando el gameplay a pantalla completa. Posteriormente, en R2b (`004937`/`005008`), el veto 3D llegó a marcar puntualmente un clip Art Deco `2560×1440` como `In-World TV suppressed`.
- **Causa raíz comprobada (y descartes):** `Dx12BinkOverlay` rastreaba una única instancia Bink2 sin distinguir FMVs fullscreen de texturas TV in-world; el bit 0 de `hdr_flags` discrimina de forma determinista ambos tipos (`bit 0 == 0`: FMV 4K `0xC04445A` y Art Deco `2560×1440` `0x44452`; `bit 0 == 1`: TVs in-world `1920×1088` `0x44453` y `736×1280` `0x444D3`). En R2b el veto por actividad 3D se aplicaba antes de autorizar `bit 0 == 0 && >= 2560×1440`.
- **Fix y archivos tocados:** Tabla thread-safe multi-instancia de hasta 8 handles `bnk` (`g_bink_movies`), liberación limpia en `BinkClose`, discriminador `hdr_flags` bit 0, `bink_is_authorized_fullscreen_fmv()` (`(hdr_flags & 1u) == 0u && y_w >= 2560u && y_h >= 1440u`), toggle `SDL_SCANCODE_F2` (`Auto / ForceOff / ForceOn`) y activación de `skip_hidden_gfx_draws` exclusivamente cuando el overlay fullscreen sustituye el blit (`src/audio/bink_video_bridge.h`, `src/audio/xaudio2_shim.cpp`, `src/gpu_dx12/dx12_bink_overlay.{h,cpp}`, `src/gpu_dx12/dx12_guest_blit.cpp`).
- **Verificación medida:** Gate 1 `DEBUG=1` Bink2 4K **`15.0 s`** @ **`61.9–62.0 FPS`**; Gate 2 confirma **`0` falsos vetos `2560×1440`** (`verify_frame_gate2_004860.png`) y **`In-World TV suppressed (1920x1088) x2`** activo en 3D (`verify_frame_gate2_005220.png`).
- **Invariante anti-regresión:** `skip_hidden_gfx_draws` **NUNCA** debe activarse con TV in-world ni en modo `ForceOff`; `(hdr_flags & 1) == 0 && >= 2560×1440` nunca debe ser vetado como TV in-world.

### 15. `[v0.11-dx12 / R1–R2]` Ghosting/Apilamiento de Subtítulos y `17 935` Clears Perdidos (`rtv_cap=0`, `dsv_cap=0`, `ops_trunc=0`)
- **Síntoma exacto:** Entre `t=03:20` y `09:13`, los subtítulos y créditos se apilaban sin limpiarse hasta cambio de capítulo; el runtime descartaba `17 935` clears (`19.3%`) por agotamiento de heaps RTV/DSV, truncamiento en `2048` ops y `bad_fmt=1 265`.
- **Causa raíz comprobada (y descartes):** `kRtvSlotsPerInFlight = 320`, falta de caché intra-submit de RTV/DSV en `Clear`/`Draw`/`DispatchMesh`/`ExecuteIndirect`, tope `kMaxOpsPerCmdList = 2048`, ausencia de copia por valor de `pRects` en `cmd_clear_rtv`, y `DXGI_FORMAT_R8_UINT (62)` rechazado por `sanitize_rtv_format`. *Descartado:* sintetizar `ClearRTV` artificiales desde `DiscardResource` (slot 55 se mantuvo solo en observación); también se verificó que `frames_overlapped = 8` de `subtitle_check` en R2b era un falso positivo por diálogos de 2 líneas.
- **Fix y archivos tocados:** Almacenamiento dinámico en `MendozaCommandListX` (`kMaxOpsPerCmdList: 2048 → 8192` en R1 y `32768` en R2d) con contador `ops_truncated`, copia por valor de `D3D12_RECT` en `cmd_clear_rtv`, expansión de heaps RTV (`2048/6144`) y DSV (`1024/3072`) + cachés intra-submit en `Clear`/`Draw`/`DispatchMesh`/`ExecuteIndirect`, y soporte de `DXGI_FORMAT_R8_UINT (62)` forzando `BlendEnable=FALSE` en RTs enteros (`src/gpu_dx12/dx12_cmdlist_record.{h,cpp}`, `dx12_cmdlist_x.cpp`, `dx12_cmdlist_draw.{h,cpp}`, `dx12_pipeline.cpp`, `tools/run_test.py --subtitles`).
- **Verificación medida:** `rtv_cap: 211 → 0`, `dsv_cap: 493 → 0`, `ops_trunc = 0`, `bad_fmt: 1 265 → 13..47`; subtítulos visualmente **100% limpios sin ghosting ni encime** verificados en `rt_0x1f94750000_3840x2160.png` y `verify_frame_gate2_{004937,005220,005263,004938}.png`.
- **Invariante anti-regresión:** Nunca almacenar `pRects` crudo del guest en ops grabados (copiar siempre por valor) y forzar `BlendEnable = FALSE` en RTs de formato entero (`UINT`/`SINT`) para `0` errores en `DEBUG=1`.

### 16. `[v0.11-dx12 / R1b–R2b]` Sonda `[RenderPassGraph]` (`ops=0`, Ruta Relativa, Re-Armado, `inf` y Metadatos)
- **Síntoma exacto:** En R1 el grafo `[RenderPassGraph]` reportaba `ops=0` y no escribía archivo JSON en disco; luego presentaba cascada de re-armado, `inf` inválido en JSON `clear_color` y `first_op`/`last_op`/`is_present` incompletos.
- **Causa raíz comprobada (y descartes):** `queue_present_x(frame)` llamaba `on_frame_begin(frame)` y `on_frame_end(frame)` en el mismo `PresentX` (capturando un intervalo vacío), y la ruta relativa `"logs/"` apuntaba al CWD del juego (`G:\GTA VI`) en lugar de `MENDOZA_LOG_DIR`/directorio de la DLL.
- **Fix y archivos tocados:** Invertido orden en `queue_present_x` (`on_frame_end(frame)` antes de `on_frame_begin(frame+1)`), guarda anti-rearmado, resolución absoluta vía `MENDOZA_LOG_DIR`/DLL dir, sanitización `inf/nan → 0`, separación de `first_op_idx`/`last_op_idx`/`is_present`, espera de fence de `direct_queue` antes del readback y soporte de triggers `MENDOZA_RENDERPASS_GRAPH_3D_OFFSET` / `MIN_MESH` / `MIN_REAL_MESH` (`src/gpu_dx12/dx12_render_pass_graph.{h,cpp}`, `dx12_queue_fence_x.cpp`).
- **Verificación medida:** JSONs válidos completos en disco (`render_pass_graph_f4995.json`, `f4928.json`, `f4797.json`, `f4939.json`, `f4840.json` con `3 359–9 394` ops) y `0` overhead con `MENDOZA_RENDERPASS_GRAPH=0`.
- **Invariante anti-regresión:** Siempre restaurar exactamente el estado de barrera previo de cada RT tras el readback de diagnóstico y mantener `0` overhead cuando esté desactivado.

### 17. `[v0.11-dx12 / R2]` Copias GPU→GPU Omitidas (`CopyResource` / `CopyTextureRegion`) en G-Buffers y Depth
- **Síntoma exacto:** El primer grafo (`f4995`) reveló que las 4 copias `COPY_RESOURCE` críticas de los 3 G-Buffers `2560×1440` + Depth se quedaban en ruta CPU-only (`executed=false`), dejando las texturas destino en GPU vacías.
- **Causa raíz comprobada (y descartes):** `CopyResource`/`CopyTextureRegion` no despachaban la copia GPU→GPU en el `ID3D12GraphicsCommandList`, y en `s93 #11278` el juego emitía una copia cruzada de planos (`fmt=19 R32G8X24_TYPELESS → fmt=39 R32_TYPELESS`) inválida en DX12 nativo.
- **Fix y archivos tocados:** Ejecución real GPU→GPU de `CopyResource` y `CopyTextureRegion` con barreras exactas `prev → COPY_SOURCE/COPY_DEST → prev`, `clear_dirty_flag(dst)` en `Dx12ResourceTracker` (evitando que un upload CPU posterior sobrescriba VRAM con ceros), validación estricta (`src != dst`, `Dimension`, `W×H×Depth`, `MipLevels`, `SampleDesc`, subrecursos y box) y omisión segura logueada (`[Dx12CopySkip]`) para copias incompatibles `fmt=19→39` (`src/gpu_dx12/dx12_cmdlist_x.cpp`, `dx12_cmdlist_record.{h,cpp}`, `dx12_cmdlist_draw.cpp`).
- **Verificación medida:** **`2 575` `CopyResource` GPU→GPU ejecutados** (`executed=true` verificado en RPG `#2835..#2837`, `#6436`), **`0` errores `[D3D12-DEBUG]`** en Gate 1 `DEBUG=1`.
- **Invariante anti-regresión:** Siempre invalidar el flag `dirty` de CPU→GPU del destino tras una copia GPU→GPU y validar compatibilidad de planos/formatos antes de emitir `Copy*` nativo.

### 18. `[v0.11-dx12 / R2–R2b]` Corte Diagonal `BL→TR` en `ppResources[0]` (`#6553`, `43.93% → 88.89%` Rectángulo Completo `3840×1920`)
- **Síntoma exacto:** En R13 y R2, un triángulo negro gigante diagonal `BL→TR` cortaba media pantalla (`nz%=43.93%`) sobre `ppResources[0]`.
- **Causa raíz comprobada (y descartes):** Doble causa verificada: (1) el GS `RECTLIST` original asumía orden fijo de vértices (`v3 = v[0]+v[2]-v[1]`), produciendo *bowtie*/culling cuando el orden variaba; (2) el pase final `#6553` (`pso=0xa47d5fedc32da71b`, `vs=0x7ce7f83cafdbe9d1`) es un VS fullscreen procedural sin VB que emite 3 esquinas `RECTLIST` `(-1,+1), (-1,-1), (+1,+1)` mientras el guest vincula `TRIANGLELIST (4)`. **Refutaciones clave:** (a) el campo `topology` del JSON RPG registra `op.topo` guest, no la topología efectiva; (b) `dxc -dumpbin` de `ps_6_6_bd583c4e7e686d1e_4d330008.dxil` probó que `#6553` es un **upscaler 5-tap + blue-noise dither opaco** (`2560×1440 → 3840×2160`) seguido de `#3358` (UI con blend) — **NO** debe llevar `BlendEnable`.
- **Fix y archivos tocados:** GS `RECTLIST` algebraico universal `"G3R2"` (hipotenusa en NDC `xy`, `v3 = v_a + v_b - v_right`, orden `(v_right, v_a, v_b, v3)` preservando winding, clave de `PipelineLibrary` rotada `G3R2_...`) en `src/gpu_dx12/dx12_pipeline.cpp`; detección **genérica sin hashes** `XboxPsoInfo::is_rectlist_vs` (escaneando `src[0..src_count-1]` para `VGPR0`) → `pso_prefers_rectlist()` → `cur_is_rectlist` en `src/shader_dxil/rdna2/rdna2_pso_parser.cpp` y `src/gpu_dx12/dx12_cmdlist_draw.cpp`.
- **Verificación medida:** Corte diagonal `BL→TR` **100% eliminado** (`nz%` de cobertura `2:1` subió de `43.926%` diagonal a `88.889%` rectángulo completo `3840×1920`, verificado en `verify_frame_gate2_{005008,005263,005443}.png` y `rt_0x1d27f60000_3840x2160.png`).
- **Invariante anti-regresión:** Prohibido añadir `BlendEnable` a `#6553` o hardcodear hashes para `RECTLIST`; cualquier cambio al GS `RECTLIST` debe rotar su clave en `ID3D12PipelineLibrary1`.

### 19. `[v0.11-dx12 / R2b–R2c]` Clasificación Errónea de Mesh PSOs (`0xcaa850ab099f7f80`) e Inanición SJF (`mesh: 12 → 192`)
- **Síntoma exacto:** `170` llamadas `DISPATCH_MESH` caían en fallback con `mesh = 12` estancado porque `0xcaa850ab099f7f80` se clasificaba como Compute, mientras `g_mega_shader_mtx` serializaba DXC a 1 hilo (`p50 = 42.8 s/shader`).
- **Causa raíz comprobada (y descartes):** En el blob Scarlett de `0xcaa850ab099f7f80`, un stub vacío temprano `q[5]` (`256 B`, `2` insts `S_INST_PREFETCH; S_ENDPGM`, `Unknown`) activaba `early_cs_only` y descartaba el Mesh Shader real en `q[13]` (`1 664 B`, `278` insts con `S_SENDMSG`/`EXP_PRIM`). *Descartado:* separar `SetPipelineState` en slots Graphics/Compute separados en `GuestCmdRecordBuffer` (D3D12 usa un único slot).
- **Fix y archivos tocados:** Regla general en `src/shader_dxil/rdna2/rdna2_pso_parser.cpp` (stubs `Unknown` de `<= 4` insts sin exports no disparan `early_cs_only`; Mesh real hasta `idx <= 16` se acepta), scheduler 6 workers (`4 Graphics/Mesh + 2 Compute`) con prioridad por demanda activa (`active_hits`, `pass_priority`) y concurrencia DXC adaptativa `1→3` en `THREAD_PRIORITY_LOWEST` (`src/gpu_dx12/dx12_pipeline.{h,cpp}`, `dx12_pipeline_cache.cpp`, `src/shader_dxil/dxil_compiler.cpp`).
- **Verificación medida:** **`mesh_stub = 0`**, Mesh PSOs compilados subieron **`12 → 122` (R2b) → `192` (R2c) → `217` (R2d)** (`×18`), `fail = 0`.
- **Invariante anti-regresión:** Nunca hardcodear hashes en `rdna2_pso_parser.cpp`; mantener un único slot de `SetPipelineState` conforme a D3D12.

### 20. `[v0.11-dx12 / R2b]` Bugs Reales del Lifter RDNA2→DXIL (`SDWA`, `S_BFM_B32`, `v[1]` PS) y Refutación de `ExecuteIndirect`
- **Síntoma exacto:** Al auditar el ISA de `PS_6553` (`0xbd583c4e7e686d1e`) se detectaron 3 bugs de traducción RDNA2→IR/HLSL; en paralelo, se sospechó erróneamente que `ExecuteIndirect` no resolvía PSOs por comando al ver `196/197` fallbacks en `f=4797`.
- **Causa raíz comprobada (y descartes):** (1) `rdna2_decoder`/`rdna2_ir` ignoraban la palabra `SDWA` (`extra0 == 1`) en `VOP1`/`VOP2`/`VOPC`, faltaba lowering de `S_BFM_B32` en `lower_sop2`, y `hlsl_emitter.cpp` dejaba `v[1] = 0` en el prólogo de `ShaderStage::Pixel`. (2) **Refutación comprobada:** `dx12_cmdlist_draw.cpp:2985-2987` **ya** llama `resolve_mesh_pso`/`resolve_graphics_pso` en cada `ExecuteIndirect` (D3D12 no cambia PSO por comando indirect); los fallbacks de `f=4797` provenían de disparo RPG temprano (`offset_3d=5`, `mesh=7`) + cola fría DXC tras el bump de ABI.
- **Fix y archivos tocados:** Soporte general `SDWA`, `S_BFM_B32`, inicialización de `v[1]` en prólogo Pixel y actualización `kLifterAbiHash: 0x4D330007u → 0x4D330008u` (`src/shader_dxil/rdna2/rdna2_types.h`, `rdna2_decoder.cpp`, `rdna2_ir.cpp`, `hlsl_emitter.cpp`, `dxil_compiler.h`).
- **Verificación medida:** `mendoza_dxil_microtest.exe` **`4/4 PASS`** (`abi = 0x4D330008`, firmado), **`1 034` DXIL ABI `0x4D330008`** cacheados en disco sin errores DXC (`fail = 0`).
- **Invariante anti-regresión:** Preservar `kLifterAbiHash = 0x4D330008u` intacto salvo bug comprobado en `src/shader_dxil/`; no reabrir la falsa pista de "PSO por comando en `ExecuteIndirect`".

### 21. `[v0.11-dx12 / R2c]` Erradicación Total del Fondo Verde Sólido `(0,207,0)` / `(0,80,0)` / `(0,231,0)`
- **Síntoma exacto:** En múltiples frames del prólogo/créditos (`005008`, `005263`, `005443`) aparecía un rectángulo 2:1 verde sólido `(0,207,0)` o `(0,80,0)` cubriendo el fondo.
- **Causa raíz comprobada (y descartes):** **Refutada** la sospecha sobre `#3343` `Post0` (`render_pass_graph_f4939.json` probó que `#3343` ejecuta `2/2` real con `nz = 0%` negro puro). La causa raíz real: los clips Art Deco `2560×1440` (`hdr=0x44452`) llaman `BinkPause(bnk, 1)` entre `0.35 s` y `1.74 s` antes de `BinkClose`, lo cual apagaba `Dx12BinkOverlay` y dejaba expuesto el quad YCbCr del propio motor leyendo planos `Y/Cr/Cb` en cero (`(0,0,0)` YCbCr → verde `(0,207,0)`).
- **Fix y archivos tocados:** `bink_is_artdeco_closing_hold()` en `src/audio/xaudio2_shim.cpp` retiene el último frame válido del clip `2560×1440` (`bit 0 == 0`, estrictamente `< 3840` para no afectar la intro 4K) durante el cierre pausado breve (`<= 2 500 ms` hasta `BinkClose`), y `is_bink_video_active()` restringido a `>= 3840` para no pausar workers durante clips Art Deco.
- **Verificación medida:** **`0` frames verdes `(0,207,0)`** en los 29 PNGs de Gate 2 R2c (`f=4678..5251`) y en Gate 2 R2d (`verify_gate2_f4846/f5400_world3d.png`); Gate 1 Bink2 4K intacto en **`15.0 s`** @ `62.0 FPS`.
- **Invariante anti-regresión:** `bink_is_artdeco_closing_hold()` debe excluir siempre vídeos `>= 3840` (intro 4K) y TVs in-world (`bit 0 == 1`).

---

## V. Ronda 2d Integrada (`2026-12-16`, `v0.11-dx12` — Fast-Path Compute, Fix `cs_hash=0` e Interceptor de 4 Etapas `F3`/`F4`)

### 22. `[v0.11-dx12 / R2d]` Inanición de `397` `cs_6_6` Cacheados en Disco (`DISPATCH` real `10.83% → 87.50%`)
- **Síntoma exacto:** En R2c existían `397` `cs_6_6` DXIL ya cacheados en disco (`<1 ms` cada PSO), pero solo se cargaron `cs = 54`, desplomando `DISPATCH` real a `10.83%` (`396/3 658`) y dejando sin ejecutar culling/indirect-args y deferred lighting.
- **Causa raíz comprobada (y descartes):** Los workers encargados de cache-hits hacían *work-stealing* sobre la cola fría DXC (`p50 = 42.8 s`, `max = 87.4 s`), quedando atrapados detrás de mega-shaders mientras cientos de `.dxil` ya listos en disco esperaban en cola.
- **Fix y archivos tocados:** Índice O(1) en memoria de los `.dxil` presentes en `%LOCALAPPDATA%\Mendoza\GTA_VI\shader_cache` (`abi = 0x4D330008`, `1 018 → 1 034` entradas, actualizado al escribir a disco sin I/O bajo lock) + **2 workers Fast-Path estrictamente aislados** (prohibido *work-stealing* de cola fría DXC) y prioridad Compute (`pass_prio = 4`) en `src/gpu_dx12/dx12_pipeline.{h,cpp}` y `dx12_pipeline_cache.cpp`.
- **Verificación medida:** En Gate 2 final (`f=4840` / `f=5400`), `DISPATCH` Compute real saltó de **`10.83%` → `87.50%`** (`3 410 / 3 897`), `cs` PSOs compilados subieron **`54 → 428` (`×7.93`)**, `fast = 809`, `mesh = 217`, `gfx = 180`, `draws_real = 53.45%`.
- **Invariante anti-regresión:** **PROHIBIDO** permitir que los workers del carril Fast-Path roben trabajos de la cola fría DXC.

### 23. `[v0.11-dx12 / R2d]` `498` `DISPATCH` (`1 158` Totales) en Fallback con `cs_hash = 0x0`
- **Síntoma exacto:** En `f4939`, `pso=0x1700a2b339b8c519` (×258), `pso=0xd006c63e5de92f56` (×240) y otros `DISPATCH` (`1 158` totales) caían en fallback reportando `cs_hash = 0x0`.
- **Causa raíz comprobada (y descartes):** `31` PSOs single-stage del motor Scarlett entregaban su bytecode en el slot `VS` (`PS = null`, `MS = null`) y eran despachados vía `Dispatch()`, por lo que el gestor de pipelines no los promovía a Compute (`cs_6_6`).
- **Fix y archivos tocados:** Regla general (sin hashes hardcodeados) en `src/gpu_dx12/dx12_pipeline.cpp` que promueve automáticamente a pipeline `cs_6_6` nativo cualquier PSO single-stage `VS-only` (`PS=null`, `MS=null`) invocado en `Dispatch()`.
- **Verificación medida:** **`cs_hash = 0x0` reducido a `0 / 3 897` (`-100%`)**, `31` PSOs promovidos automáticamente (`cs_prom = 31`), y los equivalentes a ambos PSOs objetivo (`cs=0x11c64ee22502cfb4` y `0xe96c16fd2db199cc`) ejecutaron **`405/405` + `227/227` = `100%` real (`fb=false`)**.
- **Invariante anti-regresión:** Mantener promoción general `VS-only → cs_6_6` al usarse en `Dispatch()` sin introducir listas de hashes hardcodeados.

### 24. `[v0.11-dx12 / R2d]` Stall de `27.7–30+ s` en Gate 1 `DEBUG=1` sobre `lib_mtx_` con Mega-Shaders `cs_6_6`
- **Síntoma exacto:** Tras poblar en disco mega-shaders `cs_6_6` (`522 KB–1.03 MB`) durante Gate 2, la corrida siguiente de Gate 1 `DEBUG=1` sufría bloqueos de `27.7–30+ s` en el hilo ejecutor.
- **Causa raíz comprobada (y descartes):** `process_job()` invocaba `LoadComputePipeline`/`CreateComputePipelineState` especulativos manteniendo bloqueado `lib_mtx_` durante decenas de segundos bajo `D3D12SDKLayers`, bloqueando `resolve_graphics_pso()` en el hilo ejecutor.
- **Fix y archivos tocados:** Omitir prebuild especulativo en `process_job()` cuando `debug_layer_enabled` está activo o el DXIL es `>= 256 KB`, y usar `std::try_to_lock` sobre `lib_mtx_` en el hilo ejecutor (`!allow_cold_compile`) en `src/gpu_dx12/dx12_pipeline.cpp`.
- **Verificación medida:** Gate 1 `DEBUG=1` final (`90.68 s`): `OK (0x00000000)`, `f=3 360`, **`61.9 FPS`** (`max=62.0`), Bink2 4K **`15.0 s`**, **`0` `[D3D12-DEBUG][ERROR]`**, **`0` `[D3D12-DEBUG][WARNING]`**, `0` DRED, `InvDesc = 0`, `VRAM = 1 697 MB`.
- **Invariante anti-regresión:** Nunca retener `lib_mtx_` en precompilaciones especulativas bloqueando al hilo ejecutor (`try_to_lock` obligatorio en ruta caliente).

### 25. `[v0.11-dx12 / R2d]` Ceguera Inter-Etapa (`Depth`/`GBuf0`/`SceneColor`/`Post0`) y Aislamiento de Causa Raíz de Pantalla Negra 3D
- **Síntoma exacto:** En R2c, `GBuf0` (`0x1f52d30000`) quedó expulsado del tope `cap=16` de `rt_samples` y no había visibilidad en vivo ni readback de `ExecuteIndirect` para determinar en qué etapa nacían o morían los píxeles 3D.
- **Causa raíz comprobada (y descartes):** Faltaba inspección post-productor de las 4 etapas críticas (`Depth`, `GBuf0`/`GBuf1`, `SceneColor`, `Post0`) y readback de los buffers `ExecuteIndirect`. Al habilitarlos en R2d, **se probó con evidencia dura** que los píxeles 3D nunca llegan a nacer (`non_clear_pct = 0.00%`, `min=0, max=0, nan=0, inf=0` desde Etapa 1 `Depth` y Etapa 2 `GBuf0`), aislando dos bloqueos exactos para Ronda 2e: (1) en `125/128` probes de `ExecuteIndirect` (`84/96` en `GBuf0` con `gpu_count=1` y `32/32` en `Depth`), `arg_dwords` llega con `ThreadGroupCountX = 0` (`[0,0,0,0]`/`[0,1,1,0]`); y (2) `88` `DISPATCH_MESH` *directos* reales en `GBuf0` + `8` `DRAW`/`DRAW_INDEXED` directos reales en `SceneColor` tampoco rasterizaron píxeles (sospecha activa en ABI/prólogo Mesh `s[12..14]` y root args).
- **Fix y archivos tocados:** Nuevo módulo `src/gpu_dx12/dx12_stage_inspector.{h,cpp}` (`F3` modos `0..6`, `F4` / `MENDOZA_STAGE_PROBE=1`, `0` overhead en `F3=0`, copia `DEPTH` `R32G8X24_TYPELESS` + SRV `R32_FLOAT_X8X24_TYPELESS` `PlaneSlice=0`, remapeos Reverse-Z/Reinhard `×4`/NaN-magenta y métricas en HUD ImGui), `dx12_render_pass_graph.{h,cpp}` ampliado (`rt_samples 16 → 32` con prioridad estructural + `128` `indirect_probes` con detección estricta MRT `num_rtvs >= 2`) y `kMaxOpsPerCmdList = 32768u` (`dx12_cmdlist_record.h`, `dx12_cmdlist_draw.{h,cpp}`, `dx12_bink_overlay.cpp`, `dx12_guest_blit.cpp`, `CMakeLists.txt`).
- **Verificación medida:** Stage Inspector `DEBUG=1` (`17.65 s`): **`0` `[D3D12-DEBUG][ERROR]`** (`stage_probe_debug_f45.json`); Gate 2 `DEBUG=0` (`f=4840`): `rt_samples = 32` (incl. `GBuf0`/`GBuf1`/`Depth`/`SceneColor`/`Post0`/`present_src_va`), `ops_trunc = 0`, `stage_quad_2x2.png` + 5 PNGs + `stage_probe_f4840.json` + `128` `indirect_probes` archivados en `.agent_bridge/r2d_v011/`.
- **Invariante anti-regresión:** Mantener **`0` overhead** en `Dx12StageInspector` cuando `F3 == 0 (NORMAL)` sin probe activo, restaurar siempre la barrera previa tras cada copia de inspección, usar estrictamente `DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS` (`PlaneSlice=0`) para el SRV de `DEPTH` `fmt=19`, y conservar `rt_samples >= 32` con prioridad estructural.
