# Plan de Arquitectura DirectX 12 Nativo — Mendoza | GTA VI

> **Estado:** Esqueleto C++20 limpio y compilable (`build-relwithdebinfo`, `exit=0`, `0` referencias a Vulkan/SPIR-V).  
> **Documento de entrada obligatorio:** [`docs/RAGE_D3D12X_ABI.md`](docs/RAGE_D3D12X_ABI.md).  
> **Objetivo:** Sustituir el puente previo DX12.X→Vulkan/SPIR-V por una capa de traducción **D3D12.X → DirectX 12 nativo (Agility SDK 1.618.5) + RDNA2 → DXIL (SM 6.6+)** diseñada específicamente para los requisitos reales de RAGE / GTA VI en hardware PC discreto.

---

## 0. Línea Base de Hardware y Entorno Verificado

Datos medidos directamente mediante `ID3D12Device::CheckFeatureSupport` en la máquina objetivo:

| Parámetro | Valor verificado | Implicación arquitectónica |
|---|---|---|
| GPU / Driver | `NVIDIA GeForce RTX 3070 Ti` (`32.0.16.2147`) | Arquitectura Ampere discretizada (`UMA=0`, `CacheCoherentUMA=0`). |
| Memoria | `8 017 MB` VRAM dedicada (cap estricto **`7 054 MB`**) · `24 GB` RAM host (cap emulador **`16 384 MB`**) | Política estricta de presupuestos VRAM/RAM, evicción LRU y cero copias redundantes. |
| Shader Model / Wave | **SM 6.8 (`0x68`)** · `WaveOps=1` · `WaveLaneCount=32` · `Int64ShaderOps=1` · `Native16Bit=1` | Bindless nativo SM 6.6 (`ResourceDescriptorHeap[]`), paridad 1:1 con RDNA2 Wave32; emulación explícita para shaders Wave64. |
| Tiers D3D12 | `ResourceBindingTier=3`, `ResourceHeapTier=2`, `TiledResourcesTier=4`, `MeshShaderTier=1`, `ConservativeRast=3` | Sin límites artificiales de descriptores; Mesh Shaders nativos y heaps mixtos buffer+textura. |
| Agility SDK / Barriers | Agility SDK **`1.618.5`** (`D3D12Core.dll`, `d3d12SDKLayers.dll`) · `EnhancedBarriers=1`, `RelaxedFormatCasting=1` | Mapeo 1:1 de `Enhanced Barrier` (slot 146) y aliasing de formatos DXGI sin recrear vistas/recursos innecesarios. |
| Toolchain DXIL | Windows SDK `10.0.26100.0` (`dxc.exe`, `dxcompiler.dll`, `dxil.dll` **`1.9.2602.17`**) | Compilación y firma DXIL in-process sin dependencias externas de compilación offline obligatoria. |
| Importación SysMem | `OpenExistingHeapFromFileMapping = S_OK`, `GPUUploadHeapSupported = 0` | En M1–M2 se utiliza Upload Ring con fence estricta + Heaps `DEFAULT` en VRAM; `OpenExistingHeapFromFileMapping` queda opt-in en M2 únicamente sobre bloques fijos de `g_phys_section` bajo `ID3D12Debug6` + GBV. |

---

## Pilar 1 — Capa COM D3D12.X → DirectX 12 Nativo + Agility SDK

### 1.1 Inicialización y Enlace con Agility SDK (1.618.5)
- **Carga programática obligatoria (sin confiar en exports en DLL):** Windows solo lee `D3D12SDKVersion`/`D3D12SDKPath` del `.exe` huésped (`game_scarlett_master.exe` no los exporta), por lo que `mendoza_gtavi.dll` **NO** confía en exports de DLL. El runtime carga Agility SDK 1.618.5 explícitamente mediante `D3D12GetInterface(CLSID_D3D12SDKConfiguration, ...)` → `ID3D12SDKConfiguration1::CreateDeviceFactory(618, "<dir_mendoza>\\D3D12\\", ...)` (con fallback a `".\\D3D12\\"` cuando el ejecutable y `D3D12\` comparten carpeta, o exports en el launcher `.exe` si corre in-process).
- Configurar `ID3D12Debug6` (`MENDOZA_DX12_DEBUG=1`), GBV opcional (`MENDOZA_DX12_GBV=1`) y DRED (`ID3D12DeviceRemovedExtendedDataSettings1`, activado por defecto en `RelWithDebInfo`) vía `ID3D12DeviceFactory::GetConfigurationInterface(...)` antes de `CreateDevice`.
- Verificar y registrar en el log de arranque: `ID3D12Device10`, `EnhancedBarriersSupported == TRUE`, y versión real en memoria del módulo `D3D12Core.dll` (`1.618.5`).
- **Despliegue CMake sin rutas hardcodeadas:** Prohibido hardcodear rutas `H:\Archivos de Programa\...` en `CMakeLists.txt`. Se expone la variable cacheada `MENDOZA_AGILITY_SDK_DIR` (con fallback a `$ENV{MENDOZA_AGILITY_SDK_DIR}`) que copia automáticamente `D3D12Core.dll` y `d3d12SDKLayers.dll` hacia `<bin>/D3D12/` (y `<repo>/D3D12/` en `RelWithDebInfo`).
- Crear tres colas nativas (`DIRECT`, `COMPUTE`, `COPY`) en `Dx12Context` más un `IDXGISwapChain4` (`DXGI_SWAP_EFFECT_FLIP_DISCARD`, `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING`, triple buffering).

### 1.2 Wrappers COM Fieles a la ABI Empírica de RAGE
Cada objeto COM expuesto al guest (`MendozaDevice`, `MendozaCommandQueue`, `MendozaCommandList`, `MendozaFence`, `MendozaResource`, `MendozaDescriptorHeap`, `MendozaPSO`) conserva exactamente las vtables documentadas en `docs/RAGE_D3D12X_ABI.md`, traduciendo de forma directa y sin capas intermedias pesadas:

| Superficie D3D12.X (Guest) | Traducción DirectX 12 Nativa (Host) | Ganancia frente al backend Vulkan previo |
|---|---|---|
| `CommandList::DispatchMesh` (slot 129) | `ID3D12GraphicsCommandList6::DispatchMesh` | Ejecución nativa sin emulación/reempaquetado SPIR-V de meshlets. |
| `CommandList::ExecuteIndirect` (slot 61) | `ID3D12GraphicsCommandList::ExecuteIndirect` (incl. `DISPATCH_MESH`) | Soporte nativo de `pArgumentBuffer` + `pCountBuffer` GPU-driven sin readback a CPU. |
| `CommandList::Barrier` (slot 146) | `ID3D12GraphicsCommandList7::Barrier` (Enhanced Barriers) | Eliminación del tracking manual de layouts Vulkan y barreras globales sobredimensionadas. |
| `CommandList::WriteValueImmediate` (slot 71) | `ID3D12GraphicsCommandList2::WriteBufferImmediate` | Sincronización fina GPU-side 1:1 en buffer mapeado. |
| `CommandList::CopyMemoryToMemory` (slot 62) | `CopyBufferRegion` resolviendo VA origen/destino | Copia directa GPU→GPU sin rebotes a staging CPU. |
| `CommandList::AllocateUploadMemory` (slot 148) | Subasignador lineal por frame en ring-buffer `UPLOAD` persistente | Latencia $O(1)$ sin bloqueos (`atomic` / allocator por command list). |
| `CommandQueue::Signal` (slots 14/16) + `Fence::GetCompletedValuePtr` (slot 12) | `ID3D12Fence` nativo + sombra atómica `uint64_t` actualizada por evento/completion | Soporta lecturas directas por puntero del motor sin romper sincronización. |
| `CommandQueue::PresentX` (slot 32) | Blit/copia del backbuffer `ppResources[0]` al backbuffer de `IDXGISwapChain4` + ImGui en el mismo pass | Presentación única en el hilo de render (sin hilo secundario peleando con RenderDoc). |
| `Device::GetResourceAllocationInfo[1]` (slots 25/108) | Cálculo unificado desde `scarlett_texture_layout.h` | Paridad exacta con `xg_xs.dll` y límite de 6 entradas de `GetResourceTiling`. |

---

## Pilar 2 — Memoria Unificada Xbox (16 GiB UMA) → PC Discreto (8 GB VRAM / 24 GB RAM)

Xbox Scarlett expone 16 GiB de memoria física compartida CPU/GPU con páginas de 64 KiB y aliasing libre de direcciones virtuales. En una RTX 3070 Ti (`UMA=0`, `GPUUploadHeapSupported=0`), copiar ciegamente todo a VRAM agota los `7 054 MB` y desbordaría la RAM del host. Se adopta una **arquitectura de memoria en 2 niveles**:

### 2.1 Nivel 1 — Staging Seguro en M1–M2 (Upload Ring + Fence Estricta) y Ruta Opt-In M2 (`g_phys_section`)
- **Prohibición de `OpenExistingHeapFromAddress` sobre placeholders transitorios (M1–M2):** `memory_emulation.cpp` divide, desmapea y remapea arenas placeholder de 40 bits (`VirtualAlloc2` / `MapViewOfFile3` / `UnmapViewOfFile2`) dinámicamente. Usar `OpenExistingHeapFromAddress` sobre vistas transitorias introduce carreras de invalidación de páginas y `DEVICE_REMOVED`. Por ello queda **prohibido** en M1–M2.
- **Camino por defecto M1–M2 (estable y determinista):**
  - **Upload Ring (`D3D12_HEAP_TYPE_UPLOAD`) con fence estricta por frame-in-flight:** todo tráfico CPU→GPU (planos Bink2, constantes dinámicas, uploads de buffers/texturas y `AllocateUploadMemory`) se subasigna linealmente en un ring buffer persistente reciclado únicamente tras completar el `ID3D12Fence` asociado, copiando hacia recursos `D3D12_HEAP_TYPE_DEFAULT` en VRAM.
  - **Ruta opt-in en M2 (`MENDOZA_DX12_ZERO_COPY_SECTION=1`):** `OpenExistingHeapFromFileMapping` queda reservado exclusivamente como optimización opt-in en M2 sobre bloques fijos dedicados de `g_phys_section` (nunca sobre placeholders transitorios), validado obligatoriamente bajo `ID3D12Debug6` + GPU-Based Validation (`MENDOZA_DX12_GBV=1`).
- Se preservan los puntos de sincronización ya cableados en `memory_emulation.cpp`:
  - `begin_host_unmap(va, len)` / `end_host_unmap(va, len)`: barrera lectores/escritores que drena colas GPU y bloquea nuevas importaciones del rango antes de `UnmapViewOfFile2`.
  - `evict_host_imported_buffers_sync(va, len)` y `defer_host_virtual_free(ptr, len, frame)`: difiere `VirtualFree` hasta que el `ID3D12Fence` del último frame usuario haya completado.

### 2.2 Nivel 2 — Promoción a VRAM Dedicada (`DEFAULT`) y Gestión de Presupuesto (`7 054 MB`)
- **Promoción automática a VRAM (`D3D12_HEAP_TYPE_DEFAULT`, `ResourceHeapTier=2`):**
  - Todos los `RTV`, `DSV`, `UAV` de escritura intensiva (G-Buffer, Hi-Z, sombras, indirect counters) y texturas BCn/deswizzled muestreadas repetidamente.
  - Subasignador buddy/slab en heaps `DEFAULT` de `64 MiB` con soporte de **aliasing** para render targets transitorios de RAGE (`D3D12_BARRIER_ACCESS_NO_ACCESS` / `DISCARD` al reasignar VA).
- **Guardia de presupuesto VRAM (`<= 7 054 MB`) y RAM (`<= 16 384 MB`):**
  - Consulta por frame a `IDXGIAdapter3::QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL)`.
  - Si el uso supera el **85% del cap (`~6 000 MB`)**: cola LRU de texturas frías (> 120 frames sin uso) se degrada vía `ID3D12Device::Evict` o se libera su copia VRAM manteniendo la fuente autoritativa en memoria unificada del guest (`xmem.dll`) para re-upload transparente bajo demanda.

### 2.3 Detiling `SW_4KB_S` en GPU
- `scarlett_texture_layout.h` calcula offsets/mip-tails exactos (`SW_4KB_S` y `LINEAR`).
- Cuando CPU (`xg_xs::CopyIntoSubresource`) o `DStorage`/`BCPack` escribe bytes tiled `SW_4KB_S` en memoria guest, el recurso queda marcado *dirty* y se dispara un **Compute Shader DXIL de deswizzle** (en `COMPUTE`/`DIRECT` queue) leyendo por defecto desde el **Upload Ring / staging buffer (`D3D12_HEAP_TYPE_UPLOAD`)** hacia la textura `DEFAULT` de Nivel 2 (y únicamente desde sección fija dedicada opt-in si `MENDOZA_DX12_ZERO_COPY_SECTION=1`), evitando cuellos de botella de CPU en streaming de mundo abierto y eliminando cualquier dependencia de `OpenExistingHeapFromAddress` sobre placeholders transitorios.

### 2.4 Resolución Rápida de GPU VA (`Dx12ResourceTracker`)
- Índice sharded por bloques de 64 KiB + interval tree ordenado por VA con `std::shared_mutex` (camino de lectura sin contención): resuelve cualquier GPU VA guest de 48 bits a `{ ID3D12Resource*, base_va, offset, size, state_flags }` en $O(1)$ amortizado.

---

## Pilar 3 — Bindless SM 6.6+, `DeviceSlot70` y Descriptores Hardware (`T#`/`V#`/`S#`)

Uno de los mayores cuellos de botella del backend Vulkan era traducir el modelo bindless puro de RAGE (copias `vmovups` de descriptores de 32 bytes hacia CBVs) a `VkDescriptorSet`s y Device Address sintéticos. En DirectX 12 SM 6.6+ la correspondencia es casi nativa:

### 3.1 Heaps Globales Shader-Visible (Resource Binding Tier 3)
- **Heap único `CBV_SRV_UAV` shader-visible:** `524 288` slots (dividido en región persistente de `393 216` slots manejados por free-list generacional + anillo dinámico por frame de `131 072` slots para descriptores efímeros/raw).
- **Heap único `SAMPLER` shader-visible:** `2 048` slots deduplicados por hash de `D3D12_SAMPLER_DESC`.
- **Root Signature global fija** compilada con `D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED | D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED`:
  - `Param 0`: 32 Root Constants (128 bytes) para user-SGPRs de RDNA2, índices base de tablas y metadata de draw/indirect.
  - `Param 1..4`: Root CBVs (`b0..b3`) para los constant buffers raíz vinculados por `SetGraphics/ComputeRootCBV`.
  - `Param 5..6`: Root SRV/UAV auxiliares para buffers bindless globales (tabla de redirección de GPU VA → `heap_idx` y argumentos indirectos).

### 3.2 Contrato de `DeviceSlot70` (`+0x230`) y `MendozaGuestDesc` (Validación Estricta y Fallback Seguro)
1. Cuando RAGE llama a `DeviceSlot70`, `CreateSRV`, `CreateUAV` o `CreateCBV`, el gestor resuelve el recurso/VA, crea la vista real DX12 en el slot `heap_idx` del heap global (`0 < heap_idx < kMaxHeapSlots`) y escribe el `MendozaGuestDesc` de **32 bytes** en `dest.ptr`:
   - `magic_kind` (`0x4D445340 | kind`, donde `kind` está en `0x0..0xF`), `heap_idx` (`uint32_t`), `gpu_va` (`uint64_t`), `resource_ptr` (`uint64_t`), `aux_stride_fmt` (`uint64_t`).
   - El **slot `0`** de los heaps globales `CBV_SRV_UAV` y `SAMPLER` queda reservado permanentemente como **descriptor nulo válido** (SRV/UAV/CBV/Sampler nulo de lectura segura).
2. Cuando el motor copia esos 32 bytes con `vmovups` a cualquier tabla bindless en un CBV/Buffer (`cbv[tbl] + slot * 0x20`), el `heap_idx` viaja intacto junto con el descriptor.
3. **Validación en consumo (`M2–M3`, CPU y shader DXIL):** antes de indexar `ResourceDescriptorHeap[heap_idx]` (o `SamplerDescriptorHeap[samp_idx]`), se valida obligatoriamente:
   - `(magic_kind & 0xFFFFFFF0u) == 0x4D445340u` (coincidencia de firma mágica válida), y
   - `heap_idx < kMaxHeapSlots` (bounds-check estricto contra la capacidad del heap).
   - Ante cualquier descriptor corrupto, no inicializado o fuera de rango, el acceso se redirige de forma determinista al **descriptor nulo slot `0`** e incrementa un **contador atómico de diagnóstico** (`invalid_guest_desc_count`, reportado en telemetría y `FrameDump`) para impedir lecturas OOB y `DXGI_ERROR_DEVICE_REMOVED`.

### 3.3 Fallback para Descriptores Raw Hardware (`SQ_IMG_RSRC` / `SQ_BUF_RSRC`)
- Si un shader o buffer contiene un descriptor AMD raw (`magic_kind` no coincide con `0x4D44534x`), un paso ligero de resolución de tabla / fallback decodifica `SQ_BUF_RSRC` (VA 48-bit, `stride`, `num_records`, `IMG_FORMAT`) o `SQ_IMG_RSRC` (`base256 << 8`, `w`, `h`, `type`), lo promueve a un slot en el anillo dinámico del heap y cachea la traducción por hash de los 8 DWORDs.

---

## Pilar 4 — Pipeline de Traducción de Shaders: RDNA2 → IR SSA → HLSL → DXIL (SM 6.6+)

### 4.1 Frontend Reutilizado (`src/shader_dxil/rdna2/`)
Se conserva el 100% del frontend ya probado contra binarios reales de GTA VI:
- `rdna2_pso_parser.*`: extracción segura dentro de la ventana de 17 qwords, detección del prólogo Scarlett de 36 B, clasificación `VS`/`MS`/`PS`/`CS` y desempaquetado `FSSM`/`XBCH` (`ISG1`/`OSG1`).
- `rdna2_decoder.*`: decodificación completa de ISA `gfx1030`.
- `rdna2_shader_hash.cpp`: hash FNV-1a 64-bit determinista.

### 4.2 Arquitectura del Traductor (`src/shader_dxil/`)
**Decisión arquitectónica:** traducir `Rdna2DecodedProgram` → **IR SSA estructurado** → **HLSL SM 6.6** → compilación in-process con **`dxcompiler.dll` (`IDxcCompiler3`, v1.9.2602.17)** + firma automática con **`dxil.dll`**.

*Justificación frente a emisión directa de bitcode LLVM 3.7:*
1. DX12 en Windows exige binarios DXIL firmados y validados por `dxil.dll` (cualquier anomalía en metadatos LLVM 3.7 rechaza el PSO de inmediato).
2. `dxcompiler.dll` aplica optimizaciones de producción (DCE, CSE, SROA, scalarización, eliminación de copias temporales de VGPR/SGPR) que reducen drásticamente la presión de registros en NVIDIA Ampere.
3. El HLSL intermedio es inspeccionable en disco (`MENDOZA_DUMP_HLSL=1`) y depurable directamente en RenderDoc/PIX.

```
[ISA RDNA2 (gfx1030)]
   │  rdna2_decoder.cpp (reutilizado)
   ▼
[CFG + Análisis de Liveness + Structurizer]
   │  Reconstrucción de if/else/loop desde S_CBRANCH_* / S_SAVEEXEC / S_AND_B32(EXEC)
   ▼
[IR SSA Tipado]
   │  Separación SGPR/VGPR, tipos f32/u32/i32/f16/u64, análisis de exports (POS/MRT/PRIM)
   ▼
[Emisor HLSL SM 6.6]
   │  [WaveSize(32)], ResourceDescriptorHeap[], SetMeshOutputCounts(), ByteAddressBuffer
   ▼
[IDxcCompiler3 (dxcompiler.dll 1.9) + Firma dxil.dll]
   │  Targets: vs_6_6 / ps_6_6 / cs_6_6 / ms_6_6 (-enable-16bit-types; -O1 frío runtime / -O3 offline)
   ▼
[Doble Caché: cache/dxil/*.dxil + cache/dx12_pipeline_library.bin]
```

### 4.3 Reglas de Paridad Semántica RDNA2 → DXIL
- **Modelo de Wave:** RDNA2 Wave32 mapea 1:1 a NVIDIA Warp32 con `[WaveSize(32)]`. Para shaders compilados en Wave64 (detectado en cabecera/instrucciones `*_B64` sobre `EXEC`/`VCC`), se emula el lane-pair o se baja a operaciones `WaveActive*` consistentes con control de máscara explícita `uint64_t exec_mask`.
- **Mesh Shaders (`ms_6_6`):** `S_SENDMSG(GS_ALLOC_REQ)` → `SetMeshOutputCounts(vert_count, prim_count)`; `EXP PRIM` → `out primitives uint3 tris[]`; `EXP POS0` / `EXP PARAM*` → `out vertices MeshVert verts[]`, respetando los límites de Ampere (`max 256 vertices / 256 primitives / 128 threads`).
- **Memoria (`SMEM`/`MUBUF`/`MTBUF`/`FLAT`/`LDS`):**
  - `LDS` (`DS_*`) → `groupshared uint g_lds[N]` con `GroupMemoryBarrierWithGroupSync()`.
  - `MUBUF`/`MTBUF` → `ByteAddressBuffer` / `RWByteAddressBuffer` desde `ResourceDescriptorHeap[heap_idx]` respetando `stride`, `offset` y semántica AMD OOB=0 (`if (addr < num_records)`).
  - `MIMG` → `Texture2D/3D/Cube/2DArray` + `SamplerState`/`SamplerComparisonState` vía `ResourceDescriptorHeap`/`SamplerDescriptorHeap`.
- **Presupuesto de Compilación DXC y Doble Caché Anti-Watchdog (`exe+0x23CF683`, límite 30 s):**
  - **Concurrencia acotada para RAM host de 24 GB:** máximo **`2–3` workers `dxcompiler.dll`** en segundo plano (instancias `IDxcCompiler3` thread-local), complementado con un **semáforo dedicado de máximo `1` mega-shader concurrente** (shaders por encima del umbral de instrucciones/tamaño HLSL) para eliminar picos simultáneos de RSS en `dxcompiler.dll`.
  - **Niveles de optimización diferenciados:** compilación en frío en runtime con **`-O1`** (minimiza latencia y consumo de RAM bajo el watchdog de 30 s); optimización **`-O3`** reservada exclusivamente para la precompilación offline hacia `cache/dxil/`.
  - **Doble caché persistente:** `cache/dxil/<hash>.dxil` (bytecode DXIL validado/firmado + `.meta`) + `cache/dx12_pipeline_library.bin` (`ID3D12PipelineLibrary1`, invalidado automáticamente si cambia `kLifterAbiHash` o LUID/driver), usando fallback determinista no bloqueante mientras termina un compile job nuevo y promocionando en el siguiente frame.

---

## Pilar 5 — Diagnóstico, Modularidad, `FrameDump` y Preservación de Subsistemas

1. **DRED (Device Removed Extended Data):** activar `ID3D12DeviceRemovedExtendedDataSettings1` (Auto-Breadcrumbs + Page Faults) bajo `MENDOZA_DRED=1` (y por defecto en `RelWithDebInfo`) vía `ID3D12DeviceFactory::GetConfigurationInterface` para volcar automáticamente en `logs/mendoza_runtime.log` el árbol exacto de comandos y la VA culpable ante cualquier `DXGI_ERROR_DEVICE_REMOVED`.
2. **Debug Layer + GBV opcionales:** `MENDOZA_DX12_DEBUG=1` habilita `ID3D12Debug6` + `ID3D12InfoQueue1` callback de Agility SDK; `MENDOZA_DX12_GBV=1` añade GPU-Based Validation en corridas cortas de verificación de barreras y descriptores.
3. **Modularidad estricta (`src/gpu_dx12/` y `src/shader_dxil/`):** todos los módulos se diseñan con cohesión alta y un **límite duro de ~800–1 000 líneas por archivo `.cpp`** (dividiendo wrappers COM en `dx12_device_x.cpp`, `dx12_cmdlist_x.cpp`, `dx12_queue_fence_x.cpp`, contexto en `dx12_context.cpp`, swapchain en `dx12_swapchain.cpp`, presentación Bink2/ImGui en `dx12_bink_overlay.cpp`, etc., evitando monolitos).
4. **Soporte nativo de `FrameDump` y verificación visual:** captura integrada en el pass de presentación y en pases intermedios para emitir `passes.json`, PNGs de render targets (`RT_*`), métricas `PRESENT_BB` y `logs/verify_frame_*.png` consumidos por `tools/run_test.py`.
5. **RenderDoc & PIX:** `src/diagnostics/renderdoc_bridge.cpp` ya está migrado a DX12 (`ID3D12Object::SetName` + `ID3D12GraphicsCommandList::SetMarker` + `StartFrameCapture`/`EndFrameCapture`).
6. **Debug Overlay unificado:** `DebugOverlay` renderiza `ImGui_ImplSDL3` + `ImGui_ImplDX12` directamente dentro de `PresentX` sobre el mismo `IDXGISwapChain4`, eliminando contención de colas y capturas vacías en RenderDoc.
7. **Subsistemas preservados sin regresión:** `VehHandler` + minidumps completos, `breadcrumbs`, `Bink2` 4K + FFmpeg + `XAudio2Shim`/`XMA2`/`Opus`, `input_bridge`, `VirtualFS`, `DStorage`/`BCPack` y `tools/run_test.py` (con métricas DX12 `dx12_draws`, `dxil_ok`, `dx12_pso`, `dxgi_fmt` y verificación PNG/OCR).

---

## Pilar 6 — Hoja de Ruta Incremental, Gates de Validación y Riesgos

### 6.1 Fases y Criterios Binarios de Aprobación

| Fase | Alcance técnico | Gate de salida obligatorio |
|---|---|---|
| **M0 (Completado)** | Repositorio limpio DX12, `RAGE_D3D12X_ABI.md`, `PLAN_ARQUITECTURA_DX12.md`, esqueleto C++20 sin Vulkan. | `0` referencias a Vulkan/SPIR-V en `src/` y `CMakeLists.txt`; `build-relwithdebinfo` con `exit=0`. |
| **M1 — Bring-up DX12 & PresentX** | `dx12_context` (Agility SDK 1.618.5 vía `ID3D12SDKConfiguration1::CreateDeviceFactory`, `ID3D12Device10`, `EnhancedBarriers`, DRED + `ID3D12Debug6`), `dx12_swapchain`, wrappers COM mínimos (`dx12_device_x`, `dx12_cmdlist_x`, `dx12_queue_fence_x`, `<800` líneas c/u), `dx12_bink_overlay` (Bink2 4K → textura DX12 vía Upload Ring + `ImGui_ImplSDL3` + `ImGui_ImplDX12` en el mismo pass de `PresentX`) + soporte base `FrameDump`/`verify_frame_*.png`. | `--press-a` supera Onboarding + Bink2 4K + audio (~60 FPS), `0` errores D3D12 Debug Layer, `device_lost_count == 0`, VRAM `< 7 054 MB`, RAM `< 24 GB`, verificación visual en `logs/verify_frame_*.png` y mosaico `logs/M1_CONTACTO_DX12.png`. |
| **M2 — Memoria Unificada & Bindless SM 6.6** | `Dx12ResourceTracker` (Upload Ring con fence estricta + Heaps `DEFAULT` VRAM `7 054 MB` LRU + `OpenExistingHeapFromFileMapping` opt-in sobre bloques fijos de `g_phys_section` bajo `ID3D12Debug6` + GBV), deswizzle `SW_4KB_S` compute, `Dx12DescriptorManager` (`DeviceSlot70` + `MendozaGuestDesc` con validación `magic_kind` + `heap_idx < kMaxHeapSlots` + fallback slot `0` nulo y contador atómico). | Streaming de assets/texturas sin corrupción, VRAM pico `<= 7 054 MB`, RAM pico `<= 16 384 MB`, `0` UAF en unmaps de `xmem.dll`. |
| **M3 — Traductor RDNA2 → DXIL (VS/PS/CS)** | CFG/Structurizer + IR SSA + emisor HLSL SM 6.6 + `IDxcCompiler3`/`dxil.dll` in-process (máx. `2–3` workers + semáforo de máx. `1` mega-shader concurrente, `-O1` en frío runtime / `-O3` offline) + doble caché (`cache/dxil/*.dxil` y `cache/dx12_pipeline_library.bin`) + `FrameDump` completo (`passes.json`, PNGs de RTs, `PRESENT_BB`). | Shaders de UI/Clear/Post-FX compilando y firmando DXIL con `0` fallos de validación; menús nativos de GTA VI visibles sin `0x4D8BD421`. |
| **M4 — Pipeline 3D Completo (`MS` + `ExecuteIndirect`)** | Emisión de Mesh Shaders (`ms_6_6`), `DispatchMesh` directo e indirecto, `ClearUAV`/`WriteBufferImmediate`, `Enhanced Barriers` completos. | `--onboarding-to-world` produce **escena 3D real verificada en `logs/verify_frame_*.png`**, `device_lost_count == 0`, sin watchdog ni crashes. |
| **M5 — Estabilización y Optimización** | Precalentamiento de `ID3D12PipelineLibrary1`, ajuste de paridad visual (sombras/HDR/post-FX), perfilado de frametime y estabilidad prolongada. | Sesiones sostenidas en mundo 3D estables, sin fugas de RAM/VRAM y frametimes consistentes. |

### 6.2 Matriz de Riesgos Técnicos y Mitigaciones

| Riesgo | Impacto | Mitigación diseñada |
|---|---|---|
| **Aliasing agresivo de memoria unificada** (RAGE solapa RT/buffer en el mismo rango VA dentro de un frame) | Corrupción visual o `DEVICE_REMOVED` | Aliasing explícito en `Dx12ResourceTracker` + `Enhanced Barriers` (`NO_ACCESS`/`DISCARD`) + evicción sincronizada en `begin_host_unmap`. |
| **Presión de VRAM en 8 GB (`GPUUploadHeapSupported=0`)** | OOM o caída severa de FPS por paginación del driver | Cap blando en `6 000 MB` / duro en `7 054 MB` vía `QueryVideoMemoryInfo`, buffers CPU-written en Nivel 1 SysMem zero-copy y evicción LRU de texturas frías. |
| **Watchdog de render RAGE (`exe+0x23CF683`, ~30 s)** | Crash controlado `0x4D8BD421` durante picos de compilación de shaders | Compilación DXC asíncrona en pool de workers + caché persistente `.dxil` + `ID3D12PipelineLibrary1` + fallback no bloqueante. |
| **CFG irreducible o Wave64 en shaders complejos de RAGE** | Fallo de compilación HLSL o artefactos en culling/lighting | Structurizer con switch-loop fallback para CFG irreducible + detección estática Wave32/Wave64 con emulación explícita de máscara `EXEC`. |
| **Restricción de 6 entradas en `GetResourceTiling` (`0x1403442AF`)** | Crash en streaming de texturas mip-mapped | Mantener intacta la lógica de plegado de mips en `scarlett_texture_layout.h` y `dx12_stubs.cpp` verificada con tests unitarios. |
