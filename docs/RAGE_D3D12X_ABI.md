# Especificación Empírica de ABI D3D12.X — GTA VI (RAGE / Xbox Scarlett)

> **Propósito:** Rescatar y consolidar como fuente de verdad el mapa binario real de `game_scarlett_master.exe` (Xbox Series S/X GDK — `d3d12_xs.dll`, `xg_xs.dll`, `xmem.dll`, `XCRDAPI.dll`) verificado empíricamente durante la fase previa del proyecto, antes de sustituir el backend por DirectX 12 nativo + traducción RDNA2 → DXIL.

---

## 1. Puntos de Entrada Exportados (`d3d12_xs.dll` / `xg_xs.dll` / `XCRDAPI.dll`)

| DLL Guest | Exportación | Notas de ABI y comportamiento observado |
|---|---|---|
| `d3d12_xs.dll` | `D3D12XboxCreateDevice(pAdapter, pParameters, riid, ppDevice)` | Punto principal de creación del dispositivo (`ID3D12DeviceX`). |
| `d3d12_xs.dll` | `D3D12ConfigureVirtualMemoryX(pParameters)` | Configura espacio VA GPU/unificado antes de crear recursos; debe devolver `S_OK`. |
| `d3d12_xs.dll` | `D3D12SerializeVersionedRootSignature(pRS, ppBlob, ppErr)` | El motor pasa flags propietarios de Xbox en `Desc_1_1.Flags`; al serializar en `d3d12.dll` de PC deben enmascararse a bits estándar DX12 (`& 0xFFF`) con fallback a Root Signature vacía si falla. |
| `d3d12_xs.dll` | `D3D12CreateRootSignatureDeserializer(...)` | Compatible con el deserializador estándar de `d3d12.dll` de PC. |
| `xg_xs.dll` | `XGCreateTextureComputer(pDesc, ppComputer)` | Crea un objeto `IXGTextureAddressComputer` con vtable **no-IUnknown** (slot 0 = `AddRef`, slot 1 = `Release`). |
| `xg_xs.dll` | `XGComputeOptimalTileMode`, `XGComputeTextureTiling`, `XGSuggestSwizzleMode` | Consultas auxiliares de modo de tiling/swizzle Scarlett. |
| `XCRDAPI.dll` | `DStorageGetFactory(riid, ppFactory)` | Devuelve `IDStorageFactoryX1` (`{62959D11-D45F-4884-A0A3-F7862EA243AE}`). |

---

## 2. Mapa de Vtables COM (D3D12.X y DXGI)

Todas las interfaces D3D12 heredan de `IUnknown` (slots `0..2`: `QueryInterface`, `AddRef`, `Release`) e `ID3D12Object` (slots `3..6`: `GetPrivateData`, `SetPrivateData`, `SetPrivateDataInterface`, `SetName`). Los objetos hijo (`CommandQueue`, `CommandAllocator`, `CommandList`, `DescriptorHeap`, `Fence`, `Resource`, `Heap`, `RootSignature`, `PSO`, `CommandSignature`) comparten además slot `7` = `GetDevice`.

### 2.1 `ID3D12DeviceX`

| Slot | Offset | Método / Rol en GTA VI | Notas ABI críticas |
|---:|---:|---|---|
| 0 | `+0x000` | `QueryInterface` | Debe responder a `IDXGIDevice[1..4]` e `IDXGIAdapter[1..4]` (el motor obtiene la jerarquía DXGI desde el device). |
| 7 | `+0x038` | `GetNodeCount` | Devuelve `1`. |
| 8 | `+0x040` | `CreateCommandQueue` | Crea cola estándar (`DIRECT`, `COMPUTE`, `COPY`). |
| 9 | `+0x048` | `CreateCommandAllocator` | Crea allocator de listas de comandos. |
| 10, 11 | `+0x050`, `+0x058` | `CreateGraphicsPipelineState` / `CreateComputePipelineState` | Pueden recibir tanto desc estándar como PSO nativo Xbox Scarlett. |
| 12 | `+0x060` | `CreateCommandList` | Crea `ID3D12GraphicsCommandList`. |
| 13 | `+0x068` | `CheckFeatureSupport` | Reporta capacidades DX12 (Resource Binding Tier, Mesh Shaders, SM, etc.). |
| 14 | `+0x070` | `CreateDescriptorHeap` | Puede asociarse a un VA colocado (placed) en memoria unificada del guest. |
| 15 | `+0x078` | `GetDescriptorHandleIncrementSize` | En Xbox Scarlett los descriptores `CBV_SRV_UAV` miden **32 bytes** (`0x20`). |
| 16 | `+0x080` | `CreateRootSignature` | Crea objeto Root Signature a partir del blob serializado. |
| 17..22 | `+0x088..+0x0B0` | `CreateCBV`, `CreateSRV`, `CreateUAV`, `CreateRTV`, `CreateDSV`, `CreateSampler` | Escriben en `dest.ptr` (32 bytes para SRV/CBV/UAV). |
| 23, 24 | `+0x0B8`, `+0x0C0` | `CopyDescriptors` / `CopyDescriptorsSimple` | Propaga rangos de descriptores de 32 bytes entre heaps/tablas. |
| 25, 108 | `+0x0C8`, `+0x360` | `GetResourceAllocationInfo` / `GetResourceAllocationInfo1` | Debe coincidir byte-a-byte con `scarlett_texture_layout.h` (`xg_xs.dll`); atención a convención de retorno por valor/hidden-pointer MSVC x64 (`D3D12_RESOURCE_ALLOCATION_INFO`). |
| 26 | `+0x0D0` | `GetCustomHeapProperties` | Retorno por struct/hidden-pointer MSVC x64. |
| 27, 28 | `+0x0D8`, `+0x0E0` | `CreateCommittedResource`, `CreateHeap` | Recursos comprometidos y heaps. |
| 29, 30 | `+0x0E8`, `+0x0F0` | `CreatePlacedResource` / variante | Recursos colocados en heap. |
| 34, 35 | `+0x110`, `+0x118` | `MakeResident` / `Evict` | Gestión de residencia. |
| 36 | `+0x120` | `CreateFence` | Devuelve `ID3D12Fence` con soporte del slot Xbox 12 (`+0x60`). |
| 37 | `+0x128` | `GetDeviceRemovedReason` | Devuelve `S_OK` (o razón DRED real en fallo). |
| 41 | `+0x148` | `CreateCommandSignature` | Define stride y tipo de acción para `ExecuteIndirect` (Draw, DrawIndexed, Dispatch, DispatchMesh). |
| 43 | `+0x158` | `GetAdapterLuid` | Thunk dual de retorno hidden-pointer / registro. |
| 48 | `+0x180` | `CreateCommandQueueX` | Variante Xbox de creación de cola. |
| **55, 62** | `+0x1B8`, `+0x1F0` | **`CreateGraphicsPipelineStateX`** | Firma de 5 argumentos + `this`; entrega bloque de qwords Scarlett con punteros a etapas RDNA2. |
| 57, 86 | `+0x1C8`, `+0x2B0` | `CreatePipelineState` (stream desc) | Variante `ID3D12Device2::CreatePipelineState` (3 args + `this`). |
| **61** | `+0x1E8` | **`CreateSamplerX(desc, dest_ptr, flags)`** | Escritura directa de sampler en dirección `dest_ptr` de 64 bits. |
| 67 | `+0x218` | Variante / clonado de PSO | Puede recibir wrapper COM existente (`magic == 'MENDOZA1'` en `+0x20`). |
| **70** | **`+0x230`** | **`DeviceSlot70` (creación rápida de vista SRV/Buffer/Tex Xbox)** | **Ruta caliente de streaming 3D de RAGE** (ver §3.1). |
| 73 | `+0x248` | `CreateCommandListX` | Variante Xbox de creación de command list. |
| **127** | `+0x3F8` | **`CreateCommittedResourceX`** | 10 args + `this` (incluye `reserved0..2`); invoca hook `xmem` gráfico si aplica y asigna GPU VA. |
| **133** | `+0x428` | **`CreatePlacedResourceX`** | Crea recurso **o `ID3D12DescriptorHeap` colocado** directamente en `pMemory` (puntero VA de memoria unificada guest) según `riid`. |

### 2.2 `ID3D12CommandQueue`

| Slot | Offset | Método | Notas ABI |
|---:|---:|---|---|
| 8, 9 | `+0x040`, `+0x048` | `UpdateTileMappings` / `CopyTileMappings` | Gestión de recursos tiled/sparse. |
| 10 | `+0x050` | `ExecuteCommandLists` | Envío estándar de command lists. |
| 11..13 | `+0x058..+0x068` | `SetMarker`, `BeginEvent`, `EndEvent` | Etiquetas PIX/RenderDoc. |
| 14 | `+0x070` | `Signal` (PC) | Señalización de fence. |
| 15 | `+0x078` | `Wait` | Espera GPU-side en fence. |
| **16** | **`+0x080`** | **`Signal` (Xbox)** | RAGE invoca `Signal(pFence, val)` en el slot 16 (`+0x80`). |
| 17, 18 | `+0x088`, `+0x090` | `GetTimestampFrequency`, `GetClockCalibration` | Reloj GPU para profiling/pacing del motor. |
| **32** | **`+0x100`** | **`PresentX(PlaneCount, pPlaneParams, pPresentParams)`** | Presentación directa Xbox (ver §5.2). |
| **35** | **`+0x118`** | **`ExecuteCommandListsX` / `Submit`** | Variante Xbox de envío de command lists en cola. |

### 2.3 `ID3D12GraphicsCommandList`

| Slot | Offset | Método | Notas ABI |
|---:|---:|---|---|
| 9, 10 | `+0x048`, `+0x050` | `Close`, `Reset` | Ciclo de grabación. |
| 12, 13, 14 | `+0x060..+0x070` | `DrawInstanced`, `DrawIndexedInstanced`, `Dispatch` | Primitivas clásicas + compute. |
| 15, 16, 17 | `+0x078..+0x088` | `CopyBufferRegion`, `CopyTextureRegion`, `CopyResource` | Copias estándar. |
| 20..24 | `+0x0A0..+0x0C0` | `IASetPrimitiveTopology`, `RSSetViewports`, `RSSetScissorRects`, `OMSetBlendFactor`, `OMSetStencilRef` | Estado dinámico de rasterizado/OM. |
| 25 | `+0x0C8` | `SetPipelineState` | Asocia PSO activo. |
| 26 | `+0x0D0` | `ResourceBarrier` (legacy) | Barreras de transición/UAV en lote. |
| 32 | `+0x100` | `SetDescriptorHeaps` | Vincula heaps `CBV_SRV_UAV` y `SAMPLER`. |
| 33, 34 | `+0x108`, `+0x110` | `SetComputeRootSignature`, `SetGraphicsRootSignature` | Vinculación de root signature. |
| 35, 36 | `+0x118`, `+0x120` | `SetComputeRootCBV`, `SetGraphicsRootCBV` | Root CBV por GPU VA de 64 bits. |
| 37, 38, 41, 42 | `+0x128..+0x150` | `SetCompute/GraphicsRootDescriptorTable` / variantes Const | Tablas de descriptores / constantes root en ABI Xbox. |
| 39, 40 | `+0x138`, `+0x140` | `SetCompute/GraphicsRoot32BitConstants` | Constantes root de 32 bits. |
| 43..46 | `+0x158..+0x170` | `SetCompute/GraphicsRootSRV` y `RootUAV` | Root SRV/UAV por GPU VA de 64 bits. |
| 47, 48 | `+0x178`, `+0x180` | `IASetIndexBuffer`, `IASetVertexBuffers` | Vistas de índices/vértices por GPU VA. |
| 50 | `+0x190` | `OMSetRenderTargets` | RTVs + DSV activos. |
| 51..54 | `+0x198..+0x1B0` | `ClearDSV`, `ClearRTV`, `ClearUAVUint`, `ClearUAVFloat` | Limpiezas GPU (muy usadas por compute/culling para contadores indirectos). |
| **61** | **`+0x1E8`** | **`ExecuteIndirect`** | Soporta Draw, DrawIndexed, Dispatch y **DispatchMesh** conducidos por GPU (`pArgumentBuffer` y `pCountBuffer` escritos por compute/ClearUAV). |
| **62** | **`+0x1F0`** | **`CopyMemoryToMemory`** | Copia lineal GPU VA → GPU VA (equivalente a `CopyBufferRegion` en espacio VA unificado). |
| 70 | `+0x230` | `OMSetDepthBounds` | Profundidad acotada (`minDepth`, `maxDepth`). |
| **71** | **`+0x238`** | **`WriteValueImmediate`** | Escritura directa GPU de 32/64 bits en GPU VA para sincronización fina/contadores. |
| 85, 86 | `+0x2A8`, `+0x2B0` | `CopyTextureRegionX`, `CopyResourceX` | Variantes Xbox de copia de texturas/recursos. |
| **129** | **`+0x408`** | **`DispatchMesh(gx, gy, gz)`** | Pipeline principal de geometría 3D del mundo abierto de GTA VI. |
| **146** | **`+0x490`** | **`Barrier` (Enhanced Barriers)** | Barreras mejoradas D3D12 (compatible nativamente con Agility SDK en PC). |
| **148** | **`+0x4A0`** | **`AllocateUploadMemory`** | Subasignación lineal en ring-buffer de upload ligado a la command list. |

### 2.4 `ID3D12DescriptorHeap`, `ID3D12Fence`, `ID3D12Resource` y DXGI

- **`ID3D12DescriptorHeap`:** slot `9` = `GetCPUDescriptorHandleForHeapStart`, slots `10` y `11` = `GetGPUDescriptorHandleForHeapStart` (en Xbox CPU y GPU pueden compartir el mismo VA unificado cuando el heap se coloca vía `CreatePlacedResourceX`).
- **`ID3D12Fence`:** slot `8` = `GetCompletedValue`, slot `9` = `SetEventOnCompletion`, slot `10` = `Signal`, **slot `12` (`+0x60`) = `GetCompletedValuePtr`** (devuelve puntero `const volatile uint64_t*` que el motor consulta por lectura directa de memoria sin llamada COM).
- **`ID3D12Resource`:** slot `8` = `Map`, slot `9` = `Unmap`, slot `10` = `GetDesc`, slot `11` = `GetGPUVirtualAddress`.
- **`IDXGIOutput`:** slot `7` = `GetDesc`, slot `8` = `GetDisplayModeList`, slots `19` y **21 (`+0xA8`, Xbox)** = `GetDisplayModeList1`.

### 2.5 `IXGTextureAddressComputer` (`xg_xs.dll`)

Interfaz **sin `QueryInterface`** (no hereda de `IUnknown`):
- Slot `0`: `AddRef` | Slot `1`: `Release`
- Slot `2`: `GetResourceLayout(pLayout)` — escribe `XG_RESOURCE_LAYOUT` (`0x1B38` B):
  - `+0x00` `UINT64 SizeBytes`, `+0x08` `UINT64 BaseAlignmentBytes`, `+0x10` `UINT32 MipLevels`, `+0x14` `UINT32 Planes`, `+0x18` `XG_PLANE_LAYOUT Plane[4]` (stride `0x6C8` B; dentro de cada plano: `+0x00 Usage`, `+0x08 SizeBytes`, `+0x10 SliceSizeBytes`, `+0x18 BaseOffsetBytes`, `+0x20 BaseAlignmentBytes`, `+0x28 BytesPerElement`).
- Slot `3`: `GetResourceSizeBytes` | Slot `4`: `GetResourceBaseAlignmentBytes` | Slot `5`: `GetMipLevelOffsetBytes`
- Slot `6`: `GetTexelElementOffsetBytes` | Slot `7`: `GetTexelCoordinate`
- Slot `8`: `CopyIntoSubresource` | Slot `9`: `CopyFromSubresource`
- Slot `10`: `GetResourceTiling`:
  - Las texturas tiled de Scarlett usan tiles de **64 KiB** en orden *bottom-up* (mip-tail empaquetado en tile `0`, seguido de `mip[S-1]..mip[0]`).
  - **Restricción crítica verificada en GTA VI (`0x1403442AF`):** la tabla de streaming del juego admite como máximo **6 entradas** (`num_standard + (num_packed > 0 ? 1 : 0) <= 6`). Si hay más mips estándar, deben plegarse hacia el bloque empaquetado desde `mip[num_standard - 1]` extendiendo el rango contiguo desde el tile `0`.

---

## 3. Bindless RDNA2, `DeviceSlot70` y Descriptores de Hardware (`T#` / `V#` / `S#`)

### 3.1 Contrato de `ID3D12DeviceX::Slot70` (`+0x230`)

`DeviceSlot70(this, a1, a2, a3, a4, a5)` es la vía masiva con la que RAGE construye descriptores SRV de buffers y texturas durante el streaming del mundo:

- **`a1` (`q1[0..7]`):** `width = q1[2] & 0xFFFFFFFF`, `height = q1[3] & 0xFFFFFFFF`, `depth = (q1[3] >> 32) & 0xFFFF`, `layout = q1[5] >> 32`.
- **`a2` (`q2[0..7]`):**
  - `fmt = q2[0] & 0xFFFFFFFF` (`DXGI_FORMAT`), `dim = q2[0] >> 32` (`1` = Buffer, `4` = Texture2D, `8` = Texture3D).
  - Para **Buffers (`dim == 1`)**: `q2[5]` (`+0x28`) transporta de forma autoritativa el **GPU VA de 64 bits**; `q2[2]` = `first_elem`, `q2[3] & 0xFFFFFFFF` = `num_elems`, `q2[3] >> 32` = `stride` (en bytes; si es `0`, se deduce de `fmt` o es raw/ByteAddressBuffer cuando `fmt == 0 || fmt == 39`). Dirección efectiva: `va = q2[5] + first_elem * elem_bytes`.
- **`a4` (`q4[0..15]`):**
  - Para **Texturas (`dim == 4` o `dim == 8`)**: puede contener directamente un puntero `ID3D12Resource*` o un puntero en `q4[1]` a `rage::grcTextureDX12`, donde `+0x18` (`gtex[3]`) guarda el **GPU VA de la textura** y `+0x38` (`gtex[7]`) las dimensiones empaquetadas.
  - Para `grcBufferD3D12` (`dim == 1` fallback): `q4[3]` (`+0x18`) almacena el GPU VA del buffer.
- **`a3` (`dest.ptr`):** dirección CPU/GPU de **32 bytes** donde el hardware Scarlett escribe el descriptor (`T#`/`V#`).
  - **Invariante crítica de RAGE:** escribir en `dest.ptr` sobrescribe el puntero de free-list intrusiva del juego (`0x14555E340`), y el motor copia posteriormente ese bloque de 32 bytes literalmente mediante `vmovups ymm0, [dest.ptr]; vmovups [cbv0+off], ymm0` (`0x144D9F055`) hacia las tablas bindless de constantes/recursos (`cbv[tbl] + slot * 0x20`). Por tanto, el payload de 32 bytes escrito en `dest.ptr` debe ser autosuficiente y rastreable tras copias `memcpy`/`vmovups` del guest.

### 3.2 Layouts de Descriptores Hardware AMD GFX10 / RDNA2

El código ISA de los shaders compilados por Xbox espera leer los siguientes formatos de descriptor desde memoria/SGPRs:

1. **`SQ_IMG_RSRC` (`T#`, 32 bytes / 8 DWORDs):**
   - `base256 = word0 | ((word1 & 0xFF) << 32)` → `GPU VA = base256 << 8` (alineación mínima 256 B).
   - `width = (word2 & 0x3FFF) + 1`, `height = ((word2 >> 14) & 0x3FFF) + 1`.
   - `type = word3[31:28]` (1D/2D/3D/Cube/Array).
2. **`SQ_BUF_RSRC` (`V#`, 16 bytes / 4 DWORDs):**
   - `GPU VA = word0 | ((word1 & 0xFFFF) << 32)` (48 bits).
   - `stride = (word1 >> 16) & 0x3FFF` (14 bits).
   - `num_records = word2`.
   - `IMG_FORMAT = (word3 >> 12) & 0x7F` (códigos `V_008F0C_IMG_FORMAT_*` mapeados desde `DXGI_FORMAT`, p. ej. `R32G32B32A32_FLOAT = 0x4D`, `R32G32B32_FLOAT = 0x4A`, `R16G16B16A16_FLOAT = 0x47`).
3. **`SQ_IMG_SAMP` (`S#`, 16 bytes / 4 DWORDs):** filtros, direccionamiento UVW, anisotropía y comparación LOD.
4. **Swizzling `SW_4KB_S` (GFX10):**
   - Dimensiones de tile de 4 KiB por `bpe`: `16B -> 16×16`, `8B -> 32×16`, `4B -> 32×32`, `2B -> 64×32`, `1B -> 64×64`.
   - El cálculo de layout/swizzle y mip-tail se preserva íntegramente en `src/gpu_dx12/scarlett_texture_layout.h`.

---

## 4. Formato de PSOs y Shaders Xbox Scarlett (RDNA2)

1. **Prólogo Xbox Scarlett (36 bytes / 9 DWORDs):** todos los shaders nativos VS/MS/PS/CS de GTA VI comienzan con 3 marcadores de 12 bytes: `D580xxxx 03FExxxx yyyyyyyy`, finalizando en `+0x18..+0x1F` con `D5800000 03FE0100`, seguido del flujo ISA RDNA2 (`gfx1030`) terminado en `S_ENDPGM` (`0xBF81xxxx`).
2. **Estructura de `CreateGraphicsPipelineStateX`:** el descriptor crudo contiene `root_signature` en `q[0]` y pares `(ptr, size)` de cabeceras y binarios ISA dentro de una ventana válida de 17 qwords (lo que siga más allá es memoria obsoleta del stack/heap del motor).
3. **Clasificación automática de etapas ISA:**
   - Contiene `VINTRP` o `EXP MRT*` (`mrt_export_mask != 0`) → **Pixel Shader (PS)**.
   - Contiene `EXP PRIM` o `S_SENDMSG(GS_ALLOC_REQ)` → **Mesh Shader (MS)**.
   - Contiene `EXP POS0` → **Vertex Shader (VS)**.
   - En otro caso con hint compute → **Compute Shader (CS)**.
4. **Contenedores embebidos DXBC (`FSSM`/`XBCH`):** algunos PSOs legacy/utility (p. ej. `VS_Clear_*`, `PS_Clear_*`) llegan envueltos en DXBC sin bitcode LLVM DXIL, embebiendo el microcódigo RDNA2 dentro de chunks `FSSM`/`XBCH` junto a las firmas `ISG1`/`ISGN` y `OSG1`/`OSGN`. Todo el parser está ya aislado en `src/shader_dxil/rdna2/rdna2_pso_parser.*`.

---

## 5. Watchdogs, Presentación y Sincronización de RAGE

### 5.1 Watchdog de Renderizado (`exe+0x23CF683`)
- **Ubicación:** `game_scarlett_master.exe+0x23CF683`.
- **Comportamiento:** si el hilo de render/presentación queda estancado o sin completar fences durante **~30 segundos**, el motor ejecuta deliberadamente `mov dword ptr [0x0], 0x4D8BD421`, provocando un `STATUS_ACCESS_VIOLATION` fatal controlado.
- **Implicación arquitectónica en DX12:**
  - La compilación/traducción de shaders (RDNA2 → DXIL) y creación de PSOs DX12 **nunca** debe bloquear el hilo de renderizado durante segundos; debe ejecutarse con caché persistente en disco (`ID3D12PipelineLibrary` + caché DXIL por hash FNV-1a), workers asíncronos acotados y precarga offline cuando aplique.
  - Los *fast-paths* de `DeviceSlot70` y `ExecuteIndirect` deben ser $O(1)$ sin contención global de mutex.

### 5.2 `PresentX` (`ID3D12CommandQueue` slot 32 / `+0x100`)
- Recibe `(PlaneCount, pPlaneParameters, pPresentParameters)`.
- `D3D12XBOX_PRESENT_PLANE_PARAMETERS`:
  - `+0x00`: `Token` (`uint64_t`)
  - `+0x08`: `ResourceCount` (`uint64_t`)
  - `+0x10`: `ppResources` (`ID3D12Resource* const*`, donde `ppResources[0]` es el backbuffer activo, normalmente 4K `3840×2160` en UI/Bink2 o resolución dinámica en mundo 3D).

---

## 6. Memoria Unificada (`xmem.dll`), VFS y DirectStorage (`XCRDAPI.dll`)

### 6.1 Modelo de Memoria Unificada (`src/os_vfs/memory_emulation.*`)
- Emula páginas físicas Xbox de **64 KiB** (`kPhysPageSize = 65536`, idéntico a la granularidad de asignación de Windows) con sección paginada `SEC_RESERVE` de **16 GiB** (`262 144` páginas, PFNs desde `0x10000` con paso `16` por unidades de 4 KiB).
- Gestiona arenas virtuales de 40 bits mediante `VirtualAlloc2(MEM_RESERVE_PLACEHOLDER)` + `MapViewOfFile3` / `UnmapViewOfFile2(MEM_PRESERVE_PLACEHOLDER)` manteniendo alias simultáneos CPU y GPU sobre la misma página física y bitmaps atómicos por página.
- **Puntos de acoplamiento con el backend GPU:** al desmapear/liberar vistas de memoria unificada, `memory_emulation.cpp` notifica al tracker GPU (`begin_host_unmap`, `end_host_unmap`, `evict_host_imported_buffers_sync`, `defer_host_virtual_free`) para evitar carreras de uso-tras-liberación en recursos GPU respaldados por punteros del host.
- **Presupuesto hardware del entorno objetivo:** RAM física host `24 GB` (cap blando del emulador `16 384 MB`), VRAM RTX 3070 Ti `8 GB` (cap estricto `7 054 MB`).

### 6.2 DirectStorage (`src/os_vfs/dstorage_shim.*` y `bcpack_decoder.*`)
- Implementa `IDStorageFactoryX1`, `IDStorageQueueX`, `IDStorageFileX` e `IDStorageStatusArrayX` sobre `VirtualFS` (`G:\GTA VI`).
- Incluye descompresión RFC 1950/1951 Zlib/Deflate integrada y decodificador **BCPack** (`bcpack_decoder.cpp`) para streaming de texturas BCn/ttdb, más ring-buffer de diagnóstico `DStorageTraceRing`.

---

## 7. Inventario de Rescate vs. Poda de `src/gpu_vulkan/rdna2/`

| Archivo original en `src/gpu_vulkan/rdna2/` | Acción en repositorio DX12 | Motivo técnico |
|---|---|---|
| `rdna2_types.h` | **Rescatado → `src/shader_dxil/rdna2/rdna2_types.h`** | IR decodificado puro, 0 dependencias de Vulkan/SPIR-V. |
| `rdna2_decoder.h` / `.cpp` | **Rescatado → `src/shader_dxil/rdna2/rdna2_decoder.*`** | Decodificador completo de instrucciones RDNA2 (`SOP*`, `VOP*`, `VINTRP`, `SMEM`, `MUBUF`, `MTBUF`, `MIMG`, `EXP`, `FLAT`, `LDS`). |
| `rdna2_pso_parser.h` / `.cpp` | **Rescatado → `src/shader_dxil/rdna2/rdna2_pso_parser.*`** | Parser verificado de PSOs Scarlett, prólogo de 36 B y contenedores `FSSM`/`XBCH` en DXBC. |
| `rdna2_shader_hash.cpp` | **Rescatado → `src/shader_dxil/rdna2/rdna2_shader_hash.cpp`** | Hash determinista FNV-1a 64-bit por etapa + `fetch_attrs` (desacoplado de `rdna2_shader_cache.h`). |
| `spv_emitter.h` / `.cpp` | **Eliminado** | Emisor exclusivo de binario SPIR-V; sustituido en el nuevo diseño por generación HLSL/DXIL (`src/shader_dxil/`). |
| `rdna2_lifter.h` / `.cpp` | **Eliminado** | Lifter acoplado directamente a `SpvEmitter` y convenciones Vulkan/BDA. |
| `rdna2_shader_cache.h` / `.cpp` | **Eliminado** | Caché de `VkShaderModule` y `.spv`. |
