# Mendoza | GTA VI (`mendoza_gtavi`) — DirectX 12 Nativo (`stable v0.10-dx12`)

[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?style=flat-square&logo=cplusplus)](https://en.cppreference.com/w/cpp/20)
[![DirectX 12](https://img.shields.io/badge/Graphics-DirectX%2012%20(Agility%20618)-107C10?style=flat-square)](REPORTE_DX12.md)
[![Milestone](https://img.shields.io/badge/Release-v0.10--dx12-2EA44F?style=flat-square)](REPORTE_DX12.md)
[![Platform](https://img.shields.io/badge/Platform-Windows%20x64-0078D6?style=flat-square&logo=windows)](https://learn.microsoft.com/en-us/windows/)
[![CMake](https://img.shields.io/badge/Build-CMake%20%2B%20Ninja-064F8C?style=flat-square&logo=cmake)](https://cmake.org/)
[![License: MIT](https://img.shields.io/badge/License-MIT-green?style=flat-square)](LICENSE)

Capa de traducción, *shimming* y recompilación binaria de shaders en **C++20** diseñada para cargar, interceptar y traducir en tiempo real llamadas de un binario **x86-64 compilado para Xbox Series X|S (GDK / DirectX 12.X + ISA RDNA2 GFX10)** hacia **DirectX 12 nativo de Windows PC (Agility SDK 618, SM 6.6+ bindless y DXIL)**.

> **Estado del repositorio:** Release estable **`stable v0.10-dx12`** (`kLifterAbiHash = 0x4D330007u`, `0` errores de compilación, `mendoza_dxil_microtest 4/4 PASS`, `0` errores `[D3D12-DEBUG]`, `0` DRED y `device_lost = 0`).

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
| `src/shader_dxil/` | Lifter RDNA2 → IR SSA → HLSL SM 6.6 → DXIL | `rdna2_decoder`, `rdna2_cfg`, `rdna2_ir`, `hlsl_emitter` (`VS`/`PS`/`CS` + `RECTLIST` `gs_6_6`), `hlsl_emitter_mesh` (`ms_6_6`), `dxil_compiler` (`kLifterAbiHash = 0x4D330007u`) y `dxil_translator`. |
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

# Validar microtest DXIL (4/4 PASS, abi=0x4D330007)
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
