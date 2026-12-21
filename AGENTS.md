# Reglas Permanentes del Proyecto — PortGtaVI_C++Mendoza

> Contrato operativo unificado para **ambos agentes** del dúo (`ANTIGRAVITY` como Director/Auditor y `OPENCODE` como Ejecutor de código y pruebas vía `.agent_bridge/`). Todas las reglas de este documento aplican de forma permanente sin excepciones. Los ABIs activos, conteos de caché y métricas vivas NO se fijan aquí: viven siempre en `SESION_ACTUAL.md`.

---

## 1. Separación de Roles (`ANTIGRAVITY` / `OPENCODE`), Autonomía y Política Fix-Forward

- **Idioma obligatorio:** Redacta siempre en **español** toda respuesta en chat, planes de ronda, auditorías, evidencia y documentación (conservando en inglés únicamente identificadores literales: rutas, símbolos, opcodes, flags y errores).
- **Director / Auditor (`ANTIGRAVITY`):**
  - Diseña rondas en `.agent_bridge/orden_antigravity.md`, mantiene el rumbo arquitectónico y realiza **auditoría profunda en modo solo lectura** sobre cualquier archivo del repositorio (`src/`, `tools/`, ISA RDNA2, DXIL, JSON, logs, capturas PNG).
  - No edita código C++ en `src/` ni ejecuta corridas del juego directamente (salvo documentación y comandos Git de escritura **únicamente** cuando el usuario lo ordene explícitamente).
  - Tras auditar cada entrega de `OPENCODE`, entrega su resumen de 4 puntos y queda en pausa esperando luz verde del usuario antes de ceder el turno o realizar operaciones de Git.
- **Ejecutor (`OPENCODE`):**
  - Implementa código en `src/` y `tools/`, compila `build-relwithdebinfo`, ejecuta pruebas autónomas y precompilación, anuncia cada corrida del juego con `[CORRIDA INICIO]`/`[CORRIDA FIN]` y entrega evidencia exacta en `.agent_bridge/resultado_opencode.md`.
  - **Autonomía total dentro de su ronda:** trabaja de principio a fin sin pedir permiso intermedio para leer, editar, compilar o probar hipótesis; solo se detiene al cumplir el objetivo de la ronda, ante un bloqueo real de entorno o freno de seguridad.
- **Protocolo Estricto por Fases (Hard-Stop — NO NEGOCIABLE):**
  - Cada fase dictada en `.agent_bridge/orden_antigravity.md` tiene alcance cerrado y criterios exactos de cierre.
  - En cuanto `OPENCODE` cumpla todos los criterios de la fase dictada, **DEBE DETENERSE DE INMEDIATO** y devolver `.agent_bridge/turno.txt` a `ANTIGRAVITY`, **AUNQUE aparezcan errores nuevos en la corrida de prueba**.
  - **PROHIBIDO** que `OPENCODE` o `ANTIGRAVITY` abran correcciones extra sobre errores nuevos o fuera de alcance dentro de la misma fase. `ANTIGRAVITY` audita código/logs/PNGs, documenta lo cumplido y cualquier error nuevo detectado, y **se detiene esperando análisis y autorización del usuario** para dictar la siguiente fase o ejecutar `git commit`/`git push`.
- **Política FIX-FORWARD permanente:**
  - Queda **PROHIBIDO** ordenar rollbacks o revertir features/arquitectura planificada ante crashes (`0xC0000005`), `DXGI_ERROR_DEVICE_HUNG` o regresiones de integración: se diagnostica la causa raíz con evidencia primaria y se **corrige hacia adelante**.
  - **Cuándo SÍ aplica revertir:** únicamente en sondas temporales `[TEMP-DIAG-*]` al cerrar ronda o en micro-optimizaciones especulativas ya comprobadas inútiles.
- **Cero regresiones silenciosas:** Prohibido parchar a ciegas, hardcodear hashes de PSOs/shaders para ocultar bugs o desactivar draws/PSOs del juego.

---

## 2. Regla Permanente de Auditoría Adversarial (Obligatoria para `ANTIGRAVITY`)

1. **PROHIBIDO parafrasear o dar por bueno `resultado_opencode.md`:** Nunca redactes una auditoría ni una nueva ronda basándote únicamente en el resumen de `OPENCODE`.
2. **Apertura obligatoria de evidencia primaria:** Antes de concluir o proponer fixes, abre y verifica directamente la evidencia real:
   - Código fuente exacto (`archivo:línea` en `src/` y `tools/`).
   - Binarios reales cuando haya síntomas gráficos o de shader: desensamblado RDNA2 (`llvm-objdump --mcpu=gfx1030` sobre `isa_cache/`), IR compilado (`dxc -dumpbin` sobre `shader_cache/`), JSON del `RenderPassGraph` / `StageInspector`, logs completos y **capturas PNG inspeccionadas visualmente** (`verify_*.png`, `stage_*.png`, `cold_progress/*.png`).
3. **Hipótesis alternativa ("abogado del diablo"):** Ante cualquier explicación aparentemente limpia, formula y comprueba al menos una explicación alternativa o contradicción en los datos (ej.: *"si el bloqueo fuera solo `Z == 0`, ¿por qué los draws reales con `Z == 1` también dieron `0.00%`?"*).
4. **Prohibido descartar banderas rojas sin prueba directa:** Nunca marques un síntoma, aviso, pico de RAM/VRAM, `DepthEnable=FALSE`, `0` audio o regresión visual como "descartado" o "menor" sin comprobarlo en código/log/captura en el escenario real.
5. **Verificación obligatoria de cierre documental y limpieza:** Auditar siempre `0` sondas `[TEMP-DIAG-*]` en `src/`, actualización real de `BLOQUEOS_SUPERADOS.md` (append-only) y `SESION_ACTUAL.md`, y cumplimiento del formato de 4 puntos.

---

## 3. Gobernanza Append-Only de `BLOQUEOS_SUPERADOS.md` y Arquitectura Documental

Al iniciar cualquier sesión nueva, lee primero `BLOQUEOS_SUPERADOS.md`, `ESTADO_PROYECTO.md` y `SESION_ACTUAL.md` (más `REPORTE_DX12.md` si aplica) antes de inspeccionar código.

### 3.1 Regla Permanente de `BLOQUEOS_SUPERADOS.md` (NO NEGOCIABLE)
- Archivo estrictamente **append-only**: jamás borrar ni reescribir entradas previas.
- **Prohibido** cerrar una ronda con bloqueos resueltos o ejecutar `git commit`/`git push` sin actualizar en el mismo cambio `BLOQUEOS_SUPERADOS.md` y `SESION_ACTUAL.md` (y `ESTADO_PROYECTO.md`/`REPORTE_DX12.md`/`README.md` cuando cambie un hito).
- **5 campos obligatorios por cada entrada:**
  1. **Síntoma exacto** (frame, métrica, error o captura).
  2. **Causa raíz comprobada** (incluyendo hipótesis refutadas/descartes para no reabrirlas).
  3. **Fix aplicado y archivos tocados** (`archivo:función`).
  4. **Verificación medida** (Gate 1/2, FPS, errores D3D12, capturas o microtests).
  5. **Invariante anti-regresión** (regla concreta que protege el fix a futuro).

### 3.2 Resto de documentos del proyecto
- **`ESTADO_PROYECTO.md`:** Foto fija verificada (solo logros medidos y nombres resumidos de bloqueos activos; sin planes ni tareas).
- **`SESION_ACTUAL.md` (ciclo obligatorio `0/4 -> 4/4`):** Tablero vivo de 5 secciones (`1. Fases`, `2. Diagnóstico Vivo`, `3. Cambios en el Árbol y Sondas`, `4. Siguiente Acción Inmediata`, `5. Bitácora Condensada` máx. 10 hitos) con encabezado vivo:
  `Compactaciones: X/4 | Última actualización: HH:MM | Fase activa: **...**`
  - Tras **CADA** compactación (`1/4`, `2/4`, `3/4`), la primera línea de respuesta DEBE anunciar `[COMPACTACIÓN X/4 | SESION_ACTUAL.md actualizado HH:MM]` y actualizar `SESION_ACTUAL.md` antes de continuar.
  - Al llegar a `4/4`: pausa de análisis y retroalimentación, poda de bloqueos cerrados y reinicio `4/4 -> 0/4`.
  - Al actualizar `SESION_ACTUAL.md` en hitos o cierres de turno, imprimir `[SESION_ACTUAL HH:MM | Comp X/4 | Fase <nombre corto>]`.

---

## 4. Protocolo `.agent_bridge/` y Formato Obligatorio de 4 Puntos

### 4.1 Resumen corto obligatorio de 4 puntos (ambos agentes)
En **TODA** respuesta de `ANTIGRAVITY` al usuario y al inicio de **TODO** `.agent_bridge/resultado_opencode.md` (y consola de `OPENCODE`), usar estrictamente estos 4 puntos sin relleno:
- **Qué encontré:** hallazgos exactos en código, ISA/DXIL, JSON, logs o capturas.
- **Qué hice:** auditoría, cambios aplicados, decisión u orden redactada.
- **Qué vi:** evidencia real medida (FPS, VRAM/RAM, errores/warnings D3D12, microtests, capturas).
- **Qué vamos a hacer:** siguiente paso exacto y criterio de éxito verificable.

### 4.2 Anuncio exclusivo de corridas del juego (`OPENCODE`)
No reportar en chat comandos rutinarios (`cmake`, `ninja`, `rg`). En **cada** corrida del juego anunciar:
- **Antes:** `[CORRIDA INICIO] Tipo: <...> | Timeout: <Xs> | Flags/Env clave: <...> | Objetivo / Qué espera capturar: <...>`
- **Al terminar:** `[CORRIDA FIN] Estatus: <OK/EARLY_EXIT/TIMEOUT> | Exit: <0x...> | Duración: <Xs> | Frame/FPS: <...> | Errores: <...> | Avisos: <...> | VRAM/RAM pico: <X / Y MB> | Captura obtenida: <...>`

### 4.3 Turnos, anti-muerte y blindaje de `.agent_bridge/`
- Archivos del puente activo DX12: `.agent_bridge/turno.txt` (`ANTIGRAVITY` | `OPENCODE`), `.agent_bridge/wait_turn.ps1` (y compatibilidad con `.agent_bridge/esperar_turno.ps1` si aplica), `.agent_bridge/orden_antigravity.md`, `.agent_bridge/resultado_opencode.md`.
- **Regla anti-muerte:** Al esperar turno con `wait_turn.ps1`, si el shell corta por timeout sin cambio de turno, relanzar en silencio tras releer `turno.txt` sin cerrar la sesión.
- **Cierre obligatorio de cada `.agent_bridge/orden_antigravity.md`:** exigir a `OPENCODE` (1) actualizar `BLOQUEOS_SUPERADOS.md` (append-only) y `SESION_ACTUAL.md`, (2) entregar el resumen de 4 puntos al inicio de `resultado_opencode.md` y consola, y (3) verificar `0` sondas `[TEMP-DIAG-*]` en `src/`.
- **Blindaje anti-borrado:** Queda **PROHIBIDO** borrar la carpeta `.agent_bridge/` completa ni eliminar archivos permanentes de infraestructura (`wait_turn.ps1`, `esperar_turno.ps1`, `turno.txt`, `TURNO.txt`, `DUO_*.md`, `ROADMAP_MAESTRO_V1.md`, `plan_ronda*_pendiente.md`).

---

## 5. Estándares Técnicos: C++20 / DirectX 12 (Agility SDK 618) / Lifter RDNA2→DXIL / Precompilación

- **Rigor de API explícita:** Grafo determinista de render passes, transiciones/barreras exactas (`prev -> target -> prev`), propiedad RAII estricta, cero UB, cero offsets adivinados en blobs Scarlett (solo contraste binario controlado y verificación empírica).
- **Invariantes permanentes del motor DX12:**
  - Dynamic Descriptor Ring estrictamente dentro de `[1..65 535]` (por máscara RDNA2 `S_AND_B32 s9, s9, 0xC000FFFF`).
  - Conservar copia local `local_tbl` anti-Write-Combined al leer tablas del Upload Ring.
  - Durante Bink2 fullscreen NUNCA omitir `Dispatch` (compute), `Copy*`, barreras ni `WriteBufferImmediate`/fences.
  - Conservar `blk11a40_guard` (aislamiento silencioso `0x11A27`) y **NUNCA** activar Page Heap global (`gflags`).
  - Evitar refactorizaciones masivas de archivos `>950` líneas en medio de debugging gráfico abierto.
- **Lifter RDNA2→DXIL y caché de shaders (`isa_cache/` + `shader_cache/`):**
  - Los ABIs activos por etapa y conteos de caché viven exclusivamente en `SESION_ACTUAL.md`.
  - No modificar `src/shader_dxil/` ni bumpear ABIs salvo bug comprobado con evidencia primaria (`llvm-objdump` + `dxc -dumpbin`). Cuando cambie el lifter: `mendoza_dxil_microtest` **100% PASS** (con microtests específicos del bug) + regeneración limpia vía `mendoza_shader_precompile.exe` / `tools/Mendoza_GTAVI_Prelaunch.ps1`.
  - Mantener sincronizadas las claves de hash/etapas entre `mendoza_shader_precompile.exe` y el runtime `Dx12PipelineManager`, e incluir todos los estados fijos relevantes (Blend, Depth, Stencil, GS `RECTLIST`) en las claves anti-stale de `ID3D12PipelineLibrary1`.
- **Protocolo obligatorio para sondas `[TEMP-DIAG-*]`:**
  1. `flush()` inmediato a disco y marcador final `[TEMP-DIAG-<TAG>] DONE`.
  2. Corte temprano obligatorio con `--stop-on-log` / `--stop-on-count` / `--stop-on-file`.
  3. Retirar el 100% de las referencias `[TEMP-DIAG-*]` de `src/` antes de cerrar ronda (`0` coincidencias verificadas).
- **Compilación, rutas locales y tooling verificado (`tools/env_tools.json`):**
  - Compilar siempre `build-relwithdebinfo` (0 errores en todos los targets: `mendoza_gtavi.dll`, `mendoza_shader_precompile.exe`, `mendoza_dxil_microtest.exe`, etc.) y desplegar `mendoza_gtavi.dll` en la raíz. Al editar headers `.h`, verificar recompilación de todos los `.cpp` dependientes.
  - Instalaciones externas nuevas autorizadas: obligatoriamente en `"H:\Archivos de Programa\<herramienta>"`.
  - **Python explícito:** `"H:\Archivos de Programa\vcpkg\downloads\tools\python\python-3.15.2-x64\python.exe"` para `tools/run_test.py` y scripts del proyecto (nunca alias de Microsoft Store); `"H:\Archivos de Programa\Python312\python.exe"` únicamente para visión/OCR auxiliar (Pillow/numpy/OpenCV/RapidOCR/Tesseract).
  - **Tooling RDNA2/DXIL verificado en `H:\`:**
    - `dxc.exe`: `H:\Archivos de Programa\Vulkan SDK\Bin\dxc.exe` (inspección DXIL con `-dumpbin`).
    - Desensamblado RDNA2 (`gfx1030`): `H:\Archivos de Programa\RGA\2.15\utils\lc\opencl\bin\llvm-objdump.exe` (`-d --mcpu=gfx1030`) y `amdgpu-dis.exe` (`RGA\2.15\utils\lc\disassembler\`).
    - Perfilado / Captura: RenderDoc `1.47` (`H:\Archivos de Programa\RenderDoc\1.47\RenderDoc_1.47_64`), Tracy `0.15.0` (`H:\Archivos de Programa\Tracy\0.15.0`).
  - Antes de lanzar `tools/run_test.py`, verificar que no existan instancias previas de `game_scarlett_master` o `mendoza_launcher` bloqueando logs o DLL, y mantener la ventana al frente automáticamente.
- **Regla Permanente de Corridas Automatizadas (Prohibido matar compilación activa):**
  - Ninguna corrida automatizada (`tools/run_test.py` / `mendoza_launcher.exe --timeout`) puede cerrar a la fuerza el juego a mitad de una compilación activa de shaders/pipelines (`ModeA` activo o `pending_pso > 0` / `pending_dxil > 0` con avance real).
  - Toda corrida debe operar con **Watchdog Adaptativo por Progreso** (prórroga automática `+120 s` hasta techo seguro `900 s` / `4` prórrogas si hubo avance en los últimos `45 s`, capturando PNG testigo; corte por stall solo tras `>= 60 s` sin avance de `frame` ni `completed_pso`) + **Cierre Ordenado (*Graceful Shutdown*)** (`WM_CLOSE` / evento de salida limpia esperando hasta `15 s` para que `shutdown()` guarde `dx12_pipeline_library.bin` completo, usando terminación forzada solo como último recurso) + **Guardado Atómico** (`*.tmp` + flush a disco + `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING)` en `dx12_pipeline_library.bin`, `.abi`, `.stamp` y `pso_manifest.bin`).

---

## 6. Compuertas de Calidad, Presupuesto de Hardware y Disciplina Git

- **Presupuesto estricto de hardware (RTX 3070 Ti 8 GB / Host 24 GB RAM):**
  - **VRAM:** estrictamente `<= 7 054 MB`.
  - **RAM privada (PrivateUsage / RSS):** estrictamente `<= 16 384 MB` (vigilar picos transitorios en compilación paralela DXC).
- **Compuertas obligatorias por ronda:**
  1. `build-relwithdebinfo`: `0` errores en todos los targets.
  2. `mendoza_dxil_microtest`: `100% PASS`.
  3. **Gate 1 `DEBUG=1`** (`MENDOZA_SKIP_PRELAUNCH=1`, `--press-a`): `0` `[D3D12-DEBUG][ERROR]`, `0` `[D3D12-DEBUG][WARNING]` en caché caliente, `0` DRED, `device_lost = 0`, `InvDesc = 0`, Bink2 4K `<= 15.5–16.0 s` @ `~60–62 FPS`, audio intacto, `0` popup/bloqueo durante la primera cinemática.
  4. **Gate 2 caliente** (`--onboarding-to-world --subtitles`): capturas PNG verificadas visualmente (`verify_*.png`, `stage_*.png`), `0` crashes, `0` `[TEMP-DIAG-*]` en `src/`.
- **Disciplina Git (obligatoria):**
  - **PROHIBIDO** ejecutar `git add`, `git commit`, `git tag` o `git push` por iniciativa propia. Los agentes solo usan comandos de solo lectura (`git status`, `git diff`, `git log`), salvo instrucción explícita y puntual del usuario tras validar una ronda.
  - Verificar siempre que `.gitignore` excluya `.agent_bridge/`, `build*/`, `logs/`, `cache/`, `*.dmp`, `*.pdb`, `*.dll`, `*.exe` y archivos temporales antes de cualquier commit autorizado por el usuario.
