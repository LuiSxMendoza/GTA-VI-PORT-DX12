# Mendoza | GTA VI (`mendoza_gtavi`) — DirectX 12 Nativo (`pre-v0.11-dx12`)

[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?style=flat-square&logo=cplusplus)](https://en.cppreference.com/w/cpp/20)
[![DirectX 12](https://img.shields.io/badge/Graphics-DirectX%2012%20(Agility%20618)-107C10?style=flat-square)](REPORTE_DX12.md)
[![Milestone](https://img.shields.io/badge/Checkpoint-pre--v0.11--dx12-2EA44F?style=flat-square)](REPORTE_DX12.md)
[![Platform](https://img.shields.io/badge/Platform-Windows%20x64-0078D6?style=flat-square&logo=windows)](https://learn.microsoft.com/en-us/windows/)
[![CMake](https://img.shields.io/badge/Build-CMake%20%2B%20Ninja-064F8C?style=flat-square&logo=cmake)](https://cmake.org/)
[![License: MIT](https://img.shields.io/badge/License-MIT-green?style=flat-square)](LICENSE)

Capa de traducción, *shimming* y recompilación binaria de shaders en **C++20** diseñada para cargar, interceptar y traducir en tiempo real llamadas de un binario **x86-64 compilado para Xbox Series X|S (GDK / DirectX 12.X + ISA RDNA2 GFX10)** hacia **DirectX 12 nativo de Windows PC (Agility SDK 618, SM 6.6+ bindless y DXIL)**.

> **Estado del repositorio:** Checkpoint **Ronda 2d (`pre-v0.11-dx12`)** sobre `main` (`kLifterAbiHash = 0x4D330008u`, `0` errores de compilación, `mendoza_dxil_microtest 4/4 PASS`, Gate 1 `DEBUG=1` a **`61.9 FPS`** con **`0` errores y `0` warnings `[D3D12-DEBUG]`**, `0` DRED, `device_lost = 0`, `InvDesc = 0`, Bink2 4K **`15.0 s`** y `0` sondas `[TEMP-DIAG-*]` en `src/`).

---

## Estado Actual del Proyecto (Ronda 2d — `pre-v0.11-dx12`)

### Qué hace el ejecutable hoy y hasta dónde llega (flujo real verificado)
- Lanza `game_scarlett_master.exe` sobre **DirectX 12 Nativo** (`Agility SDK 618`, `C++20`, lifter binario `RDNA2 -> IR SSA -> HLSL SM 6.6 -> DXIL` con `kLifterAbiHash = 0x4D330008u` y **`1 034` DXIL** cacheados en disco).
- Reproduce la cinemática **Bink2 4K en tiempo real exacto** (`450/450` frames en **`15.0 s`**, `54–62 FPS`, `0` drops).
- Cruza el **Onboarding completo (`13/13`)** con UI nativa y Alpha Blending real decodificado desde blobs RDNA2 (`CB_BLEND0..7_CONTROL`), y guarda `XGameSave` (`S_OK` en RAM).
- Cruza la **carga del mundo (~85 s) + prólogo completo** (`VICE CITY, DOS AÑOS ATRÁS`, `ROCKSTAR GAMES PRESENTS`, diálogos, **subtítulos 100% limpios sin ghosting ni encime**, `0` frames verdes `(0,207,0)`, y los clips Art Deco `2560×1440` sin falsos vetos).
- **Suprime el secuestro fullscreen de TVs Bink2 in-world** (`1920×1088` / `736×1280`, con toggle `F2` en tiempo real `Auto / ForceOff / ForceOn`) e incluye el **4-Stage Pipeline Tap & Live Inspector** (`F3` visor en vivo + `F4` / `MENDOZA_STAGE_PROBE=1` captura sincronizada de `Depth`, `GBuf0`, `GBuf1`, `SceneColor HDR` y `Post0`, `0` overhead en modo normal).
- Aguanta **>11m 25s continuos** (`0` crashes, `0` errores `[D3D12-DEBUG]`, `0` DRED, `device_lost = 0`, `InvDesc = 0`, VRAM `<= 5.2 GB / 7 054 MB` en RTX 3070 Ti 8 GB) hasta el **primer control jugable de Lucía** (`Muévete con [L]` / `Mira alrededor con [R]`).

### Qué funciona hoy vs. Qué sigue en progreso

| Área | Funciona hoy (verificado en Ronda 2d) | Sigue en progreso (Ronda 2e → `v0.11-dx12`) |
|---|---|---|
| **Presentación y visibilidad** | **Corte diagonal `BL→TR` eliminado** (`is_rectlist_vs` → GS `G3R2`, rectángulo completo `3840×1920`); **fondo verde `(0,207,0)` erradicado al 100%** (`bink_is_artdeco_closing_hold()`); **`0` falsos vetos `2560×1440`**; TVs in-world `1920×1088` suprimidos (`F2`). | Romper `non_clear_pct = 0.00%` en `Depth`/`GBuf0` para ver la primera escena 3D real en `ppResources[0]`. |
| **Compute, Fast-Path DXIL y Mesh Shaders** | **Fast-Path O(1) aislado** (`2` workers sin work-stealing frío): **`DISPATCH` Compute real saltó de `10.83% → 87.50%`** (`3 410 / 3 897`), `cs` PSOs **`54 → 428`**, **`0` `DISPATCH` con `cs_hash=0`** (promoción general de 31 PSOs single-stage VS-only), **`mesh = 217`** (`mesh_stub = 0`), `CopyResource` GPU→GPU activo. | **Cuello de botella actual (acotado para Ronda 2e):** `Depth` (`0x1eb1bd0000`) y `GBuf0` (`0x1f52d30000`) aún salen en `non_clear_pct = 0.00%` (estado fijo / `88` `DISPATCH_MESH` directos reales + `ExecuteIndirect` con `arg_dwords=[0,0,0,0]` en `125/128` probes). |
| **4-Stage Pipeline Inspector (`F3`/`F4`) y RPG** | Visor en vivo `F3` (`0..6`: Normal, Quad 2×2, Depth Reverse-Z, GBuf0, GBuf1, SceneColor Reinhard `×4` + NaN magenta, Post0) + `F4`/`MENDOZA_STAGE_PROBE=1` (JSON + 6 PNGs), SRV `R32_FLOAT_X8X24_TYPELESS` validado con **`0` errores y `0` warnings en `DEBUG=1`**, `RenderPassGraph` `rt_samples = 32` + `128` `indirect_probes` + `kMaxOpsPerCmdList = 32 768` (`ops_trunc = 0`). | Usar `stage_quad_2x2.png` y `stage_probe_f<N>.json` como compuerta visual/numérica para verificar el encendido de `Depth` y `GBuf0` (`non_clear_pct > 0%`). |
| **Lifter RDNA2 → DXIL (`0x4D330008u`)** | `SDWA` general, `S_BFM_B32` y prólogo `v[1]` en Pixel Shader; `mendoza_dxil_microtest` `4/4 PASS`; **`1 034` DXIL** ABI `0x4D330008` en disco (`429 cs`, `217 ms`, `239 ps`, `146 vs`, `3 gs`). | Auditar el prólogo Mesh (`USER_SGPR` vs `s[12..14]`) solo tras descartar estado fijo (Frente 0); optimizar tamaño SSA/HLSL y compilación en 3 fases en Fase 3–4. |
| **UI, subtítulos y clears** | **Subtítulos visualmente 100% limpios (`0` ghosting)**; `rtv_cap = 0`, `dsv_cap = 0`, `ops_trunc = 0`, `R8_UINT` sin blend en RTs enteros; Alpha Blending RDNA2 (`CB_BLEND0..7_CONTROL`). | Pulido menor de UI (muestreo de texto pequeño, 2 cuadros en flechas, rayas RGB en `COPYRIGHT`). |
| **Estabilidad, profundidad 3D y rendimiento** | Gate 1 `DEBUG=1`: **`61.9 FPS`**, Bink2 4K **`15.0 s`**, **`0` errores y `0` warnings `[D3D12-DEBUG]`**, `0` DRED, `InvDesc = 0`, `VRAM = 1 697 MB` (Gate 2 3D: `5 135 MB / 7 054 MB`). | Extraer `DB_DEPTH_CONTROL` determinista en blobs `0x4005D800` por contraste binario, reducir `wait`/`ops` en `exec_batch` 3D y añadir persistencia opt-in de `XGameSave` en disco. |

### Qué se ganó desde `v0.10-dx12` (Rondas 1–2d)
- **Compute real ×8 y `0` `cs_hash=0`:** Fast-Path O(1) aislado subió `DISPATCH` real de **`10.83% → 87.50%`** (`cs` PSOs **`54 → 428`**), y la promoción general de 31 PSOs single-stage VS-only a `cs_6_6` eliminó los `498` (`1 158` totales) dispatches con `cs_hash = 0` (`0 / 3 897`).
- **Visibilidad limpia 100%:** corte diagonal `BL→TR` eliminado (`43.9% → 88.9%` rectángulo completo `3840×1920`), **fondo verde `(0,207,0)` erradicado al 100%**, **`0` falsos vetos `2560×1440`**, TVs in-world `1920×1088` suprimidos (`F2`), y subtítulos limpios sin ghosting.
- **4-Stage Pipeline Tap & Live Inspector (`F3`/`F4`):** inspección directa y captura sincronizada (`stage_quad_2x2.png` + 5 PNGs + `stage_probe_f<N>.json`) de `Depth`, `GBuf0`, `GBuf1`, `SceneColor HDR` y `Post0` + `128` readbacks GPU de `ExecuteIndirect` en `[RenderPassGraph]` (`rt_samples = 32`, `ops_trunc = 0`).
- **Mesh Shaders y caché DXIL (`0x4D330008u`):** `mesh: 12 → 217` (`mesh_stub = 0`), `1 034` DXIL cacheados en disco, `CopyResource` GPU→GPU activo (`2 575+` copias), `rtv_cap = 0` / `dsv_cap = 0` / `ops_trunc = 0`.
- **Cero regresiones y cero warnings en `DEBUG=1`:** Gate 1 `DEBUG=1` en **`61.9 FPS`**, Bink2 4K **`15.0 s`**, **`0` `[D3D12-DEBUG][ERROR]`**, **`0` `[D3D12-DEBUG][WARNING]`**, `0` DRED, `InvDesc = 0`, `VRAM = 1 697 MB` y `0` sondas `[TEMP-DIAG-*]` en `src/`.
- **Memoria técnica blindada:** `BLOQUEOS_SUPERADOS.md` reconstruido de punta a punta con **25 entradas cronológicas** (`M1 → Ronda 2d`) y regla permanente *append-only*.

---

## 1. Hito Alcanzado (`stable v0.10-dx12`)

- **Bink2 4K en tiempo real exacto:** `450/450` frames en **`15.00 s` exactos** (`54.5–62.0 FPS`, `ops < 1 ms`, `video_rendering_verified = true`, `0` drops) mediante validación estricta GFX10 V# en `decode_raw_sq_buf_rsrc()`, `Dx12ResourceTracker` `O(1)`/`O(dirty)` con `6 600+` recursos live y sondeo escalonado de `XInput`.
- **UI nativa con Alpha Blending RDNA2:** decodificación de `CB_BLEND0..7_CONTROL` (`+0xD0..+0xEC`) desde blobs Scarlett `0x4005D800`, eliminando las cajas negras opacas detrás de los glifos de Scaleform/Onboarding con `0` errores en `DEBUG=1`.
- **Entrada al Mundo 3D real (`M4`):** cruce autónomo completo de Onboarding (`13/13` pasos por `steady_clock`), guardado `XGameSave` (`S_OK` en RAM), carga de ~85 s, reproducción de 4 clips Bink2 `2560×1440` Art Deco y renderizado 3D vivo:
  - `exec_batch` 3D recortado ~39× (`2 319.77 ms → p50 59.60 ms` en R12, `f=6 840`, `16.4` avg / `29.6` max FPS).
  - **`305 926` `DispatchMesh`**, **`1 653 655` `ExecuteIndirect`**, **`2 778 143` `Dispatch`**, créditos iniciales reales + icono de minimapa `(N)`, `InvDesc = 0`.
  - **6 workers SJF + dedupe de stages + variantes async:** **`644` DXIL OK**, **`425` PSOs (`108` gfx / `310` cs / `92` mesh)**, `real/draws = 43.9%`, `VRAM pico <= 4 853 MB / 7 054 MB`, `Private RAM pico <= 10 269 MB / 16 384 MB`.
- **Estabilidad verificada:** corrección de `DXGI_ERROR_INVALID_CALL (0x887A0001)` (alineación 16 B en RAW UAV/SRV), aislamiento de `MendozaFenceX` en página `VirtualAlloc(4096)` (eliminó `0xC0000005` en `t=200.3 s`) y mitigación silenciosa de aislamiento de heap `0x11A27` (`0` `[VEH-Breakpoint]`).

---

## 2. Arquitectura Modular (`src/` y `tools/`)

| Ruta | Módulo | Responsabilidad |
|---|---|---|
| `src/gpu_dx12/` | Backend D3D12.X → DX12 nativo | Agility SDK `618`, `ID3D12Device10`, `EnhancedBarriers`, DRED 1.2, `DeviceSlot70` con Lazy Promotion, `Dx12ResourceTracker` O(1)/O(dirty), `Dx12MemoryManager`, `Dx12DescriptorManager` (SM 6.6 bindless + Dynamic Ring 16-bit `[1..65 535]`), `Dx12Detile` (`SW_4KB_S`), `Dx12PipelineManager` (6 workers SJF + `ID3D12PipelineLibrary1`), `Dx12CommandExecutor` (`Draw`/`Dispatch`/`DispatchMesh`/`ExecuteIndirect`) y `Dx12BinkOverlay`. |
| `src/shader_dxil/` | Lifter RDNA2 → IR SSA → HLSL SM 6.6 → DXIL | `rdna2_decoder` (incl. `SDWA`), `rdna2_cfg`, `rdna2_ir` (`S_BFM_B32`), `rdna2_pso_parser` (`is_rectlist_vs`, Mesh vs stub), `hlsl_emitter` (`VS`/`PS`/`CS` + `RECTLIST` `gs_6_6` `"G3R2"`), `hlsl_emitter_mesh` (`ms_6_6`), `dxil_compiler` (`kLifterAbiHash = 0x4D330008u`) y `dxil_translator`. |
| `src/audio/` | Subsistema de audio y Bink2 | `XAudio2Shim` (`miniaudio` 48 kHz + Windows Spatial), `XMA2Decoder` (`libavcodec`), `xapu.dll` (Opus), `chad.dll` y puente Bink2 YUV→RGB. |
| `src/input/` | Traductor de entrada | `InputBridge` (SDL3 → `XInput` escalonado y `GameInput`, automatización `steady_clock`). |
| `src/os_vfs/` | VFS, DirectStorage y memoria | `VirtualFS`, `MemoryEmulation` (`XMem*` UMA 40-bit), `dstorage_shim` + `bcpack_decoder` y `xgameruntime_shim` (`XGameSave`). |
| `src/shims/` | Proxy DLLs Xbox GDK | Proxy DLLs enlazables (`xmem`, `d3d12_xs`, `xg_xs`, `AcpHal`, `chad`, `xapu`, `XCRDAPI`, `GameInput`, `xgameruntime`). |
| `src/diagnostics/` | VEH, minidumps y overlay | `VehHandler` (Zydis + `DbgHelp`), `MinidumpGen`, `blk11a40_guard` (aislamiento silencioso `0x11A27`), `breadcrumbs` y `DebugOverlay` (SDL3 + ImGui DX12). |
| `src/loader/`, `src/hooks/`, `src/launcher/` | Cargador PE, MinHook/IAT y lanzador | `PeParser`, `IatAnalyzer`, `HookEngine`, `IatHook` y `mendoza_launcher.exe`. |
| `tools/` | Pruebas y análisis | `run_test.py`, `dxil_microtest.cpp`, `render_graph_dag.py`, `analizar_png.py`, `frame_stall_report.py` y `frame_inspector/`. |

---

## 3. Hardware de Referencia y Compilación

- **Hardware:** AMD Ryzen 7 5700X · NVIDIA GeForce RTX 3070 Ti 8 GB (cap VRAM `7 054 MB`) · 24 GB RAM (cap emulador `16 384 MB`) · Windows 11 x64.
- **Requisitos:** Visual Studio 2022/2026 (MSVC x64 C++20), CMake >= 3.25, Ninja, `vcpkg`, DirectX 12 Agility SDK `618` y DXC (`dxcompiler.dll` + `dxil.dll`).

```powershell
# Clonar el repositorio
git clone https://github.com/LuiSxMendoza/GTA-VI-PORT-DX12.git mendoza_gtavi
cd mendoza_gtavi

# Desde "x64 Native Tools Command Prompt for VS" (vcvars64.bat):
cmake --preset relwithdebinfo
cmake --build --preset relwithdebinfo --target mendoza_gtavi mendoza_dxil_microtest -j 16

# Validar microtest DXIL (4/4 PASS, abi=0x4D330008)
.\build-relwithdebinfo\bin\mendoza_dxil_microtest.exe
```

---

## 4. Documentación del Proyecto

- [`REPORTE_DX12.md`](REPORTE_DX12.md) — Reporte técnico completo de `stable v0.10-dx12`, métricas reales y auditoría de modularidad.
- [`ESTADO_PROYECTO.md`](ESTADO_PROYECTO.md) — Foto fija verificada del hito actual.
- [`BLOQUEOS_SUPERADOS.md`](BLOQUEOS_SUPERADOS.md) — Histórico de bloqueos resueltos en M1–M4 y Rondas 1–13.
- [`SIGUIENTE_PASO.md`](SIGUIENTE_PASO.md) — Hoja de ataque priorizada para `v0.11-dx12` e invariantes obligatorios.
- [`SESION_ACTUAL.md`](SESION_ACTUAL.md) — Snapshot de cierre de `v0.10-dx12` y punto de arranque para la próxima sesión.
- [`PLAN_ARQUITECTURA_DX12.md`](PLAN_ARQUITECTURA_DX12.md) y [`docs/RAGE_D3D12X_ABI.md`](docs/RAGE_D3D12X_ABI.md) — Diseño del backend DX12 y referencia empírica de la ABI D3D12.X.

---

## 5. Licencia y Aviso Legal

Este proyecto se distribuye bajo la **Licencia MIT** (consulta [LICENSE](LICENSE)). `ffmpeg` se enlaza dinámicamente solo con `avcodec` (LGPL v2.1+).

**Aviso Legal:** Proyecto exclusivamente técnico, educativo y de investigación en ingeniería de sistemas y traducción de APIs gráficas. **Mendoza | GTA VI NO incluye, distribuye ni aloja ejecutables, activos multimedia, claves ni propiedad intelectual de terceros.**
