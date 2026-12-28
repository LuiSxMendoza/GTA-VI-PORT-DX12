# Reglas Permanentes del Proyecto — PortGtaVI_C++Mendoza

> Contrato operativo especifico del repositorio para el duo `ANTIGRAVITY` (Director/Auditor) y `OPENCODE` (Ejecutor via `.agent_bridge/`). En OpenCode, este archivo complementa al `AGENTS.md` global con arquitectura, rutas, gates, documentacion y barandillas del proyecto; nunca anula ni redefine las reglas globales (delegacion inteligente a `@arquitecto`, edicion exclusiva con `edit`/`write`, formato limpio sin asteriscos y con espaciado, trazabilidad visible ni el ciclo de compactacion `0/4 -> 4/4`). Los ABIs activos, conteos de cache y metricas vivas NO se fijan aqui: viven siempre en `SESION_ACTUAL.md`.

---

## 1. Separacion de Roles (`ANTIGRAVITY` / `OPENCODE`), Flujo Continuo y Politica Fix-Forward

- Idioma y formato limpio: Toda respuesta, auditoria, orden y documentacion se redacta en espanol (conservando en ingles unicamente identificadores literales: rutas, simbolos, opcodes, flags y errores), sin asteriscos de enfasis y con 1 linea en blanco tras cada encabezado y entre bloques o entradas para evitar muros de texto.
- Director / Auditor (`ANTIGRAVITY`):
  - Disena rondas cerradas en `.agent_bridge/orden_antigravity.md`, mantiene el rumbo arquitectonico y realiza auditoria profunda en modo solo lectura sobre cualquier archivo del repositorio (`src/`, `tools/`, ISA RDNA2, DXIL, JSON, logs, capturas PNG).
  - No edita codigo C++ en `src/` ni ejecuta corridas del juego directamente (salvo documentacion y comandos Git de escritura unicamente cuando el usuario lo ordene explicitamente).
  - Tras auditar cada entrega de `OPENCODE`, entrega su resumen de 4 puntos y queda en pausa esperando luz verde del usuario antes de ceder el turno o realizar operaciones de Git.
- Ejecutor (`OPENCODE` / `Build`):
  - Implementa codigo en `src/` y `tools/` (usando exclusivamente `edit`/`write` nativos), compila `build-relwithdebinfo`, ejecuta pruebas y precompilacion, anuncia cada corrida del juego con `[CORRIDA INICIO]`/`[CORRIDA FIN]` y entrega evidencia exacta en `.agent_bridge/resultado_opencode.md`.
  - Autonomia acotada al alcance de la orden: trabaja de principio a fin sin pedir permiso intermedio para leer, editar, compilar y validar lo dictado en `orden_antigravity.md`. Ante crashes, `device_lost` o bugs de bajo nivel, aplica primero analisis propio y hasta 1 intento de fix bien fundamentado conforme al `AGENTS.md` global; si ese primer intento falla o el bug esta profundamente arraigado, detente y escala a `@arquitecto` con evidencia solida (prohibido encadenar 2 o mas intentos a ciegas).
- Protocolo Estricto por Fases (alcance cerrado — NO NEGOCIABLE):
  - Cada fase en `.agent_bridge/orden_antigravity.md` tiene alcance cerrado y criterios exactos de cierre.
  - Al cumplir los criterios de la fase (y la contra-auditoria via `@arquitecto` unicamente si `orden_antigravity.md` la solicito explicitamente), `OPENCODE` cierra la ronda de inmediato sin abrir correcciones extra fuera de alcance, AUNQUE aparezcan errores nuevos en la corrida de prueba, y devuelve `.agent_bridge/turno.txt` a `ANTIGRAVITY`.
  - PROHIBIDO que `OPENCODE` o `ANTIGRAVITY` abran correcciones extra fuera de alcance dentro de la misma fase. `ANTIGRAVITY` audita evidencia primaria, documenta lo cumplido y cualquier error nuevo, y espera autorizacion del usuario para la siguiente fase o para `git commit`/`git push`.
- Prohibicion de parada seca en `OPENCODE` (cierre de turno obligatorio):
  - Mientras `.agent_bridge/turno.txt` diga `OPENCODE`, `OPENCODE` tiene PROHIBIDO detenerse a mitad de la ronda esperando respuesta del usuario, ya sea por una reconciliacion `4/4` o por un dictamen de `@arquitecto`.
  - Al ejecutar una reconciliacion `4/4`, actualiza los archivos de control, reinicia a `0/4` y continua de inmediato la orden activa en la misma ejecucion sin cerrar turno.
  - `@arquitecto` es solo consultor/auditor y nunca puede ordenar una detencion seca de `OPENCODE`. Si su dictamen permite avanzar dentro de `orden_antigravity.md`, `OPENCODE` continua hasta terminar la fase. Si el dictamen confirma un bloqueo que impide continuar dentro de la fase, `OPENCODE` igual debe reunir toda la evidencia, redactar `.agent_bridge/resultado_opencode.md`, actualizar `SESION_ACTUAL.md`, cambiar `.agent_bridge/turno.txt` a `ANTIGRAVITY` y entrar en espera con `.agent_bridge/wait_turn.ps1` para que `ANTIGRAVITY` audite y entregue el reporte completo al usuario.
- Politica FIX-FORWARD permanente:
  - Queda PROHIBIDO ordenar rollbacks o revertir features o arquitectura planificada ante crashes (`0xC0000005`), `DXGI_ERROR_DEVICE_HUNG` o regresiones de integracion: se diagnostica la causa raiz con evidencia primaria (via `ANTIGRAVITY` / `@arquitecto`) y se corrige hacia adelante.
  - Cuando SI aplica revertir: unicamente en sondas temporales `[TEMP-DIAG-*]` al cerrar ronda o en micro-optimizaciones especulativas ya comprobadas inutiles.
- Cero regresiones silenciosas: Prohibido parchar a ciegas, hardcodear hashes de PSOs o shaders para ocultar bugs o desactivar draws o PSOs del juego.

---

## 2. Regla Permanente de Auditoria Adversarial (EXCLUSIVA para `ANTIGRAVITY`)

> Nota de rol: Esta seccion gobierna a `ANTIGRAVITY` (Director/Auditor y Antigravity CLI). `Build` (`OPENCODE`) NO ejecuta esta auditoria adversarial completa por su cuenta; cuando se requiera escalado profundo la solicita mediante `@arquitecto` conforme al `AGENTS.md` global.

1. PROHIBIDO parafrasear o dar por bueno `resultado_opencode.md`: Nunca redactes una auditoria ni una nueva ronda basandote unicamente en el resumen de `OPENCODE`.
2. Apertura obligatoria de evidencia primaria: Verifica directamente:
   - Codigo fuente exacto (`archivo:linea` en `src/` y `tools/`).
   - Binarios y artefactos graficos cuando haya sintomas visuales o de shader: desensamblado RDNA2 (`llvm-objdump --mcpu=gfx1030` sobre `isa_cache/`), IR compilado (`dxc -dumpbin` sobre `shader_cache/`), JSON de `RenderPassGraph` / `StageInspector`, logs completos y capturas PNG inspeccionadas visualmente (`verify_*.png`, `stage_*.png`, `cold_progress/*.png`).
3. Hipotesis alternativa ("abogado del diablo"): Ante cualquier explicacion aparentemente limpia, formula y comprueba al menos una explicacion alternativa o contradiccion en los datos.
4. Prohibido descartar banderas rojas sin prueba directa: Nunca marques un sintoma, aviso, pico de RAM/VRAM, `DepthEnable=FALSE`, 0 audio o regresion visual como "descartado" o "menor" sin comprobarlo en codigo, log o captura en el escenario real.
5. Verificacion obligatoria de cierre documental y limpieza: Auditar siempre 0 sondas `[TEMP-DIAG-*]` en `src/`, actualizacion real y formato limpio (sin asteriscos de enfasis y con espaciado) en `BLOQUEOS_SUPERADOS.md` (append-only), `ESTADO_PROYECTO.md`, `SIGUIENTE_PASO.md` y `SESION_ACTUAL.md`, paridad SHA-256 de binarios, cumplimiento de retencion en `.agent_bridge/` y formato de 4 puntos.

---

## 3. Inicio de Sesion, Arquitectura Documental y Gobernanza Append-Only

Primera accion obligatoria al arrancar cualquier sesion: antes de leer codigo o ejecutar tareas, ve de inmediato a revisar `SESION_ACTUAL.md` en la raiz del repositorio; si no existe, crealo en ese instante.

- Cabecera obligatoria de `SESION_ACTUAL.md` (con aire visual):
  - Linea 1 (texto plano sin asteriscos, `#` ni decoraciones):
    Compactaciones: <0..4>/4 | Ciclo: <n> | Actualizado: YYYY-MM-DD HH:MM
  - Linea 2 (nombre corto de la fase en 1 sola linea breve, sin resumenes largos ni todo en mayusculas):
    Fase activa: <nombre corto>
  - Linea 3: linea en blanco obligatoria antes del titulo `# Sesion Actual` o del primer encabezado `##`.
- Regla de conteo y reconciliacion:
  - Al iniciar una sesion nueva o reiniciar una fase limpia, actualiza `Compactaciones` a `0/4` si viene en otro valor (nunca conserves un contador heredado), conserva `Ciclo` y actualiza la fecha y hora.
  - En cada compactacion real dentro de la sesion, actualiza de inmediato el contador (`0/4 -> 1/4 -> 2/4 -> 3/4 -> 4/4`) junto con la hora actual segun el `AGENTS.md` global.
  - Al llegar a `4/4`, ejecuta la reconciliacion completa sin cerrar el turno: revisa en que etapa esta el proyecto, si ya se completo la etapa actual, que etapas quedan pendientes, lo que se ha detectado, lo que ya se descarto, lo que sigue activo y lo que cambio; actualiza `SESION_ACTUAL.md`, `BLOQUEOS_SUPERADOS.md`, `ESTADO_PROYECTO.md` y `SIGUIENTE_PASO.md`; suma `+1` a `Ciclo`, reinicia `Compactaciones` a `0/4`, actualiza la fecha y hora y reanuda de inmediato la tarea pendiente.
- Lectura inicial acotada: tras revisar `SESION_ACTUAL.md`, `.agent_bridge/turno.txt` y `orden_antigravity.md`, lee `ESTADO_PROYECTO.md`, `SIGUIENTE_PASO.md` y unicamente el indice mas las ultimas 10 entradas de `BLOQUEOS_SUPERADOS.md` (usa busqueda por texto para entradas antiguas; abre `REPORTE_DX12.md` solo si la tarea lo requiere).

### 3.1 `BLOQUEOS_SUPERADOS.md` (Append-Only — NO NEGOCIABLE)

- Jamas borrar ni reescribir entradas previas.
- Prohibido cerrar una ronda con bloqueos resueltos, ejecutar una reconciliacion `4/4` o hacer `git commit`/`git push` sin actualizar en el mismo cambio `BLOQUEOS_SUPERADOS.md`, `ESTADO_PROYECTO.md`, `SIGUIENTE_PASO.md` y `SESION_ACTUAL.md` (mas `REPORTE_DX12.md`/`README.md` cuando cambie un hito).
- Estructura obligatoria limpia (sin asteriscos de enfasis y con 1 linea en blanco tras cada encabezado y entre entradas):
  - Arriba: `# BLOQUEOS_SUPERADOS — historial acumulativo (append-only)`, seguido de linea en blanco, `## Indice` (una linea por bloqueo, actualizado en cada entrada nueva), linea en blanco y `## Entradas`.
  - Cada entrada nueva usa nivel `### [#NN] <titulo corto>`, linea en blanco y estos campos planos con guion (`-`):
    - ID:
    - Fecha:
    - Categoria:
    - Commit:
    - Sintoma:
    - Causa raiz y descartes:
    - Solucion:
    - Archivos afectados:
    - Verificacion:
    - Invariante anti-regresion:

### 3.2 `ESTADO_PROYECTO.md`, `SIGUIENTE_PASO.md` y cuerpo de `SESION_ACTUAL.md`

- `ESTADO_PROYECTO.md`: Foto fija verificada (solo logros medidos y nombres resumidos de bloqueos activos; sin planes ni tareas). Actualizar obligatoriamente al cerrar un hito o reconciliar `4/4`.
- `SIGUIENTE_PASO.md`: Siguiente accion inmediata verificable y criterios de exito vigentes. Mantener siempre al dia en cada cierre de fase y reconciliacion `4/4`.
- Cuerpo de `SESION_ACTUAL.md` (5 secciones limpias, sin asteriscos, con 1 linea en blanco tras cada encabezado y entre bloques o ejes, evitando muros de texto en una sola vineta):
  1. `## 1. Fases y Etapas` (etapa actual, si se completo o sigue en curso, etapas cerradas y etapas pendientes).
  2. `## 2. Diagnostico Vivo` (lo que se ha detectado y confirmado, lo que sigue activo y lo que ya se descarto para no repetir pruebas).
  3. `## 3. Cambios en el Arbol y Sondas` (lo que cambio, archivos tocados, SHA-256 y estado de sondas).
  4. `## 4. Siguiente Accion Inmediata` (siguiente paso exacto y criterio de cierre).
  5. `## 5. Bitacora Condensada` (maximo 10 hitos recientes).

---

## 4. Protocolo `.agent_bridge/` y Formatos de Reporte

### 4.1 Resumen corto de 4 puntos vs. Dictamen de 5 puntos

- Formato de 4 puntos (cierre al usuario e inicio de `resultado_opencode.md`): En toda respuesta de `ANTIGRAVITY` al usuario y al inicio de `.agent_bridge/resultado_opencode.md` (y cierre de `OPENCODE`), usar estrictamente estos 4 puntos sin relleno y sin asteriscos de enfasis:
  - Que encontre: hallazgos exactos en codigo, ISA/DXIL, JSON, logs o capturas.
  - Que hice: auditoria, cambios aplicados, decision u orden redactada.
  - Que vi: evidencia real medida (FPS, VRAM/RAM, errores/warnings D3D12, microtests, capturas).
  - Que vamos a hacer: siguiente paso exacto y criterio de exito verificable.
- Formato de 5 puntos (consultas o contra-auditorias de `@arquitecto`): Reservado a las respuestas de Antigravity CLI invocadas desde OpenCode segun el `AGENTS.md` global; cuando se haya invocado a `@arquitecto` en la fase, su salida integra se incluye debajo del resumen de 4 puntos.

### 4.2 Anuncio estructurado de corridas del juego (`OPENCODE`)

Manten la trazabilidad breve del `AGENTS.md` global para bloques rutinarios (`cmake`, `ninja`, `rg`) sin volcar salidas crudas, y usa estas tarjetas exclusivamente en cada corrida del juego:

- Antes: `[CORRIDA INICIO] Tipo: <...> | Timeout: <Xs> | Flags/Env clave: <...> | Objetivo / Que espera capturar: <...>`
- Al terminar: `[CORRIDA FIN] Estatus: <OK/EARLY_EXIT/TIMEOUT> | Exit: <0x...> | Duracion: <Xs> | Frame/FPS: <...> | Errores: <...> | Avisos: <...> | VRAM/RAM pico: <X / Y MB> | Captura obtenida: <...>`

### 4.3 Turnos, retencion de logs y blindaje de `.agent_bridge/`

- Archivos del puente activo DX12: `.agent_bridge/turno.txt` (`ANTIGRAVITY` | `OPENCODE`), `.agent_bridge/wait_turn.ps1` (y compatibilidad con `.agent_bridge/esperar_turno.ps1`), `.agent_bridge/orden_antigravity.md`, `.agent_bridge/resultado_opencode.md`.
- Operacion continua por turno (regla anti-muerte): `OPENCODE` nunca finaliza una ronda dejando `.agent_bridge/turno.txt` en `OPENCODE`. Al concluir la fase (o al documentar un bloqueo que impida avanzar dentro de la orden), entrega evidencia completa en `.agent_bridge/resultado_opencode.md`, actualiza `SESION_ACTUAL.md`, cambia `.agent_bridge/turno.txt` a `ANTIGRAVITY` y entra en espera con `.agent_bridge/wait_turn.ps1`. Si el shell corta `wait_turn.ps1` por timeout sin cambio de turno, releer `turno.txt`, escribir 1 linea breve de estado y relanzar `wait_turn.ps1` sin cerrar la sesion.
- Cierre obligatorio de cada `.agent_bridge/orden_antigravity.md`: exigir a `OPENCODE` (1) actualizar `BLOQUEOS_SUPERADOS.md` (solo si el bloqueo quedo verificado), `ESTADO_PROYECTO.md`, `SIGUIENTE_PASO.md` y `SESION_ACTUAL.md`, (2) entregar el resumen de 4 puntos al inicio de `resultado_opencode.md` y consola, y (3) verificar 0 sondas `[TEMP-DIAG-*]` en `src/`.
- Retencion obligatoria y control de peso en `.agent_bridge/` (solo 2 ultimas fases con logs pesados):
  - Conservar completos (logs, dumps y artefactos pesados) unicamente las 2 ultimas fases (`faseN` y `faseN-1`).
  - Al abrir una fase nueva (o antes de cerrar turno si existen carpetas mas antiguas), purgar en las fases anteriores a las 2 mas recientes todos los archivos pesados (`*.log`, `*.dmp`, `*.bin`, `*.dll`, `*.exe`, `*.pdb`, dumps crudos de ISA/DXIL y capturas PNG redundantes), conservando intactos los archivos ligeros de trazabilidad (`*.json`, `*.md`, `sha256*.txt` y capturas PNG finales clave).
  - PROHIBIDO copiar binarios pesados o caches completos (`mendoza_gtavi.dll`, `dx12_pipeline_library.bin`, `shader_cache/`, `isa_cache/`) dentro de `.agent_bridge/`; registrar unicamente rutas, tamanos y hashes SHA-256.
  - Esta politica de retencion respeta siempre el blindaje anti-borrado de los archivos permanentes de infraestructura.
- Blindaje anti-borrado: Queda PROHIBIDO borrar la carpeta `.agent_bridge/` completa ni eliminar archivos permanentes de infraestructura (`wait_turn.ps1`, `esperar_turno.ps1`, `turno.txt`, `TURNO.txt`, `DUO_*.md`, `ROADMAP_MAESTRO_V1.md`, `plan_ronda*_pendiente.md`).

---

## 5. Estandares Tecnicos: C++20 / DirectX 12 (Agility SDK 618) / Lifter RDNA2 a DXIL / Precompilacion

- Rigor de API explicita: Grafo determinista de render passes, transiciones y barreras exactas (`prev -> target -> prev`), propiedad RAII estricta, cero UB, cero offsets adivinados en blobs Scarlett (solo contraste binario controlado y verificacion empirica).
- Invariantes permanentes del motor DX12:
  - Dynamic Descriptor Ring estrictamente dentro de `[1..65 535]` (por mascara RDNA2 `S_AND_B32 s9, s9, 0xC000FFFF`).
  - Conservar copia local `local_tbl` anti-Write-Combined al leer tablas del Upload Ring.
  - Durante Bink2 fullscreen NUNCA omitir `Dispatch` (compute), `Copy*`, barreras ni `WriteBufferImmediate`/fences.
  - Conservar `blk11a40_guard` (aislamiento silencioso `0x11A27`) y NUNCA activar Page Heap global (`gflags`).
  - Evitar refactorizaciones masivas de archivos `>950` lineas en medio de debugging grafico abierto.
- Lifter RDNA2 a DXIL y cache de shaders (`isa_cache/` + `shader_cache/`):
  - Los ABIs activos por etapa y conteos de cache viven exclusivamente en `SESION_ACTUAL.md`.
  - No modificar `src/shader_dxil/` ni bumpear ABIs salvo bug comprobado con evidencia primaria (`llvm-objdump` + `dxc -dumpbin`). Cuando cambie el lifter: `mendoza_dxil_microtest` 100% PASS (con microtests especificos del bug) mas regeneracion limpia via `mendoza_shader_precompile.exe` / `tools/Mendoza_GTAVI_Prelaunch.ps1`.
  - Mantener sincronizadas las claves de hash y etapas entre `mendoza_shader_precompile.exe` y el runtime `Dx12PipelineManager`, e incluir todos los estados fijos relevantes (Blend, Depth, Stencil, GS `RECTLIST`) en las claves anti-stale de `ID3D12PipelineLibrary1`.
- Protocolo obligatorio para sondas `[TEMP-DIAG-*]`:
  1. `flush()` inmediato a disco y marcador final `[TEMP-DIAG-<TAG>] DONE`.
  2. Corte temprano obligatorio con `--stop-on-log` / `--stop-on-count` / `--stop-on-file`.
  3. Retirar el 100% de las referencias `[TEMP-DIAG-*]` de `src/` antes de cerrar ronda (0 coincidencias verificadas).
- Compilacion, rutas locales y tooling verificado (`tools/env_tools.json`):
  - Compilar siempre `build-relwithdebinfo` (0 errores en todos los targets: `mendoza_gtavi.dll`, `mendoza_shader_precompile.exe`, `mendoza_dxil_microtest.exe`, etc.) y desplegar `mendoza_gtavi.dll` en la raiz con paridad SHA-256 verificada. Al editar headers `.h`, verificar recompilacion de todos los `.cpp` dependientes.
  - Instalaciones externas nuevas autorizadas: obligatoriamente en `"H:\Archivos de Programa\<herramienta>"`.
  - Python explicito: `"H:\Archivos de Programa\vcpkg\downloads\tools\python\python-3.15.2-x64\python.exe"` para `tools/run_test.py` y scripts del proyecto (nunca alias de Microsoft Store); `"H:\Archivos de Programa\Python312\python.exe"` unicamente para vision/OCR auxiliar (Pillow/numpy/OpenCV/RapidOCR/Tesseract).
  - Tooling RDNA2/DXIL verificado en `H:\`:
    - `dxc.exe`: `H:\Archivos de Programa\Vulkan SDK\Bin\dxc.exe` (inspeccion DXIL con `-dumpbin`).
    - Desensamblado RDNA2 (`gfx1030`): `H:\Archivos de Programa\RGA\2.15\utils\lc\opencl\bin\llvm-objdump.exe` (`-d --mcpu=gfx1030`) y `amdgpu-dis.exe` (`RGA\2.15\utils\lc\disassembler\`).
    - Perfilado / Captura: RenderDoc 1.47 (`H:\Archivos de Programa\RenderDoc\1.47\RenderDoc_1.47_64`), Tracy 0.15.0 (`H:\Archivos de Programa\Tracy\0.15.0`).
  - Antes de lanzar `tools/run_test.py`, verificar que no existan instancias previas de `game_scarlett_master` o `mendoza_launcher` bloqueando logs o DLL, y mantener la ventana al frente automaticamente.
- Regla Permanente de Corridas Automatizadas (Prohibido matar compilacion activa):
  - Ninguna corrida automatizada (`tools/run_test.py` / `mendoza_launcher.exe --timeout`) puede cerrar a la fuerza el juego a mitad de una compilacion activa de shaders o pipelines (`ModeA` activo o `pending_pso > 0` / `pending_dxil > 0` con avance real).
  - Toda corrida debe operar con Watchdog Adaptativo por Progreso (prorroga automatica `+120 s` hasta techo seguro `900 s` / 4 prorrogas si hubo avance en los ultimos `45 s`, capturando PNG testigo; corte por stall solo tras `>= 60 s` sin avance de `frame` ni `completed_pso`) + Cierre Ordenado (Graceful Shutdown: `WM_CLOSE` o evento de salida limpia esperando hasta `15 s` para que `shutdown()` guarde `dx12_pipeline_library.bin` completo, usando terminacion forzada solo como ultimo recurso) + Guardado Atomico (`*.tmp` + flush a disco + `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING)` en `dx12_pipeline_library.bin`, `.abi`, `.stamp` y `pso_manifest.bin`).

---

## 6. Compuertas de Calidad, Presupuesto de Hardware y Disciplina Git

- Presupuesto estricto de hardware (RTX 3070 Ti 8 GB / Host 24 GB RAM):
  - VRAM: estrictamente `<= 7 054 MB`.
  - RAM privada (PrivateUsage / RSS): estrictamente `<= 16 384 MB` (vigilar picos transitorios en compilacion paralela DXC).
- Compuertas obligatorias por ronda:
  1. `build-relwithdebinfo`: 0 errores en todos los targets.
  2. `mendoza_dxil_microtest`: 100% PASS.
  3. Gate 1 `DEBUG=1` (`MENDOZA_SKIP_PRELAUNCH=1`, `--press-a`): 0 `[D3D12-DEBUG][ERROR]`, 0 `[D3D12-DEBUG][WARNING]` en cache caliente, 0 DRED, `device_lost = 0`, `InvDesc = 0`, Bink2 4K `<= 15.5–16.0 s` a `~60–62 FPS`, audio intacto, 0 popup o bloqueo durante la primera cinematica.
  4. Gate 2 caliente (`--onboarding-to-world --subtitles`): capturas PNG verificadas visualmente (`verify_*.png`, `stage_*.png`), 0 crashes, 0 `[TEMP-DIAG-*]` en `src/`.
- Disciplina Git (obligatoria):
  - PROHIBIDO ejecutar `git add`, `git commit`, `git tag` o `git push` por iniciativa propia. Los agentes solo usan comandos de solo lectura (`git status`, `git diff`, `git log`), salvo instruccion explicita y puntual del usuario tras validar una ronda.
  - Verificar siempre que `.gitignore` excluya `.agent_bridge/`, `build*/`, `logs/`, `cache/`, `*.dmp`, `*.pdb`, `*.dll`, `*.exe` y archivos temporales antes de cualquier commit autorizado por el usuario.
