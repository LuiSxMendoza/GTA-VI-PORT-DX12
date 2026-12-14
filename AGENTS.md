# Reglas del Proyecto — PortGtaVI_C++Mendoza

> Contrato operativo unificado para **ambos agentes** del dúo (`antigravity` como Director/Auditor y `opencode` como Ejecutor de código y pruebas vía `.agent_bridge/`). Todas las reglas de este documento aplican por igual sin excepciones ni ambigüedades.

## 0. Autonomía Total y Continuidad Estricta en `SESION_ACTUAL.md` (Ciclo `0/4`)
- **Autonomía total (cero confirmaciones):** Trabaja de principio a fin sin pedir permiso al usuario para leer código, editar archivos permitidos por tu rol, compilar, precompilar caché, ejecutar `tools/run_test.py`, probar hipótesis o elegir el siguiente paso técnico. Al imprimir un resumen en el chat o actualizar `SESION_ACTUAL.md`, **no te detengas ni pidas luz verde**: continúa ejecutando de inmediato. Detente únicamente cuando cumplas el objetivo de la ronda/sesión, se active un freno de seguridad, exista un bloqueo real de entorno o el usuario te detenga.
- **PROHIBIDO omitir `SESION_ACTUAL.md` (criterio binario de aprobación):** `SESION_ACTUAL.md` debe mantenerse **siempre al día** con ciclo **`0/4`**. Si se omite actualizar `SESION_ACTUAL.md` antes de devolver el turno en `.agent_bridge/TURNO.txt` (vía `.agent_bridge/esperar_turno.ps1`) o tras un hito/compactación, la entrega **no se aprueba**.
- **Línea obligatoria de encabezado desde el inicio (`Compactaciones: 0/4`):**
  - Al arrancar cualquier sesión técnica nueva, si `SESION_ACTUAL.md` no existe, créalo **de inmediato** con la hora local real (`HH:MM`):
    `Compactaciones: 0/4 | Última actualización: HH:MM | Fase activa: **FASE X — [Nombre corto]**`
- **Actualización obligatoria en hitos reales y cierre de turno:** Cada vez que obtengas resultado de `tools/run_test.py`, confirmes una causa raíz, apliques un fix relevante, cambies de fase y **obligatoriamente antes de devolver el turno en `.agent_bridge/TURNO.txt`**, actualiza las secciones afectadas de `SESION_ACTUAL.md` y refresca `HH:MM` (sin alterar el contador de compactaciones), imprimiendo en el chat visible la etiqueta:
  `[SESION_ACTUAL HH:MM | Comp X/4 | Fase <nombre corto>]`

### PROTOCOLO OBLIGATORIO `SESION_ACTUAL.md` (`0/4 -> 4/4`)
- Mantener `SESION_ACTUAL.md` vivo durante toda la sesión activa con contador fiel de compactaciones `0/4 .. 4/4`, hora local `HH:MM` y fase/turno actual.
- Inmediatamente después de **CADA** compactación (`1/4`, `2/4`, `3/4`), la primera línea de respuesta DEBE anunciar `[COMPACTACIÓN X/4 | SESION_ACTUAL.md actualizado HH:MM]` y actualizar `SESION_ACTUAL.md` antes de continuar.
- Al llegar a **`4/4`**: pausa obligatoria de análisis y retroalimentación (qué funcionó, qué se atascó, desvíos), vaciado de contexto viejo, actualización limpia de `SESION_ACTUAL.md`, reinicio **`4/4 -> 0/4`** y continuación.
- `antigravity` audita en cada ronda que `opencode` cumplió tanto `[CORRIDA INICIO]`/`[CORRIDA FIN]` como el conteo fiel `X/4` en `SESION_ACTUAL.md`.

## 0.1 Reglas Permanentes de Puente Activo (Anti-Muerte) — ambos agentes

> Archivos literales en disco (verificado 2026-12-10): `.agent_bridge/esperar_turno.ps1` (**no** existe `esperar_turno.py`) y `.agent_bridge/TURNO.txt` (claves `TURNO`, `RONDA`, `ARCHIVO`, `TIMESTAMP`).

```powershell
# Ceder turno
powershell -ExecutionPolicy Bypass -File .agent_bridge/esperar_turno.ps1 -CederA <OPENCODE|ANTIGRAVITY> -Ronda <N> -Archivo <archivo.md>
# Espera pasiva bloqueante hasta que TURNO.txt diga OPENCODE
powershell -ExecutionPolicy Bypass -File .agent_bridge/esperar_turno.ps1 -Agente OPENCODE
```

1. **Lectura obligatoria en puente activo:** siempre que `.agent_bridge/` esté activo (al arrancar, al despertar y tras **CADA** compactación), lee `.agent_bridge/TURNO.txt` y verifica `.agent_bridge/esperar_turno.ps1` antes de decidir qué hacer.
2. **Ciclo perpetuo sin salida al chat:**
   - `TURNO=OPENCODE` → lee el `PLAN_RONDA_<RONDA>.md` del campo `ARCHIVO`, ejecútalo (con `[CORRIDA INICIO]`/`[CORRIDA FIN]` en cada lanzamiento del juego), escribe `.agent_bridge/EVIDENCIA_RONDA_{N+1}.md`, actualiza `SESION_ACTUAL.md`, cede el turno a `ANTIGRAVITY` con ronda y archivo exactos, verifica `TURNO.txt` y **sin cerrar la respuesta al usuario** ejecuta `esperar_turno.ps1 -Agente OPENCODE`.
   - `TURNO=ANTIGRAVITY` → **no** te detengas ni pidas confirmación; lanza inmediatamente `esperar_turno.ps1 -Agente OPENCODE`.
3. **Regla anti-muerte por timeout de shell:** si la herramienta corta `esperar_turno.ps1` (exit distinto de `0` o sin `DESPERTAR | TURNO=OPENCODE`), **PROHIBIDO** cerrar el turno o responder "se acabó el tiempo": lee `.agent_bridge/TURNO.txt` y relanza la espera en silencio hasta que `TURNO` cambie a `OPENCODE`.
4. **Sobrevivir a compactaciones (`0/4 -> 4/4`):** primera línea `[COMPACTACIÓN X/4 | SESION_ACTUAL.md actualizado HH:MM]`, actualizar `SESION_ACTUAL.md` (en `4/4` pausa de análisis/retroalimentación y reinicio `4/4 -> 0/4`), releer `.agent_bridge/TURNO.txt` y retomar el bucle sin morir.

## 1. Idioma y Visibilidad en Chat (Ambos Agentes)
- **Idioma:** Redacta siempre en **español** todas tus respuestas en chat, planes de ronda, análisis técnicos, documentación y `SESION_ACTUAL.md` (conservando en inglés únicamente identificadores técnicos literales: nombres de archivos, símbolos, opcodes, flags y errores).

### REGLA DE ANUNCIO DE CORRIDAS DEL JUEGO (EXCLUSIVA PARA LANZAMIENTOS DEL JUEGO)
- **NO** reportar en el chat comandos rutinarios de terminal (`cmake`, `ninja`, `rg`, scripts auxiliares o lecturas); esos quedan únicamente en el historial expandible o en la evidencia de ronda si aporta valor técnico.
- **CADA VEZ que `opencode` lance una corrida del juego** (`tools/run_test.py` o ejecución directa), DEBE anunciar obligatoriamente en el chat estos dos bloques:
  - **ANTES de arrancar:**
    `[CORRIDA INICIO] Tipo: <Gate 1 / Gate 2 / Framedump / Custom> | Timeout: <Xs> | Flags/Env clave: <...> | Objetivo / Qué espera capturar: <...>`
  - **AL TERMINAR (y replicado en `EVIDENCIA_RONDA_N.md`):**
    `[CORRIDA FIN] Estatus: <OK / EARLY_EXIT / TIMEOUT> | Exit: <0x...> | Duración: <Xs> | Frame/FPS: <...> | Errores: <error_count / device_lost / OOM> | Avisos: <warnings/desviaciones o "ninguno"> | VRAM/RAM pico: <X / Y MB> | Captura obtenida: <resultado exacto>`

## 2. Arquitectura de Documentación (4 Archivos Estrictos)
Al iniciar cualquier sesión nueva, lee primero `ESTADO_PROYECTO.md`, `SIGUIENTE_PASO.md` y `SESION_ACTUAL.md` (si existe) antes de inspeccionar código.

- **`ESTADO_PROYECTO.md` (Foto fija / estado actual):**
  - Contiene ÚNICAMENTE lo ya logrado y verificado: hito/rama actual, hasta qué pantalla llega el juego, FPS estables, sistemas confirmados funcionando y solo el nombre resumido de los bloqueos activos.
  - PROHIBIDO incluir recomendaciones, planes de acción o listas de tareas aquí.

- **`SIGUIENTE_PASO.md` (Hoja de ataque):**
  - Detalla los bloqueos activos priorizados (`P1`, `P2`, `P3`...) con síntomas exactos, archivos implicados, recomendaciones técnicas y notas operativas.

- **`BLOQUEOS_SUPERADOS.md` (Histórico cerrado):**
  - Registro cronológico de cada bloqueo ya resuelto y validado en limpio, manteniendo el formato numerado existente.

- **`SESION_ACTUAL.md` (Tablero vivo de sesión — ciclo `0/4`):**
  - Plantilla compacta de **5 secciones**:
    ```markdown
    # Sesión Actual — [Objetivo principal]
    Compactaciones: 0/4 | Última actualización: HH:MM | Fase activa: **FASE X — [Nombre corto]**

    ## 1. Fases
    - [x] **FASE 0:** [Fase terminada — resultado en 1 línea]
    - [>] **FASE 1 (ACTIVA):** [Fase en curso]
    - [ ] **FASE 2:** [Fase pendiente]

    ## 2. Diagnóstico Vivo
    - **Bloqueos abiertos:** [Solo lo no resuelto: síntoma, PSO/VA, métrica]
    - **Confirmado (causa raíz):** [Archivo:función -> causa + `PARCHADO` o `PENDIENTE`]
    - **Hipótesis activas:** [Qué sospechamos y cómo se comprobará]
    - **Descartado (NO reabrir):** [Falsa pista verificada en escenario real]

    ## 3. Cambios en el Árbol y Sondas
    - **Archivos modificados/creados:** [Resumen breve]
    - **Sondas `[TEMP-DIAG-*]` activas:** [Lista o Ninguna]

    ## 4. Siguiente Acción Inmediata
    1. [Siguiente paso concreto a ejecutar]
    2. [Métrica o prueba con la que se validará]

    ## 5. Bitácora Condensada (máx. 10 hitos)
    1. **HH:MM — Hito:** [Resultado real en 1 línea]
    ```
  - **Poda obligatoria (en `4/4` y al resolver bloqueos/fases):** Al resolver un bloqueo, sácalo de `Bloqueos abiertos`, borra sus descartes para no sesgar el siguiente bloqueo y compacta la fase cerrada a 1 línea con `[x]`.
  - **Rigor de evidencia:** Todo dato debe salir de código leído o logs/capturas reales. **Prohibido** marcar una pista como descartada si la sonda no alcanzó el escenario/frame objetivo o si el experimento se revirtió antes de validarlo. **Prohibido** declarar hito de escena 3D visible hasta verificarlo visualmente en `logs/verify_frame_*.png`.
  - Eliminar `SESION_ACTUAL.md` únicamente cuando el usuario lo indique en un cierre de hito.

## 3. Roles del Dúo, Política Fix-Forward y Presupuesto de Hardware
- **Separación de roles en modo dúo (`.agent_bridge/`):**
  - **Director (`antigravity`):** dirige siguiendo `.agent_bridge/ROADMAP_MAESTRO_V1.md`, diseña rondas en `.agent_bridge/PLAN_RONDA_N.md`, tiene **libertad total de lectura y análisis profundo en modo solo lectura** sobre cualquier archivo del repositorio (`src/`, shaders, SPIR-V, ISA, logs, dumps, `logs/verify_frame_*.png`, herramientas) sin restricciones de cuota ni límites de lectura. No modifica código C++ en `src/` ni ejecuta corridas del juego directamente.
  - **Ejecutor (`opencode`):** implementa código en `src/` y `tools/`, compila, instala dependencias autorizadas en `H:\Archivos de Programa\` y ejecuta pruebas/precompilación, anunciando cada corrida del juego con `[CORRIDA INICIO]`/`[CORRIDA FIN]` y entregando evidencia exacta en `.agent_bridge/EVIDENCIA_RONDA_N.md`.
- **Libertad de edición:** En `src/`, `tools/` y documentación no hay archivos vetados cuando la tarea técnica o documental lo requiere. La **única prohibición dura** es el control manual de Git (§6): nunca `git add`/`commit`/`tag`/`push`.
- **Política FIX-FORWARD permanente (obligatoria):**
  - Queda **PROHIBIDO** ordenar rollbacks o revertir features/arquitectura planificada (Fase 2 precompilador, Fase 3 Armas 1–5) ante errores, crashes (`0xC0000005`) o `VK_ERROR_DEVICE_LOST` durante la integración.
  - Ante cualquier fallo en una feature del plan, se mantiene el código implementado, se diagnostica la causa raíz con evidencia y se **corrige hacia adelante** hasta estabilizarlo.
  - **Cuándo SÍ aplica revertir:** únicamente en sondas temporales `[TEMP-DIAG-*]` al cerrar fase o en micro-optimizaciones especulativas desechables ya comprobadas inútiles (ej. caché con `0` aciertos), nunca para huir de un bug en una feature planificada.
- **Cero regresiones y disciplina:** Prohibido parchar a ciegas o esconder bugs desactivando PSOs/draws. Al tocar subsistemas estables, validar que Onboarding, Bink2 4K, audio y `60.0 FPS` sigan intactos con `--press-a`.
- **Presupuesto de hardware:** Respetar **VRAM `7054 MB`** (RTX 3070 Ti 8 GB) y **RAM física `24 GB` en el host** (con `RAM cap` del emulador configurado en `16384 MB`). Vigilar activamente fugas de RAM privada (RSS) y presión de VRAM en cada corrida 3D.

## 4. Compilación, Caché SPIR-V, Rutas y Pruebas
- **Rutas dinámicas:** Nunca asumir rutas absolutas antiguas previas a la mudanza del repo; determinar la raíz real actual dinámicamente.
- **Instalaciones externas:** Cualquier binario, SDK o herramienta nueva autorizada debe instalarse obligatoriamente en `"H:\Archivos de Programa\<herramienta>"` (siempre entrecomillado) y agregarse al `PATH` (persistente y de sesión).
- **Build y headers:** Compilar `build-relwithdebinfo` y desplegar `mendoza_gtavi.dll` en la raíz. Al editar cualquier `.h`, verificar que recompilen todos los `.cpp` dependientes.
- **Política unificada de caché SPIR-V y `vk_pipeline_cache.bin`:**
  - **Por defecto usar caché caliente e invalidación selectiva:** cuando un cambio o sonda afecte a shaders puntuales o a un subconjunto identificable (p. ej. `--invalidate-shader <HASH[,HASH...]>` o re-lift selectivo con `mendoza_precompile.exe --lift-only`), borrar **únicamente** las entradas `.spv`/`.meta` afectadas y **preservar** `cache/vk_pipeline_cache.bin`.
  - **Purga completa solo cuando el cambio afecte globalmente a todos los shaders o al formato `.meta`/ABI** (y únicamente tras confirmar el costo de recompilación y el impacto en `precompile_manifest.bin` / `kLifterAbiHash`).
  - Validar siempre con `spirv-val.exe --target-env vulkan1.3` (o `SPIRV-Tools` in-process vía `--validate-spv`) todo `.spv` regenerado.
- **Ventana terminal visible obligatoria para precompilación de shaders:** toda ejecución de `mendoza_precompile.exe` o cualquier compilación/precompilación masiva de shaders debe invocarse **obligatoriamente** mediante `tools/run_precompile_visible.ps1`, abriendo una ventana de terminal externa visible en tiempo real para el usuario, conservando copia íntegra en `logs/precompile_live.log` y propagando el `exit_code` real.
  - **PROHIBIDO** retener u ocultar la salida del precompilador usando `Select-Object -Last`, redirecciones silenciosas o ejecución oculta en segundo plano.
- **Python explícito:** Ejecutar SIEMPRE con `"H:\Archivos de Programa\vcpkg\downloads\tools\python\python-3.15.2-x64\python.exe"` para `tools/run_test.py` y `tools/render_graph_dag.py` (nunca usar el alias `python` de Microsoft Store). Para visión/OCR auxiliar usar `"H:\Archivos de Programa\Python312\python.exe"` (Pillow/numpy/OpenCV/RapidOCR/Tesseract); nunca para `run_test.py`.
- **Procesos previos:** Antes de ejecutar `run_test.py`, comprobar que no haya instancias activas de `game_scarlett_master` o `mendoza_launcher` bloqueando `logs/mendoza_runtime.log` o la DLL.
- **Ventana al frente:** `tools/run_test.py` debe mantener siempre la lógica de traer automáticamente al frente la ventana del juego al arrancar cada corrida.
- **Pruebas autónomas por defecto:** Todas las pruebas las ejecuta el agente de forma autónoma (`--press-a` para Gate 1 y `--onboarding-to-world` para Gate 2), inspeccionando `logs/verify_frame_*.png`, `logs/mendoza_runtime.log` y `logs/test_summary.json`. **NO lanzar pruebas interactivas** ni pedir intervención del usuario salvo solicitud explícita.

## 5. Higiene de `logs/`, `.agent_bridge/` y Raíz del Repositorio
- Nunca dejar acumular gigabytes de artefactos en `logs/` ni scripts temporales sueltos en la raíz del repositorio (`tmp*.py`, `gr*.py`, etc.).
- `tools/run_test.py` purga automáticamente los artefactos previos de `logs/` al iniciar cada corrida.
- **Blindaje anti-borrado de infraestructura permanente del dúo (`.agent_bridge/`):** En **CUALQUIER** limpieza de proyecto o cierre de hito queda `PROHIBIDO` borrar la carpeta `.agent_bridge/` completa ni eliminar o modificar los 5 archivos permanentes de infraestructura del dúo:
  - `.agent_bridge/esperar_turno.ps1`
  - `.agent_bridge/TURNO.txt`
  - `.agent_bridge/DUO_OPENCODE.md`
  - `.agent_bridge/DUO_ANTIGRAVITY.md`
  - `.agent_bridge/ROADMAP_MAESTRO_V1.md`
  Las limpiezas solo pueden borrar `EVIDENCIA_RONDA_*.md`, `PLAN_RONDA_*.md` y subcarpetas temporales de ronda.

## 6. Política de Git (Obligatoria)
- **NUNCA ejecutes `git add`, `git commit`, `git tag` ni `git push`.** Todos los commits y tags los realiza el usuario manualmente; los agentes solo pueden usar comandos de lectura (`git status`, `git diff`, `git log`).

## 7. Protocolo Obligatorio para Sondas `[TEMP-DIAG-*]`
1. **Flush y marcador de cierre:** Toda sonda `[TEMP-DIAG-*]` debe hacer `flush()` inmediato a disco y emitir una línea final `[TEMP-DIAG-<TAG>] DONE` al completar la captura (si genera archivo, escribir a `.tmp` y renombrar al cerrar, o emitir el marcador `DONE` tras cerrar el stream).
2. **Corte temprano obligatorio:** Toda corrida cuyo objetivo sea recolectar una sonda debe invocarse con `tools/run_test.py` usando `--stop-on-log "<MARCADOR>"`, `--stop-on-count "<PATRON>:<N>"` o `--stop-on-file "<RUTA>"` (nunca esperar un `--timeout` largo si el dato ya salió).
3. **Invalidación selectiva de caché:** Si una sonda instrumenta un shader específico en el lifter, eliminar únicamente su entrada en `cache/shaders_rdna2/` (o usar `--invalidate-shader <HASH>`), evitando purgas completas.
4. **Cierre limpio:** Retirar el 100% de las referencias `[TEMP-DIAG-*]` de `src/` antes de cerrar la ronda/fase (`0` coincidencias verificadas con `rg`).

## 8. Tooling Verificado en `H:\` (2026-12-05)
- **Fuente de verdad:** `tools/env_tools.json` (rutas, versiones y comandos exactos). Consultarlo antes de instalar o invocar cualquier herramienta externa.
- **Vulkan/SPIR-V:** `H:\Archivos de Programa\Vulkan SDK` (`1.4.363.1`); `spirv-val`/`spirv-dis`/`spirv-cross`/`glslangValidator`/`dxc`/`gfxrecon-*`/`VkLayer_khronos_validation` en `Bin`.
- **ISA RDNA2 (`gfx1030`):** usar **RGA 2.9.1** (`H:\Archivos de Programa\RGA\2.9.1\rga.exe -s vk-spv-offline -c gfx1030 --isa <base> --analysis <base>.csv --comp <shader.spv>`). RGA 2.15 solo compila gfx11/gfx12; su `amdgpu-dis.exe` y `amdgpu_isa_rdna2.xml` sí desensamblan RDNA2.
- **LLVM:** el build oficial `23.1.7` de Windows **no** registra `amdgcn`; la cadena AMDGPU usable es el clang AOMP de RGA 2.15 (`utils\lc\opencl\bin\clang.exe`, `llvm-objdump.exe`, target `amdgcn`/`gfx1030`).
- **RenderDoc 1.47:** capa Vulkan registrada a nivel usuario en `HKCU\Software\Khronos\Vulkan\ImplicitLayers` (sin admin; verificada con `VK_LOADER_DEBUG`). `renderdoccmd capture` no dispara captura por sí solo: usar F12/API dentro de la app.
- **Perfilado:** Tracy `0.15.0` en `H:\Archivos de Programa\Tracy\0.15.0`; cliente `Tracy.hpp` aún no integrado. Nsight Systems (`nsys`) no está instalado.
- **Visión/OCR:** `H:\Archivos de Programa\Python312\python.exe` + Tesseract `5.4.0` (`eng/osd/spa`) + Tesseract OCR/RapidOCR para verificar subtítulos y bandas en `logs/verify_frame_*.png`.
