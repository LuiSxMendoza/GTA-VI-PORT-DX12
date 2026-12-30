# Siguiente Paso - FASE 17 DX12 (`v0.13-dx12`: Erradicacion de %alloca s[]/v[] en src/shader_dxil/ y Desbloqueo PSI > 0)

Estado actual (`Ciclo 191`, FASES 15-16 cerradas con `#45` en `BLOQUEOS_SUPERADOS.md` y checkpoint subido a `origin/main`): las 4 compuertas estan en verde sobre `ABI 0x4D33000Fu`, Ninja rastrea `#deps 324..403` y Compute Culling (`cs_884b5f1452b1f80e`) ya escribe indices reales en `S23[0x93]` (`0x1C634AC000`, `gpu_nz=465/447`).

## 1. Accion inmediata (`OPENCODE` — FASE 17)

1. Eje 1 (`src/shader_dxil/`): eliminar los bucles `for` dinamicos de inicializacion de `s[]`/`v[]` en `hlsl_emitter_mesh.cpp` y `hlsl_emitter.cpp` para habilitar `SROA`/`Mem2Reg` completo (`0` `%alloca` de `s[]`/`v[]` y `0` `bitcast i32* to float*` en `ce8c`, `0e83`, `122d`, `f53e` y `cs_884b` verificados con `dxc -dumpbin`), bumpear ABI sincronizado, agregar microtest dedicado anti-`%alloca` (100% PASS) y regenerar limpiamente `shader_cache/` + `cache/dx12_pipeline_library.bin`.

2. Eje 2 (sonda GPU `[TEMP-DIAG-F17]` en `w3d_f=17`): verificar en GPU si ya aparecen coordenadas `SV_Position` reales (`W != 0`), triangulos no degenerados, `MSP > 0`, `PSI > 0` y `depth`/`gbuf0` > `0.00%`; si `ce8c`/`0e83` aun saltan el calculo de vertices, capturar la rama exacta en SSA puro sin `%alloca`; y verificar si los caps `PrivRAM` `14900..15450` omiten RTs/texturas reales en mundo 3D.

3. Eje 3 (higiene menor + 4 compuertas): corregir la rafaga puntual `up(ov=22 stalls=1)` en `frame=5595` y el doble log cosmetico `[Dx12Descriptors] Shutdown`, retirar el 100% de `[TEMP-DIAG-*]`, compilar limpio con `#deps > 0`, validar paridad SHA-256 unica, microtest 100% PASS y Corridas A, B (sin `MENDOZA_FORCE_3D_VIS=1`) y C en verde, purgar pesados de `fase15_v013` y devolver `.agent_bridge/turno.txt` a `ANTIGRAVITY`.

## 2. Criterios de exito vigentes

- `build-relwithdebinfo`: 0 errores en todos los targets, `#deps > 0` en `.ninja_deps`, 0 `.obj` desfasados, paridad SHA-256 raiz == build.

- `mendoza_dxil_microtest.exe`: 100% PASS (incluyendo nuevo microtest anti-`%alloca`).

- `dxc -dumpbin`: `0` `%alloca` de `s[]`/`v[]` en `ce8cc80d989fbf0c`, `0e83a195550785e5`, `122dbce224e2dc8e`, `f53e81fca79f6b15` y `cs_884b5f1452b1f80e`, manteniendo mega-CS protegidos por `is_giant_compute`.

- Gate 2 limpio y Gate 2 StageInspector (sin `MENDOZA_FORCE_3D_VIS=1`): `OK 0x00000000`, `graceful/Goodbye`, `device_lost = 0`, `InvDesc = 0`, `up(ov=0 stalls=0)`, `VRAM <= 7 054 MB`, `PrivRAM <= 16 384 MB`, `RSS <= 16 384 MB`.

- Gate 1 `DEBUG=1`: `0` `[D3D12-DEBUG][ERROR]`, `0` warnings en ejecucion, `ReportLiveDeviceObjects` con `0` objetos hijos fugados, Bink2 4K `<= 15.5-16.0 s` a `~60-62 FPS` y audio intacto.
