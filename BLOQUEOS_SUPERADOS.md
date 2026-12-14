# Bloqueos Superados — Mendoza | GTA VI (Backend DirectX 12 Nativo)

Registro cronológico de los bloqueos resueltos y validados en limpio hasta **`stable v0.10-dx12`** (`kLifterAbiHash = 0x4D330007u`).

---

## Ciclo M1–M4 y Consolidación Inicial (Rondas 1–9 previas)

1. **Base DX12 Agility SDK `618` y ABI D3D12.X (M1–M2):**
   - Carga programática de `ID3D12Device10` con `EnhancedBarriers=TRUE`, DRED 1.2, `DeviceSlot70`, `Dx12ResourceTracker`, detile GPU `SW_4KB_S` (`cs_6_6` firmado `6 980 B`) y `unimplemented_com_slots=[]`.
2. **Traductor RDNA2 → IR SSA → HLSL SM 6.6 → DXIL y Mesh Shaders (M3–M4):**
   - Emisión `vs_6_6`, `ps_6_6`, `cs_6_6`, `gs_6_6` (`RECTLIST`) y `ms_6_6` (`DispatchMesh` en `ID3D12GraphicsCommandList6` + `ExecuteIndirect`), `ID3D12PipelineLibrary1` persistente y `mendoza_dxil_microtest` `4/4 PASS`.
3. **Desbloqueo de UI Nativa en `ppResources[0]` / `PRESENT_BB` (`kLifterAbiHash = 0x4D330007u`):**
   - `cbuffer MendozaUserSgprs` `uint4[8]`, Xbox VS ABI (`IASetVertexBuffers`), prólogo 24 B, `S_MOV_B64`/`S_BFE_*`, `VOP3P`, `MTBUF` GFX10 y `RECTLIST` `gs_6_6` → UI `SELECTOR DE PERFIL (Y)` (`f=2017`) y `COPYRIGHT` (`f=2880`) visibles con `InvDesc = 0`.
4. **Ahorro de `-4.06 GB` VRAM y `-4.18 GB` RAM en `DeviceSlot70`:**
   - Lazy Promotion (`slabs: 16 → 0..1`, `promoted: 4 288 → 4`), bajando `VRAM_total` de `5 990 → 1 931–1 959 MB` y `Private RAM` de `10 488 → 6 308–6 599 MB`.
5. **Aceleración `6.26×` de `resolve_op_roots` y Dynamic Ring 16-bit `[1..65 535]`:**
   - `UploadedVbRange`, `local_tbl` L1 anti-Write-Combined, `ib_cache` y Dynamic Descriptor Ring acotado a `[1..65 535]` por `S_AND_B32 s9, s9, 0xC000FFFF`.

---

## Ciclo Nocturno `stable v0.10-dx12` (Rondas 1–13)

6. **Diagnóstico forense de `[VEH-Breakpoint]` y `XGameSave` (Ronda 1):**
   - Eliminado el filtro restrictivo de módulo en `veh_handler.cpp` para `EXCEPTION_BREAKPOINT`, agregando guarda atómica anti-reentrancia, tope de 2 `.dmp`, resolución de símbolos/exports y stack walk de 32 frames, más logging con flush en `xgameruntime_shim.cpp` (`XGameSave` verificado con `S_OK` al guardar `SettingsProfileSettings`).
7. **Sondeo escalonado de `XInput` y Onboarding determinista por `steady_clock` (Rondas 2–3):**
   - `InputBridge` migrado de frames a segundos reales (`steady_clock`) desde `bink_end_frame` cubriendo los `13/13` pasos (calibración, `COPYRIGHT`, casilla + `Confirmar` en `TÉRMINOS DEL SERVICIO`).
   - `poll_xinput_locked()` limitado a 1 slot desconectado por frame cada `2 000 ms` (60 Hz sin latencia en slots conectados), reduciendo `xinput_ms` a `0.02–0.12 ms` y cortando la cinemática de `75.5 s → 18.73 s`.
8. **Bink2 4K en tiempo real exacto (`15.00 s`, `450/450` @ `54.5–62.0 FPS`) (Rondas 4 y 6):**
   - Validación estricta de descriptores GFX10 V# en `decode_raw_sq_buf_rsrc()` (`dx12_slot70.cpp`): las subidas redundantes `s70_vbuf` bajaron de `45–64 MB` a `199–265 KB/submit` (`exec_batch.ops < 1 ms`) sin omitir `Dispatch`, `Copy*`, barreras ni fences.
   - Fast-path `O(1)`/`O(dirty)` en `Dx12ResourceTracker` (`dx12_resource_tracker.cpp`) con contadores atómicos y lista de VAs sucios, escalando limpiamente más allá de `6 600+` recursos live.
   - Resultado verificado tanto en `DEBUG=0` como en smoke `DEBUG=1` post-limpieza: **`15.00 s` exactos** (`450/450`, `video_rendering_verified = true`, `0` drops).
9. **`[VEH-Breakpoint] ntdll.dll+0x7F3A` (UAF `+0x1A4` en bloque `0x11A27`) — Mitigado silenciosamente (Rondas 5–8):**
   - Identificada la corrupción de 32 bytes (`MendozaPipelineStateX+0x10..+0x2F`, `magic="MENDOZA1"`) sobre un bloque libre `0x11A27` B.
   - **Nota honesta:** está **mitigado** (no erradicado de raíz) mediante aislamiento silencioso de bloques `[0x119C0..0x11A60]` en `src/diagnostics/blk11a40_guard.{h,cpp}`, logrando **`0` `[VEH-Breakpoint]`** en todas las corridas desde R8 hasta el cierre `v0.10-dx12`.
10. **`DXGI_ERROR_INVALID_CALL (0x887A0001)` en buffers RAW (Ronda 10):**
    - Corregida la alineación a 16 bytes en `write_raw_buffer_uav()` y `write_raw_buffer_srv()` (`dx12_descriptors.cpp`), eliminando el error en la transición post-carga (`device_lost = 0`).
11. **Crash `0xC0000005` en `t = 200.3 s` (`MendozaFenceX` `vtbl[31:0] == 0`) (Ronda 11):**
    - Resuelto aislando `MendozaFenceX` en página `VirtualAlloc(4096)` dedicada (`dx12_queue_fence_x.cpp`) + `[Dx12WviGuard]` + scratch inline en `MendozaCommandListX` (`0` crashes, `0` AVs).
12. **Alpha Blending nativo en UI desde blobs RDNA2 `0x4005D800` (Ronda 11):**
    - Decodificados `CB_BLEND0..7_CONTROL` (`+0xD0..+0xEC`) y `CB_TARGET_MASK` (`+0x78`) en `dx12_pipeline.cpp`, eliminando las cajas negras opacas detrás de textos principales de Scaleform/Onboarding con `0` errores `[D3D12-DEBUG]`.
13. **Aceleración 3D (`-39×` en `exec_batch`), 6 workers SJF y entrada al Mundo 3D real (`M4`) (Rondas 12–13):**
    - `exec_batch` 3D recortado de `2 319.77 ms` a **`p50 59.60 ms`** (R12), cruzando carga ~85 s + 4 clips Bink2 `2560×1440` Art Deco hacia frames 3D vivos (**`f=6 840`**, **`305 926` `DispatchMesh`**, **`1 653 655` `ExecuteIndirect`**, **`2 778 143` `Dispatch`**, créditos iniciales reales + minimapa `(N)`, `VRAM <= 4 853 MB`, `InvDesc = 0`).
    - 6 workers con lanes SJF + deduplicación de stages + variantes async (R13): **`644` DXIL OK (`+6×`)**, **`425` PSOs (`108` gfx / `310` cs / `92` mesh)** y **`real/draws` de `9.2% → 43.9%`** (`VRAM 4 731 MB`, `Private RAM 10 123 MB`).
