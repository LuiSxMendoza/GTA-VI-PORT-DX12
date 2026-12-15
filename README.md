# Mendoza | GTA VI (`mendoza_gtavi`) — DirectX 12 Nativo (`pre-v0.11-dx12`)

[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?style=flat-square&logo=cplusplus)](https://en.cppreference.com/w/cpp/20)
[![DirectX 12](https://img.shields.io/badge/Graphics-DirectX%2012%20(Agility%20618)-107C10?style=flat-square)](REPORTE_DX12.md)
[![Milestone](https://img.shields.io/badge/Checkpoint-pre--v0.11--dx12-2EA44F?style=flat-square)](REPORTE_DX12.md)
[![Platform](https://img.shields.io/badge/Platform-Windows%20x64-0078D6?style=flat-square&logo=windows)](https://learn.microsoft.com/en-us/windows/)
[![CMake](https://img.shields.io/badge/Build-CMake%20%2B%20Ninja-064F8C?style=flat-square&logo=cmake)](https://cmake.org/)
[![License: MIT](https://img.shields.io/badge/License-MIT-green?style=flat-square)](LICENSE)

Capa de traducción, *shimming* y recompilación binaria de shaders en **C++20** diseñada para cargar, interceptar y traducir en tiempo real llamadas de un binario **x86-64 compilado para Xbox Series X|S (GDK / DirectX 12.X + ISA RDNA2 GFX10)** hacia **DirectX 12 nativo de Windows PC (Agility SDK 618, SM 6.6+ bindless y DXIL)**.

> **Estado del repositorio:** Punto de control **`pre-v0.11-dx12`** sobre la base estable `v0.10-dx12` (`kLifterAbiHash = 0x4D330008u`, `0` errores de compilación, `mendoza_dxil_microtest 4/4 PASS`, Gate 1 `DEBUG=1` a `61.9 FPS` con `0` errores `[D3D12-DEBUG]`, `0` DRED, `device_lost = 0`, `InvDesc = 0` y `0` sondas temporales en `src/`).

---

## Estado Actual del Proyecto (`pre-v0.11-dx12`)

### Qué hace el ejecutable hoy y hasta dónde llega (flujo real verificado)
- Lanza `game_scarlett_master.exe` sobre **DirectX 12 Nativo** (`Agility SDK 618`, `C++20`, lifter binario `RDNA2 -> IR SSA -> HLSL SM 6.6 -> DXIL` con `kLifterAbiHash = 0x4D330008u`).
- Reproduce la cinemática **Bink2 4K en tiempo real exacto** (`450/450` frames en **`15.00 s`**, `54–62 FPS`, `0` drops).
- Cruza el **Onboarding completo (`13/13`)** con UI nativa y Alpha Blending real decodificado desde blobs RDNA2 (`CB_BLEND0..7_CONTROL`), y guarda `XGameSave` (`S_OK` en RAM).
- Cruza la **carga del mundo (~85 s) + prólogo completo** (`VICE CITY, DOS AÑOS ATRÁS`, `ROCKSTAR GAMES PRESENTS`, diálogos, **subtítulos 100% limpios sin ghosting ni encime**, y los clips Art Deco `2560×1440`).
- **Suprime el secuestro fullscreen de TVs Bink2 in-world** (`1920×1088` / `736×1280`, con toggle `F2` en tiempo real `Auto / ForceOff / ForceOn`).
- Aguanta **>11m 25s continuos** (`0` crashes, `0` errores `[D3D12-DEBUG]`, `0` DRED, `device_lost = 0`, `InvDesc = 0`, VRAM `<= 5.5 GB / 7 054 MB` en RTX 3070 Ti 8 GB) hasta el **primer control jugable de Lucía** (`Muévete con [L]` / `Mira alrededor con [R]`).

### Qué funciona hoy vs. Qué sigue en progreso

| Área | Funciona hoy (verificado en `pre-v0.11-dx12`) | Sigue en progreso (Ronda 2c → `v0.11-dx12`) |
|---|---|---|
| **Presentación y geometría fullscreen** | **Corte diagonal `BL→TR` eliminado** en `ppResources[0]`: detección general `is_rectlist_vs` → GS `G3R2` restaura el rectángulo 2:1 completo (`3840×1920`); `PS_6553` validado como upscaler 5-tap + blue-noise dither (`2560×1440 → 3840×2160`). | Erradicar el fondo verde `(0,207,0)`/`(0,80,0)` que entra desde `Post0` (`0x1f56bf0000`, tonemapper `#3343`) al leer `SceneColor` vacío o formato/binding pendiente; capturar `[RenderPassGraph]` en frame 3D caliente (`f >= 5100`). |
| **G-Buffer, `SceneColor` y Mesh Shaders** | **Mesh PSOs desbloqueados** (`12 → 122`, `mesh_stub = 0`) al corregir `early_cs_only` con stub `q[5]`/`q[13]`; scheduler 6 workers (`4 Graphics/Mesh + 2 Compute` con work-stealing); `CopyResource` GPU→GPU activo para G-Buffers/Depth. | Drenar la cola fría DXC (**`comp = 1 265`** aún pendientes en `f=5400`) priorizando por frecuencia de uso en el frame activo para llevar G-Buffer (`0x1f52d30000`) y `SceneColor` (`0x1c5a2a0000`) a `real > 50%` y `nz% > 0%` (primera escena 3D visible). |
| **Lifter RDNA2 → DXIL (`0x4D330008u`)** | `SDWA` general en decodificador/IR, lowering de `S_BFM_B32` y prólogo `v[1]` en Pixel Shader; `mendoza_dxil_microtest` `4/4 PASS`; `914` DXIL ABI `0x4D330008` ya cacheados en disco. | Mantener `kLifterAbiHash = 0x4D330008u` estable y optimizar compilación por fases (pre-arranque → pantalla de carga → asíncrona no bloqueante). |
| **UI, subtítulos y clears** | **Subtítulos visualmente 100% limpios (`0` ghosting)**; `rtv_cap = 0`, `dsv_cap = 0`, `ops_trunc = 0`, `R8_UINT` con `BlendEnable=FALSE` en RTs enteros; Alpha Blending RDNA2 (`CB_BLEND0..7_CONTROL`). | Pulido menor de UI (muestreo de texto pequeño, 2 cuadros en flechas, rayas RGB en `COPYRIGHT`) y ajustar heurística de `subtitle_check` para diálogos de 2 líneas. |
| **Video Bink2 y audio** | Bink2 4K `15.00 s` exactos (`54–62 FPS`), tabla multi-instancia (8 handles), discriminación FMV fullscreen vs TV in-world (`hdr_flags` bit 0 + toggle `F2`), audio Windows Spatial + Opus + XMA2. | Evitar veto 3D puntual sobre FMVs fullscreen `2560×1440` con `hdr_flags bit 0 == 0` (`0x44452`). |
| **Profundidad 3D y rendimiento** | `DEBUG=1` `61.9 FPS` en Onboarding/Bink2, `0` errores D3D12, `0` DRED, `InvDesc = 0`, `VRAM <= 5 507 MB / 7 054 MB`. | Extraer `DB_DEPTH_CONTROL` determinista en blobs `0x4005D800` por contraste binario (depth-only vs sin DSV), reducir `wait`/`ops` en `exec_batch` 3D y añadir persistencia opt-in de `XGameSave` en disco. |

### Qué se ganó desde `v0.10-dx12`
- **Corte diagonal `BL→TR` erradicado:** `ppResources[0]` pasó de triángulo recortado `43.9%` (`BL→TR`) a rectángulo completo `3840×1920` (`88.9%` de cobertura 2:1) mediante regla general `is_rectlist_vs` + GS `G3R2` (sin hashes hardcodeados).
- **Mesh Shaders ×10:** de `mesh = 12` (con `170` `DISPATCH_MESH` mal clasificados como Compute) a **`mesh = 122`** con **`mesh_stub = 0`** y **`687` DXIL / `428` PSOs** compilados en vivo (`914` DXIL ABI `0x4D330008` en caché de disco).
- **Cero pérdida de clears y comandos:** `rtv_cap: 211 → 0`, `dsv_cap: 493 → 0`, `ops_trunc: >0 → 0` (`kMaxOpsPerCmdList: 2048 → 8192`), `bad_fmt: 1 265 → 47..212` y **`2 575` `CopyResource` GPU→GPU** ejecutados sobre G-Buffers/Depth.
- **Lifter RDNA2 → DXIL (`0x4D330007 → 0x4D330008`):** soporte real de `SDWA`, `S_BFM_B32` y prólogo `v[1]` en Pixel Shaders (`4/4 PASS` en `mendoza_dxil_microtest`).
- **Visibilidad limpia y diagnóstico determinista:** filtro multi-instancia contra secuestro de TVs in-world (`F2`), subtítulos limpios sin ghosting y sonda de 1 frame `[RenderPassGraph]` (`0` overhead desactivada) con export JSON + PNGs de RTs intermedios.
- **Cero regresiones:** Gate 1 `DEBUG=1` en **`61.9 FPS`**, Bink2 4K **`15.00 s`**, **`0` `[D3D12-DEBUG][ERROR]`**, **`0` DRED**, **`device_lost = 0`**, **`InvDesc = 0`** y **`0` sondas `[TEMP-DIAG-*]`** en `src/`.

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
