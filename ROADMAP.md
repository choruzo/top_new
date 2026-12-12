# Ruta de desarrollo de mtop

Punto de partida: **v0.1** (`mtop.c`, ~1160 líneas, C11 puro, sin ncurses).
Ya funciona: cabecera tipo `top`, lista de procesos con deltas reales de CPU,
ordenación, selección, `kill` seguro con `starttime`, modo batch, `SIGWINCH`.

## Qué queremos construir

Un **htop más amigable y personalizable**:

- **Pantalla por paneles** que se pueden partir y colocar. Distribución por
  defecto:

  ```
  ┌──────────────────────────┬──────────────────────────┐
  │ CPU por núcleo           │ RAM por proceso (top N)  │
  │ barras + métrica viva    │ u otro panel a elegir    │
  ├──────────────────────────┴──────────────────────────┤
  │ Lista de procesos                                    │
  │                                                      │
  └──────────────────────────────────────────────────────┘
  ```

- **Columnas configurables** (vamos a tener bastantes).
- **Seguimiento de PIDs** y **vigilante con reglas**: "si este proceso pasa de
  X durante Y segundos, avisar o matarlo". Pensado para pruebas, para que un
  proceso desbocado no cuelgue la máquina.

## Requisitos que mandan sobre todo lo demás

1. **Corre en una tostadora.** Objetivos medibles:
   - < 1 % de CPU en una Raspberry Pi Zero o equivalente con refresco de 2 s.
   - RSS < 2 MB.
   - < 5 ms por frame con 500 procesos en un PC normal y < 30 ms con 5000.
   - Sin hilos, sin reservas de memoria en cada frame (búferes reutilizados).
2. **Instalable en casi cualquier Linux.**
   - C11 + libc, nada más. Compila con glibc **y con musl**.
   - **Binario estático** con musl como forma principal de distribución: un
     solo fichero que funciona en Debian, Fedora, Arch, Alpine o en un sistema
     con BusyBox.
   - Arquitecturas: x86_64, aarch64, armv7, i386 y riscv64.
   - **Kernels antiguos**: cada fichero de `/proc` que no exista se trata como
     "dato no disponible" y nunca como error. Por ejemplo, `smaps_rollup`
     necesita 4.14, PSI 4.20 y `MemAvailable` 3.14.
   - Terminales pobres: funciona con 8/16 colores, sin color (`NO_COLOR`), sin
     UTF‑8 (**alternativa en ASCII**) y a 80×24.
   - Terminales modernas: **aprovecha lo que haya**. Color real (24 bits),
     ratón, **toda la superficie de la terminal** y adaptación inmediata
     cuando se redimensiona la ventana (detalle en la fase 1).
3. **Seguro**: el vigilante nunca toca el PID 1, el propio mtop, los hilos
   del kernel ni procesos de otro usuario salvo que se diga explícitamente.

## Principios de diseño

1. **Recolección separada del dibujo.** Leer `/proc` produce una foto
   (`snapshot_t`). Los paneles, el modo batch, el JSON y el vigilante solo
   consumen fotos.
2. **Solo se lee lo que algún panel o regla necesita.** Si nadie muestra I/O,
   no se abre `/proc/<pid>/io`. Es la clave para que vaya fino en una
   tostadora.
3. **Todo lo que dibuja es un panel** con la misma interfaz:
   `needs()`, `draw(rect)` y `key()`.
4. **Cada fase termina en una versión usable** y etiquetada.
5. **Nada sin forma de probarlo**: un `/proc` de prueba (fixtures) o una prueba
   manual descrita.

---

## Fase 0 — Cimientos y portabilidad (v0.2)

| Tarea | Hecho cuando |
|---|---|
| `git init`, `.gitignore`, commit inicial con v0.1 | repo creado |
| Partir en módulos: `util`, `sysinfo`, `proc`, `term`, `ui`, `main` | compila igual y se comporta igual |
| Raíz de `/proc` configurable (`MTOP_PROC_ROOT` / `--proc-root`) | `./mtop -b -n1` sobre un fixture da salida estable |
| `tests/fixtures/` + `make test` (salida batch comparada con la esperada) | `make test` pasa |
| Fixture de "kernel viejo" sin `MemAvailable`, PSI ni `smaps_rollup` | no se cae y muestra `-` |
| Quitar el O(n²) de `find_prev` (ordenar + `bsearch`, o hash por pid) | medido con 5000 procesos sintéticos |
| `make debug` con ASan/UBSan | fixtures sin avisos |
| `make static` con `musl-gcc` | binario estático funcionando en un contenedor Alpine y en uno Debian |
| `--bench N` (ms por frame y RSS) | cifras de referencia anotadas aquí |
| Compilación cruzada para aarch64/armv7 (aunque sea a mano al principio) | el binario arranca en qemu-user o en una Pi |

### Estado de la fase 0 (v0.2)

Completado en esta rama:

- raíz de `/proc` configurable con `MTOP_PROC_ROOT` y `--proc-root`; todas las
  lecturas pasan por `proc_path()`;
- el número de CPUs se cuenta siempre en `<raíz>/stat` (líneas `cpuN`), con
  `sysconf()` solo como respaldo;
- fixtures `basic`, `oldkernel` (sin `MemAvailable`) y `vanishing` (procesos que
  mueren a mitad de lectura), con `tests/run.sh` y `make test`;
- `find_prev()` pasa de un recorrido lineal por proceso a una búsqueda binaria
  sobre las muestras anteriores ordenadas por `(pid, starttime)`; no se reserva
  memoria nueva por frame;
- `scripts/mkfakeproc.sh N DIR` genera un `/proc` sintético determinista;
- `make debug` (ASan/UBSan) y `make static` (musl, Docker) con verificación en
  Alpine y Debian;
- `proc_signal_checked()` relee `starttime` antes de enviar una señal.

### Mediciones de `--bench`

Máquina de referencia: 16 CPUs, 496 procesos reales, 2026-12-08. La carga del
sistema no estaba controlada, así que se repitió cada medida y se da la mediana
de 3 ejecuciones de 30–40 refrescos.

| Escenario | Antes (media / máx) | Después (media / máx) | RSS máx |
|---|---|---|---|
| `/proc` real (496 procesos) | 18.5 ms / 20.8 ms | 18.2 ms / 20.0 ms | ≈ 2.0 MB |
| 5000 procesos sintéticos con `stat` cambiando entre frames | 86.3 ms / 91.1 ms | 82.9 ms / 89.0 ms | ≈ 2.9 MB |

El cambio de `find_prev()` se nota poco con 500 procesos y apenas un 4 % con
5000 en esta máquina: el coste dominante son las tres aperturas por proceso
(`stat`, `statm`, `status`), no la comparación. Aun así elimina el crecimiento
cuadrático y reduce los picos; las cifras sirven de línea base para optimizar
la E/S en fases posteriores. Un `/proc` sintético estático (sin cambios en
`stat`) no ejerce `find_prev()` después del primer frame, por eso la medida de
5000 usa un pequeño actualizador de `stat`.

#### Optimización de la lectura de `/proc` (cierre de la fase 0)

Cambios: el uid sale de `fstatat()` sobre el directorio del proceso en lugar
de leer `status` (solo en procfs real; en fixtures se sigue leyendo `Uid:`);
`statm` solo se lee si se pide SHR (`PROC_NEED_SHR`); todos los ficheros se
abren con `openat()` relativo a un descriptor de la raíz que se mantiene
abierto, y los PIDs se recorren con `getdents64()` y un búfer grande.

| Escenario (`/proc` real, ~530 procesos) | ms/frame media / máx | Syscalls/frame |
|---|---|---|
| Antes (3 ficheros por proceso) | 18.4 / 19.9 | ≈ 4800 |
| Después, vista por defecto (con SHR) | 7.9 / 9.4 | ≈ 3200 |
| Después, sin SHR | 4.9 / 5.6 | ≈ 1700 |

RSS máximo: ≈ 2.1 MB. Con 5000 procesos sintéticos pasa de 71 ms a 60 ms (con
SHR) y 41 ms (sin SHR), pero esa cifra es pesimista: las fixtures están en un
sistema de ficheros normal y siguen leyendo `status` para el uid.

Pendiente para la fase 1: con columnas configurables, la vista por defecto
puede no pedir SHR (htop tampoco lo muestra por defecto) y quedar en ~5 ms
(hecho en la fase 1, ver abajo). El objetivo de < 30 ms con 5000 procesos
reales sigue sin verificar.

### Compilación estática y cruzada

- `make static` compila con `alpine:3.20` (`gcc` + musl, `-static -Os`, `strip`)
  y produce `build/static/mtop-linux-x86_64` (≈ 102 KB).
- Verificado ejecutando `-b -n 1` dentro de `alpine:3.20` y `debian:12-slim`.
- `scripts/build-static.sh aarch64` y `armv7` están preparados y usan
  `docker --platform` (`linux/arm64`, `linux/arm/v7`), pero **no verificados**:
  esta máquina no tiene emulación qemu/binfmt y el contenedor extranjero falla
  con `exec format error`.

## Fase 1 — Motor de paneles, columnas y estilo (v0.3)

Es la base de la idea de "htop personalizable", así que va primero.

- **Distribución en árbol de divisiones**: cada nodo es una división
  horizontal o vertical con proporciones (`50%`, `30%`, filas fijas) o una
  hoja con un panel. Se recalcula con `SIGWINCH`.
- **Paneles iniciales**:
  - `cpu`: barra por núcleo con % en vivo. Se compacta en 2–4 columnas si hay
    muchos núcleos.
  - `mem`: barras de RAM y swap.
  - `topmem`: los N procesos que más RAM usan, en barras.
  - `procs`: la lista actual de procesos.
  - `header`: carga, uptime y tareas (lo de ahora).
- **Foco entre paneles** con `Tab`. El panel con foco recibe las teclas.
- **Tabla de columnas**: cada columna es un descriptor
  `{id, título, ancho, alineación, formateador, comparador, datos_necesarios}`.
  Ordenar por cualquier columna sale gratis.
- **Configuración mínima** en `~/.config/mtop/mtoprc` (formato `clave=valor`
  hecho a mano): distribución, columnas, orden e intervalo. Ejemplo:

  ```
  layout = vsplit(40%, hsplit(50%, cpu, topmem), procs)
  columns = pid user cpu mem res state time command
  sort = cpu
  ```

- **Capa de dibujo con alternativa en ASCII**: un único juego de glifos
  (`├─`, `│`, `▁▂▃█`) con su equivalente en ASCII (`|-`, `|`, `.:-#`). Se elige
  según `LANG`/`LC_ALL` o con `--ascii`.
- **Colores por niveles**, detectados al arrancar y forzables con
  `--colors=none|8|16|256|true`:

  | Nivel | Cuándo se usa | Secuencia |
  |---|---|---|
  | color real (24 bits) | `COLORTERM=truecolor` o `24bit` | `\e[38;2;R;G;Bm` |
  | 256 colores | `TERM` termina en `-256color` | `\e[38;5;Nm` |
  | 16 / 8 colores | consola de Linux, `xterm`, `vt100`… | `\e[3Xm` / `\e[9Xm` |
  | sin color | `NO_COLOR`, `TERM=dumb` o salida que no es terminal | negrita e inverso como mucho |

  Los paneles piden colores por **papel** (`cpu_alto`, `seleccion`,
  `borde`…) y el tema traduce cada papel al mejor color del nivel disponible.
  Así un tema en color real degrada solo a 256 o a 16, sin que cada panel
  tenga que saberlo. En terminales modernas, los degradados de las barras
  (verde → amarillo → rojo) se interpolan en 24 bits.
- **Ocupar toda la terminal y adaptarse al redimensionar**. Cómo funciona:
  1. Al arrancar se entra en la pantalla alternativa (`\e[?1049h`, ya lo
     hace v0.1) y se lee el tamaño con `ioctl(TIOCGWINSZ)`.
  2. La distribución se expresa en **proporciones y mínimos**, no en
     filas/columnas fijas: `vsplit(40%, …)` significa "40 % del alto que
     haya". Cada panel declara su tamaño mínimo y su tamaño cómodo.
  3. Cuando la ventana cambia de tamaño, el kernel manda `SIGWINCH`. El
     manejador solo pone un indicador a 1 (es lo único seguro dentro de una
     señal). `poll()` se despierta con `EINTR`, el bucle principal vuelve a
     leer el tamaño, **recalcula todos los rectángulos** del árbol de
     divisiones, invalida la caché de líneas y redibuja la pantalla entera.
  4. Si llegan muchos `SIGWINCH` seguidos (arrastrar el borde de la ventana),
     se agrupan: se redibuja como mucho cada ~30 ms y siempre una última vez
     con el tamaño final.
  5. Al crecer, la lista de procesos gana filas, las barras de CPU se
     alargan y, si hay ancho de sobra, aparecen las columnas de menor
     prioridad. Al encoger se ocultan por prioridad y, si un panel no llega a
     su mínimo, se pliega (queda su título en una línea). Por debajo de un
     mínimo absoluto (por ejemplo 40×10) se muestra "terminal demasiado
     pequeña" en lugar de basura.
  6. La fila seleccionada y el desplazamiento se conservan al redimensionar.
  7. Al salir (también con `Ctrl-C`, `SIGTERM` o un fallo) se restaura la
     terminal: pantalla normal, cursor visible, modo de ratón desactivado y
     atributos reiniciados.
- **Redibujado sin parpadeo**: se compara cada línea con la del frame anterior
  y solo se reescribe lo que cambia. Esto también ahorra CPU y ancho de banda
  por SSH. Cada frame se envía con un único `write()`. Si la terminal lo
  soporta, se usa la actualización sincronizada (`\e[?2026h` … `\e[?2026l`)
  para que no se vean frames a medio pintar.

### Estado de la fase 1 (parte de datos)

Hecho en esta rama; la interfaz (paneles, columnas, colores y dibujo) va en
paralelo y no se toca aquí:

- [x] **CPU por núcleo**: `<raíz>/stat` se lee una sola vez por frame; de esa
  lectura salen la línea agregada y todas las `cpuN`. El estado previo se
  guarda por id, de modo que los huecos de CPUs desconectadas no confunden
  posiciones. En el primer frame se promedia desde el arranque, como el
  agregado, y se publica `snapshot_t.cores` / `ncores`.
- [x] **`snapshot_sort_by`**: `qsort` con el comparador y el sentido en una
  variable estática de módulo (el programa no usa hilos); desempate por pid
  siempre, para que el orden sea estable entre frames.
- [x] **`mtoprc` real**: ruta por defecto
  `$XDG_CONFIG_HOME/mtop/mtoprc` o `$HOME/.config/mtop/mtoprc`; formato
  `clave = valor`, comentarios `#`, líneas vacías, comillas opcionales y
  errores `fichero:línea: mensaje`. Claves `layout`, `columns`, `sort`,
  `delay`, `colors`, `ascii`, `mouse` y `theme`, con longitudes máximas y
  rangos comprobados. Los números se parsean con `strtod`/`strtol` y
  `endptr`, sin `sscanf`.
- [x] **Línea de comandos**: `--config`, `--colors`, `--ascii`, `--no-mouse`,
  `--layout`, `--columns` y `--sort`, además de `-d`. Precedencia
  defaults < fichero < línea de comandos.
- [x] **Pruebas**: `tests/unit/test_config.c` y `tests/unit/test_cores.c`
  integrados en `make test`, con las fixtures `tests/fixtures/cores/{a,b}`
  para el primer frame y el caso de hotplug (desaparecen `cpu1` y `cpu3`).
- [x] **Rendimiento**: los deltas por núcleo no empeoran `--bench`; medido con
  `--bench 20` y `time`, el tiempo de CPU de main y de esta rama queda dentro
  del ruido de la máquina.


### Estado de la fase 1: interfaz

Hecho en la rama de interfaz (los datos por núcleo y la configuración llegan
por la rama de datos):

- motor de distribución con la gramática
  `vsplit|hsplit(tamaño, nodo, nodo)`, tamaños `N%`, `N` y `auto`; mínimos y
  tamaño cómodo por panel, plegado al título y aviso por debajo de 40×10;
  errores de sintaxis con columna y salida con código 2;
- paneles `header`, `cpu`, `mem`, `topmem` y `procs` con interfaz común y
  foco con `Tab`/`Shift-Tab`;
- tabla de columnas con ocultación por prioridad y orden por cualquier
  columna (`<`, `>`, `I`; `P/M/T/N` como atajos). La vista por defecto no
  lleva `SHR`, así que no se lee `statm`;
- glifos UTF-8/ASCII, tema oscuro en 24 bits cuantizado a 256/16/8 o a
  negrita/inverso, degradado en las barras;
- redibujado por diferencias (hash de 64 bits por fila), un `write()` por
  frame y actualización sincronizada;
- salida batch generada con la tabla de columnas (sin `SHR` por defecto).

Coste del dibujo (`--bench-draw 200`, 200×60, ~465 procesos, distribución
por defecto, mediana de 3 ejecuciones, 2026-12-09):

| Medida | Valor |
|---|---|
| frame completo | 0.12 ms, ≈ 7.4 KB |
| frame por diferencias (refresco entre frames) | 0.12 ms, ≈ 4.5 KB |
| recolección sin SHR (`--bench`) | 4.3 ms |
| recolección con SHR | 6.9 ms |

Dibujar cuesta menos del 3 % de recolectar. Con la rejilla, la memoria
privada sucia sube de ≈ 380 KB (80×24) a ≈ 540 KB (200×60) y ≈ 1.1 MB
(400×120); el RSS a 80×24 queda como en v0.2 (≈ 3.4 MB, casi todo libc
compartida). Con `strace` se ve un único `write()` por frame. Tras el
primer frame no hay reservas: la rejilla solo se realoja al cambiar de
tamaño y el búfer de salida se reutiliza.

## Fase 2 — Uso diario (v0.4)

- **Esquema de teclas propio**, parecido a htop (ver la tabla del final).
- Filtro `/` sobre `comm`/`cmdline` y filtro por usuario `u`.
- Línea de comandos completa (`c`), leída solo para las filas visibles.
- Barra de teclas inferior y ayuda completa con `?`.
- Ordenar pulsando `<`/`>` o eligiendo la columna en un menú.
- **Ratón** (protocolo SGR, `\e[?1000h\e[?1006h`), con dos niveles:

  | Terminal moderna (xterm, kitty, foot, alacritty, gnome-terminal, tmux…) | Consola de Linux / terminal básica |
  |---|---|
  | clic en una fila para seleccionarla, doble clic para ver su detalle | **solo lo funcional**: todo se hace con el teclado |
  | rueda para desplazarse en el panel que está debajo del puntero | no se activa el ratón (sin gpm ni hacks) |
  | clic en una cabecera de columna para ordenar (otro clic invierte el orden) | |
  | clic en un panel para darle el foco | |
  | arrastrar el borde entre paneles para redimensionar (fase 7) | |

  Se desactiva con `--no-mouse` o `mouse = off` en `mtoprc`. Con el ratón
  activo, `Shift` + arrastrar sigue permitiendo seleccionar texto en la
  mayoría de terminales; esto se explica en la ayuda.

### Estado de la fase 2 (parte de datos)

Hecho en la rama de datos; las teclas, filtros, ayuda y ratón van en la rama
de interfaz en paralelo:

- [x] `ppid` (campo 4) y `flags` (campo 9) en `proc_t`, del mismo parseo de
  `stat`; `PF_KTHREAD` se publica como `PROC_F_KTHREAD`. La fixture `basic`
  incluye un `kthreadd` (pid 2) con `ppid` 0 y ese bit, sin cambiar la salida
  batch.
- [x] `cmdline.c` real: caché por `(pid, starttime)` con tabla hash abierta,
  1024 entradas y dos arenas estáticas de 1 MiB que se compactan en
  `cmdline_gc()` (una vez por frame). Texto acotado a 1 KiB, NUL → espacio,
  caracteres de control → `?`, separadores finales fuera y corte en un límite
  de carácter UTF-8 con `...`. Una sola `openat()` + `read()` por lectura;
  `NULL` si el fichero está vacío o no se puede leer. Sin `malloc` en régimen
  estable.
- [x] Configuración: `cmdline` (on/off, por defecto `off`), `hide_kthreads`
  (on/off, por defecto `off`) y `user` (nombre o uid, máx. 63 caracteres,
  vacío = todos).
- [x] Opciones `-u USER`, `--cmdline` y `--hide-kthreads`, con la misma
  precedencia defaults < mtoprc < línea de comandos.
- [x] `user_lookup()` en `util.c` resuelve `config_t.user` a `uid_t` una sola
  vez (`getpwnam_r` o número).
- [x] Pruebas unitarias `test_proc`, `test_cmdline` y `test_util` integradas en
  `make test`, sin avisos con ASan/UBSan (`make test BIN=./mtop-debug`).

#### Rendimiento

`--bench 30`, 16 CPUs, ~497 procesos reales, mediana de 3 ejecuciones
(2026-12-09):

| Escenario | Antes (media) | Después (media) |
|---|---|---|
| vista por defecto (con SHR) | 7.17 ms | 7.21 ms |
| sin SHR | 4.59 ms | 4.57 ms |
| RSS máximo | 2.0–2.1 MB | 2.0–2.1 MB |

La diferencia queda por debajo del 1 %, dentro del ruido de la máquina.
`ppid`/`flags` no añaden lecturas y `cmdline_gc()` sale enseguida mientras la
caché está vacía, así que no hay coste medible en `--bench`. Coste de
`cmdline_get()` para 50 procesos con línea de comandos (mediana de 3
ejecuciones):

| Caso | 50 procesos | Por proceso |
|---|---|---|
| primer frame (caché fría, `openat` + `read`) | 268 µs | 5.4 µs |
| siguientes (caché caliente) | 0.21 µs | ~0.004 µs |

### Estado de la fase 2: interfaz

Hecho en la rama de interfaz (la lectura de `cmdline`, `ppid`/flags y las
opciones `-u`, `--cmdline` y `--hide-kthreads` llegan por la de datos):

- [x] mapa de teclas en una tabla única (`src/keys.c`) de la que salen el
  despacho, la ayuda y la barra inferior; `z` pausa, `Ctrl-L` recolecta y
  repinta, `q`/`F10` salen, `?`/`F1` ayuda; teclas de fases futuras
  reservadas con un aviso;
- [x] decodificación de F1–F12 (xterm, VT220, consola de Linux), `Esc`
  aislado con 25 ms de espera, entrada con búfer;
- [x] filtro `/` incremental en la barra inferior, `Esc` lo quita;
- [x] menú de usuarios `u` y `config_t.user` al arrancar;
- [x] `c` alterna `comm` y línea de comandos (solo filas visibles), `K`
  oculta los hilos del kernel;
- [x] ayuda superpuesta en columnas o desplazable; barra inferior
  contextual recortada por prioridad;
- [x] menú de orden con `F6`;
- [x] ratón SGR 1006 con lista de terminales conocidas, desactivado en
  todos los caminos de salida;
- [x] batch con usuario, cmdline y hilos del kernel; la salida por defecto
  no cambia;
- [x] arreglado un bucle ocupado heredado: en pausa, `poll()` giraba con
  timeout 0 en cuanto pasaba la hora del siguiente refresco.

Decisión pendiente: la tabla propone `k` para el menú de señales y también
`j k` para moverse. De momento `k` sube; habrá que decidirlo en la fase 3.

Coste del dibujo con filtro y con línea de comandos (`--bench-draw 200`,
200×60, ~490 procesos, mediana de 3 ejecuciones, 2026-12-09; con el stub
de `cmdline` la línea de comandos es `comm`):

| Medida | Valor |
|---|---|
| frame completo / por diferencias | 0.13 ms / 0.13 ms |
| reconstruir la vista con filtro de texto | 0.007 ms |
| ídem buscando también en la línea de comandos | 0.008 ms |
| frame por diferencias con filtro / con cmdline | 0.13 ms / 0.13 ms |
| 5000 procesos sintéticos: reconstruir la vista con filtro | 0.036 ms |

Con un `cmdline_get()` de prueba sin caché que abre
`/proc/<pid>/cmdline` en cada llamada, el filtro con cmdline cuesta
1.3 ms por reconstrucción (≈ 490 lecturas) y el frame 0.44 ms (≈ 50 filas
visibles); con la caché de la rama de datos debería quedar cerca de las
cifras de arriba. La interfaz no reserva memoria en régimen estable: con un
contador de `malloc` las únicas reservas por frame son las del búfer
temporal que usa el `qsort()` de glibc al ordenar (ya estaban en v0.3).

## Fase 3 — Árbol, control y seguimiento de PIDs (v0.5)

### Estado de la fase 3 (parte de datos)

La parte de datos ya está separada de la interfaz y cubierta por pruebas:

- **Árbol** (`src/tree.c`): orden en profundidad sobre la vista ya filtrada y
  ordenada. Los hermanos conservan el orden de la vista; un proceso cuyo padre
  no está en la vista (o tiene `ppid` 0, o es su propio padre) es raíz, y el
  plegado se guarda por `(pid, starttime)` para que un PID reciclado empiece
  abierto. Las entradas de plegado de procesos que ya no existen se olvidan en
  cada construcción. Un `ppid` cíclico se rompe: cada proceso aparece como
  mucho una vez y los nodos que ningún árbol alcanza se emiten como raíces de
  respaldo. Los arrays solo crecen; en régimen estable no hay `malloc` por
  frame.
- **Vigilados** (`src/watch.c`): tabla fija de 16 entradas identificadas por
  `(pid, starttime)`, con 120 muestras circulares de CPU, RSS, hilos y
  descriptores. La muerte se detecta por `starttime` (un PID reciclado no
  resucita la entrada), se guarda la hora y se encola el aviso
  `watched process ... exited at HH:MM:SS`. La regla por nombre es una
  subcadena ASCII sin distinguir mayúsculas, añade coincidencias nuevas
  mientras queden huecos y respeta una lista de ignorados para no volver a
  añadir lo que se quitó a mano.
- **Señales** (`src/sigtab.c`): tabla completa en orden de menú (TERM, KILL,
  HUP, INT, QUIT, STOP, CONT, TSTP, USR1, USR2 y el resto de señales de
  Linux) y `sig_from_name()` acepta `TERM`, `SIGTERM`, `term` y números
  `1..64`.
- **Control y columnas**: `proc_renice_checked()` comprueba `starttime` antes
  de llamar a `setpriority()` y limita el valor a `-20..19`;
  `proc_count_fds()` cuenta `<proc-root>/<pid>/fd` con `getdents64()`;
  `proc_t.nthreads` sale del campo 20 de `stat` sin lecturas extra; la
  columna `threads` (`THR`) no está en la lista por defecto y se oculta
  pronto. La vista gana el filtro `only_watched` (`mtop -p`).

Mediciones en esta máquina (gcc `-O2`, 5000 procesos, 20 000 construcciones
seguidas sin reasignar): entre 0,072 ms (todos raíz) y 0,108 ms (cadena de
5000 niveles); el caso intermedio de 5000 procesos repartidos en un árbol
queda en torno a 0,108 ms. Muy por debajo de 1 ms.

Pruebas: `tests/unit/test_tree.c`, `test_watch.c` y `test_sigtab.c`, más los
casos batch `basic-watch` y `basic-threads`. Pasan con `make test` y con
`make test BIN=./mtop-debug` (ASan/UBSan).

- **Vista de árbol** (`t`) con el `ppid` que ya se lee. Se pliega y despliega
  con `←`/`→`.
- **Menú de señales** (`F9`, como htop; `k` sigue siendo «subir»), manteniendo
  la comprobación de `starttime`. `x` envía SIGTERM con confirmación.
- **Renice** (`[`/`]`).
- **Marcar varios** (`espacio`) y aplicar una acción a todos.
- **Seguimiento de PIDs**:
  - `f` fija el proceso seleccionado: la selección le sigue aunque cambie el
    orden.
  - `w` lo añade a una **lista de vigilados**. Panel `watch` con historial de
    CPU, RSS, hilos y descriptores en sparklines (búfer circular, por ejemplo
    120 muestras).
  - Línea de comandos: `mtop -p 1234,5678` o `mtop --watch-name firefox`.
  - Aviso cuando un vigilado muere, con su código de salida si es hijo, o al
    menos la hora.

### Estado de la fase 3: interfaz

Hecho en la rama de interfaz, contra los contratos de la fase 3 y probado
después del merge con las implementaciones reales de `tree.c`, `watch.c`,
`sigtab.c` y renice:

- [x] vista de árbol con `t` (estado inicial de `--tree`/`tree = on`): el
  panel de procesos recorre `tree_row()` en lugar de la vista y la columna
  `COMMAND` lleva el prefijo `├─ └─ │` (ASCII `` |- `- | ``) a partir de
  `depth`, `last` y `cont`; un nodo plegado se marca con `+`. `←` pliega o
  va al padre, `→` despliega o baja al primer hijo, `*` despliega todo. Con
  árboles muy profundos se omiten los niveles externos para dejar al menos
  media columna al nombre. El modo batch respeta `--tree`;
- [x] filas abstraídas (`procs_rows()`/`procs_row()`/`procs_row_of()`), de
  modo que selección por PID, desplazamiento, rueda y clics son el mismo
  código en lista plana y en árbol;
- [x] marcas con `espacio` en `src/marks.c` (tabla fija de 256 por
  `(pid, starttime)`), `U` las quita, se purgan tras cada recolección con
  búsqueda binaria mientras la foto sigue en orden de PID; columna de
  marcas `●`/`*` (y `◆`/`w` para vigilados) que solo aparece cuando hace
  falta; clic en ella marca;
- [x] `x`, `F9` y `[`/`]` se aplican a todos los marcados si hay alguno
  (la confirmación dice «N marked processes»); el menú de señales sale de
  `sig_table()` y reutiliza la maquinaria de menús (teclado, ratón y salto
  por palabra: `K` lleva a `KILL`); errores `EPERM`/`EACCES`, `ESRCH` y
  `ENOSYS` como texto en la línea de estado;
- [x] `f` sigue un proceso por `(pid, starttime)`: recupera la selección
  tras cada reordenación o refresco, se suelta con `f`, al mover la
  selección o cuando muere (con aviso); el título muestra `follow PID`;
- [x] `w` y el panel `watch` (sparklines de CPU, RSS, hilos y
  descriptores que se adaptan al rectángulo, bloque gris para los que
  terminaron, `Supr` los olvida, clic o `↑`/`↓` seleccionan el proceso en
  la lista); los avisos de `watch_take_event()` van a la línea de estado;
- [x] distribución por defecto: el hueco de `topmem` es un panel que cambia
  de tipo a `watch` mientras la lista de vigilados no está vacía
  (`layout_auto_watch()`). Se eligió frente a dos distribuciones
  integradas porque conserva el estado de los paneles (selección, foco) y
  no reconstruye nada en tiempo de ejecución; una distribución propia no se
  toca;
- [x] ayuda, barra inferior y tabla de teclas del README salen de la misma
  tabla (`src/keys.c`); las entradas reservadas de espacio, `t`, `[`/`]`,
  `f` y `w` desaparecen;
- [x] nueva fixture `tree` (la de `basic` con `ppid` jerárquicos, ya que en
  `basic` cada proceso es su propio padre y el árbol sale plano) con los
  casos `tree` y `tree-tree`; `basic-tree` se mantiene como caso de árbol
  sin jerarquía; `--bench-draw` añade una pasada en árbol.

Coste del dibujo (`--bench-draw 200`, 200×60, ~460 procesos reales,
mediana de 3 ejecuciones, 2026-12-09):

| Medida | Antes | Después |
|---|---|---|
| frame completo | 0.130 ms | 0.127 ms |
| frame por diferencias | 0.135 ms | 0.130 ms |
| árbol: reconstruir vista + árbol | — | 0.010 ms |
| árbol: frame por diferencias | — | 0.142 ms |
| 5000 procesos sintéticos: vista + árbol | — | 0.081 ms |

Sin reservas nuevas por frame: marcas, seguimiento y prefijos usan búferes
fijos o de pila, y el árbol reutiliza su array.

## Fase 4 — Vigilante con reglas (v0.6)

Lo de "si un PID acapara X, matarlo", hecho con cuidado.

**Forma de una regla**:

```
rule = <selector> <métrica> > <umbral> for <duración> -> <acción>
```

Ejemplos:

```
rule = name:stress-ng  rss   > 2G   for 5s  -> term
rule = pid:4321        cpu   > 350% for 30s -> stop
rule = user:ai         rss   > 70%  for 3s  -> term, kill after 5s
rule = system          memavail < 300M for 2s -> kill largest rss of user:ai
```

- **Selectores**: `pid:`, `name:` (subcadena de comm, con anclas `^`/`$`),
  `user:`, `children-of:PID` y `system` (para métricas globales). `cgroup:`
  queda aplazado.
- **Métricas**: `cpu`, `rss`, `mem`, `threads`, `fds`, `io`, y a nivel de
  sistema `memavail`, `swap` y `psi`.
- **Acciones**: `notify` (barra de estado + registro), `stop` (SIGSTOP, se
  puede reanudar), `term`, `kill`, `term, kill after Ns` y `exec "comando"`.
- **Dónde se definen**: en `mtoprc`, con `--rule` en la línea de comandos o
  desde la UI (`R` sobre el proceso seleccionado abre un pequeño formulario).
- **Uso pensado: pruebas puntuales, no un servicio permanente.** Tres formas,
  de la más habitual a la menos:
  1. **Con la app abierta** (la principal): las reglas se ejecutan dentro de
     mtop mientras lo tienes delante. Un panel `guard` muestra cada regla, su
     estado (vigilando / condición activa desde hace Ns / disparada) y el
     registro de acciones.
  2. **Lanzar una prueba vigilada**: `mtop --rule '...' -- ./mi_prueba` arranca
     la prueba como hijo, abre la UI ya con la regla puesta y, al terminar la
     prueba, muestra el resumen (pico de RSS y CPU, si se disparó algo). Con
     `--guard` hace lo mismo sin UI, solo con registro.
  3. **Dejar en segundo plano, de forma temporal**: desde la UI, `D` sobre el
     panel `guard` "desprende" las reglas a un proceso vigilante ligero
     (`fork` + `setsid`, sin UI y sin terminal) y puedes cerrar mtop.
     **No es permanente**. Termina solo cuando:
     - todos los procesos vigilados han muerto, o
     - se cumple su tiempo máximo (`ttl`, por defecto 1 h, obligatorio), o
     - lo paras tú.
     No se instala como servicio ni sobrevive a un reinicio. Deja un fichero
     de estado en `$XDG_RUNTIME_DIR/mtop/` (o en `/tmp/mtop-$UID/` si no
     existe) para que el siguiente mtop que abras lo muestre en el panel
     `guard` y puedas **reengancharte** (ver su registro, pararlo o traer las
     reglas de vuelta a la UI). `mtop --guard-list` y `mtop --guard-stop`
     hacen lo mismo desde la línea de comandos.
- **Velocidad**: el vigilante muestrea **solo los procesos afectados** y a su
  propio ritmo (por defecto 250 ms), independiente del refresco de pantalla.
  Una fuga de memoria puede llenar la RAM en menos de 2 s.
- **Salvaguardas**:
  - lista negra fija: PID 1, el propio mtop y sus padres, hilos del kernel;
  - `--dry-run` que solo registra lo que habría hecho;
  - volver a comprobar `starttime` justo antes de cada señal;
  - histéresis: la condición tiene que mantenerse toda la duración y no
    dispararse en cada pico.
- **Opcional**: usar los disparadores de PSI (`poll()` sobre
  `/proc/pressure/memory`) cuando el kernel los tenga, para reaccionar a la
  presión de memoria sin muestrear.

> Nota: para límites estrictos de memoria, la herramienta del kernel es el
> cgroup (`systemd-run --scope -p MemoryMax=2G ./prueba`). El vigilante es la
> opción portátil que funciona sin systemd ni root. En la documentación se
> explicarán ambas.

### Estado de la fase 4 (parte de datos)

Implementados el parser y el motor de `guard.h`, sin cambiar su API pública.
Los módulos son `guard_rule.c` (gramática y errores con columna), `guard.c`
(muestras, histéresis, acciones y registro) y `guard_bg.c` (hijos, ejecución sin
interfaz, desprendido y estados remotos). Se admiten los cinco selectores,
las nueve métricas, unidades binarias y porcentajes, las cuatro comparaciones,
duraciones en segundos/milisegundos/minutos, notificaciones, señales,
escalado TERM→KILL y `exec` con las variables `MTOP_*`.

Cada proceso tiene muestras propias de CPU e I/O y una identidad
`(pid, starttime)`. Se conserva el historial de disparos aunque desaparezca
un proceso; las tablas crecen únicamente al aparecer nuevas identidades.
El muestreo estable no reserva memoria. Las reglas solapadas comparten
las lecturas de PID, descriptores e I/O dentro del tick. Nombre, usuario y candidatos de
`largest` comparten una exploración de `/proc` como máximo cada segundo;
entre exploraciones se actualizan los PID conocidos. Los selectores por PID
leen ese proceso, y `children-of` recorre los ficheros `task/*/children` de
la rama, incluidos los hijos creados por hilos distintos del principal.
Si esos ficheros no son accesibles, no se puede descubrir esa rama.
Los descriptores y `/proc/PID/io` solo se consultan para coincidencias que
necesiten esas métricas. Una métrica ausente no autoriza ninguna acción.
CPU e I/O necesitan dos muestras válidas; PSI usa `some avg10` de memoria.

Las señales vuelven a verificar identidad y protecciones inmediatamente
antes del envío con `proc_signal_checked()`. Se protegen PID 1, mtop, todos
sus antecesores y los hilos del kernel; si no se puede establecer la cadena
de antecesores, se desactivan las señales. Una raíz sintética de `/proc` solo
puede recibir señales mediante el hook de pruebas. El modo `dry-run` tampoco
ejecuta comandos; un TERM simulado nunca acaba en un KILL real al cambiar
ese modo. Desactivar una regla cancela el escalado pendiente.

El hijo lanzado tiene grupo de procesos propio, entrada de `/dev/null`,
salida en `PID.log` y comunicación de errores de `exec` por pipe `CLOEXEC`.
Su resumen incluye picos **muestreados** de RSS/CPU: una prueba más breve que
el intervalo puede tener picos que no se observen. El modo sin interfaz devuelve
el estado del hijo; sin hijo termina cuando desaparecen todas las identidades
que llegaron a coincidir, o por TTL. Sin coincidencias previas, y para reglas
puramente globales, espera al TTL. SIGINT/SIGTERM devuelven 130/143.
El TTL no mata automáticamente al comando lanzado: limita al vigilante.

El desprendido confirma la creación del estado antes de retirar las reglas
del padre. Directorio privado, ficheros 0600, `O_NOFOLLOW`, escritura por
renombrado y registro acotado a las últimas 200 líneas. El listado y la parada
validan propietario, PID, `starttime` y el ejecutable mtop
(misma imagen o nombres canónicos `mtop`/`mtop-debug`, incluso tras reemplazar
el binario); los estados obsoletos se borran.
El reenganche recupera el texto de las reglas y preserva `dry-run`, pero
reinicia la histéresis y el historial de disparos. **No se desprende mientras
haya un comando lanzado vivo**: el nuevo proceso no puede heredar su
`waitpid`. Es una restricción segura de esta implementación del contrato.
Los logs de salida de comandos se conservan para consultarlos.

Validación: `make test` y `make debug && make test BIN=./mtop-debug`, con
pruebas de parser (más de 70 casos), reloj falso y fixtures mutables,
protecciones, reciclado, I/O, escalado, ejecución, estado remoto y pruebas
reales que solo señalizan hijos creados por ellas. Build GCC con
`-Wall -Wextra -Werror` y enlace estático glibc comprobados. El enlazador glibc
avisa de las funciones NSS de usuarios que ya usa `util.c`; musl y clang no
están instalados en esta máquina, así que esos builds quedan sin verificar.
No se han añadido dependencias de bibliotecas.

Medición con `make bench-guard`, Linux x86_64, GCC 15.2, glibc 2.43,
gobernador `powersave` y unos 486 procesos visibles (máquina compartida).
2000 ticks vencidos por caso, después de calentar las tablas, intervalo
simulado de 250 ms. Las reglas por PID observan hijos distintos; las de
nombre no tienen coincidencias y el promedio incluye una exploración cada
cuatro ticks:

| Reglas | PID: coste por tick | Nombre: coste medio por tick |
|---|---:|---:|
| 0 | < 0,01 µs | < 0,01 µs |
| 1 | 8,83 µs | 1060,07 µs |
| 5 | 42,61 µs | 1067,99 µs |

Un vigilante sin interfaz, con un PID inactivo y 250 ms de intervalo, consumió
0,00237 s de CPU en 4,001 s: **0,0592 % de un núcleo**. Son medidas orientativas,
no cotas; el redescubrimiento depende del número de procesos del sistema.

Pendientes explícitos: selector `cgroup:` y disparadores PSI por `poll()`.
PSI ya se puede evaluar por muestreo. El límite duro de memoria sigue siendo
el cgroup (`systemd-run --scope -p MemoryMax=2G ./prueba`). La interfaz del
panel, el formulario `R` y la tecla `D` se desarrollan en la parte de UI.

### Estado de la fase 4: interfaz

Hecho en la rama de interfaz contra el contrato de `src/guard.h`, probado
con el *stub* (que guarda las reglas como texto y nunca las evalúa) y con un
motor falso local que devuelve estados, valores y registro, para ver todas
las insignias. Con el motor real todo se enciende sin tocar la UI.

- **Ticks en el bucle interactivo**: `ui_guard_due()` da el plazo del
  siguiente `guard_tick()` (0 si no hay reglas ni prueba lanzada) y entra en
  el `timeout` de `poll()` junto al refresco, el redimensionado y la
  caducidad de mensajes; el vigilante sigue a su ritmo con la pantalla en
  pausa (`z`) y sin bucle activo. `ui_guard_tick()` vacía
  `guard_take_event()` en la línea de estado (`guard: ...`, o `N events;
  last: ...`), sondea `guard_child_reaped()` mientras hay una prueba
  lanzada y deja su resumen en la línea de estado y en el panel; mtop sigue
  abierto cuando la prueba termina. Solo pide redibujar si hubo eventos o si
  cambia la firma del panel (`guard_panel_signature()`: el texto de cada
  insignia, columna y regla, el número de líneas del registro y la última).
  También se llama a `guard_tick()` sin reglas mientras corre una prueba, por
  si el motor muestrea ahí los picos del resumen.
- **Panel `guard`** (`src/panel_guard.c`, `PANEL_GUARD`, nombre `guard` en
  la distribución): fila de estado (`DRY RUN`/`acting`, intervalo, prueba
  lanzada), una fila por regla (`ARMED`, `PENDING 3.2s/5s`, `FIRED x2`,
  `OFF`, `IDLE`; procesos que casan; peor valor con unidad y PID; texto
  recortado) y el registro con lo más nuevo abajo. Columnas opcionales de
  ancho variable que se caen antes que el texto de la regla. Teclas con foco:
  `↑ ↓ Home End PgUp PgDn`, `espacio` (encender/apagar), `Supr` (quitar, con
  `[y/N]` que comprueba que la regla sigue siendo la misma), `g` (lista de
  vigilantes en segundo plano con *attach* y *stop*). Ratón: clic elige
  regla, rueda desplaza el registro. Colores nuevos `ROLE_GUARD_ARMED`,
  `ROLE_GUARD_PENDING` y `ROLE_GUARD_FIRED` (en monocromo, vídeo inverso).
  Las insignias son texto, así que no necesitan glifos ASCII aparte.
- **Distribución por defecto**: franja `guard` bajo `procs`
  (`vsplit(70%, procs, guard)`), que en la integrada no ocupa filas sin
  reglas y, con reglas o con una prueba lanzada, toma su altura cómoda (como
  mucho el 40 %). Elegida frente a cambiar el hueco de arriba a la derecha
  porque ese ya alterna `topmem`/`watch` y las reglas suelen usarse a la vez
  que los vigilados; la franja deja `procs` con todo el ancho. Si el foco
  estaba en la franja y se cierra, vuelve a la lista. Con una distribución
  propia sin `guard`, un aviso al primer tick lo recuerda.
- **`R`** sobre el proceso (sustituye la tecla reservada): formulario de una
  línea encima de la barra con `pid:<PID> rss > <2 × RSS> for 5s -> term`,
  el mismo editor que el filtro (ahora compartido: `edit_action()`,
  `edit_insert()`, `draw_field()`), validación en vivo con `guard_check()`
  y el error debajo, `Tab`/`Shift-Tab` con cinco plantillas. Con marcas, una
  regla por proceso marcado (se sustituye el `pid:` inicial). `a` abre el
  formulario vacío y `d` cambia el modo de prueba, desde cualquier panel.
- **`D`** pregunta el `ttl` (por defecto `guard_ttl`) en la misma caja, con
  validación (`90s`, `30m`, `2h`, `1d`; 1 s a 7 días) y llama a
  `guard_detach()`; el resultado o el error va a la línea de estado. **`g`**
  abre un menú con `guard_remote_list()` y, al elegir uno, *Attach* o *Stop*.
- **Pendientes de la fase 3**: `w` con marcas vigila todos los marcados (o
  los deja si ya lo estaban todos); seguir un proceso (`f`) despliega los
  antepasados plegados que lo ocultarían en el árbol.
- **Ayuda, barra y README** generados desde la tabla de teclas (`R rule` en
  la barra, contexto propio `KCTX_FORM`). La ayuda, si no cabe entera en
  varias columnas, ahora desplaza esas columnas juntas en vez de pasar a una
  sola.

Mediciones de `--bench-draw 300` a 200×60 (~460 procesos, mismas
condiciones, intercalando binarios):

| Medida | Antes | Después |
|---|---|---|
| frame completo | 0.127–0.128 ms | 0.133–0.135 ms |
| frame por diferencias | 0.128–0.131 ms | 0.134–0.136 ms |
| franja `guard` con 3 reglas, por diferencias | — | 0.133 ms |

La diferencia (~5 µs) aparece también con la distribución antigua en el
binario nuevo, así que no es la franja. Con 3 reglas y el *stub* mtop no
gasta CPU apreciable (0 ticks de CPU en 10 s con `-d 60`); con el motor falso
redibujando a 4 Hz por una regla `PENDING`, unos 2 ticks en 10 s.

Pendiente o a revisar con el motor real: el formato exacto de los mensajes
de error de `guard_check()` (se muestran tal cual), el aspecto de
`PENDING` con duraciones largas, y el comportamiento de
`guard_child_pid()` después de `guard_child_reaped()` (la UI guarda el PID
por su cuenta).

## Fase 5 — Detalle de un proceso (v0.7)

`Enter` abre un panel de detalle (o lo pone en una división):

| Dato | Fuente |
|---|---|
| cmdline, cwd, exe | `cmdline`, `readlink cwd/exe` |
| I/O y tasas | `/proc/<pid>/io` |
| PSS, swap, anon, file | `/proc/<pid>/smaps_rollup` (si no existe, `smaps`) |
| Descriptores abiertos | contar `/proc/<pid>/fd/` |
| Hilos con su %CPU | `/proc/<pid>/task/*/stat` |
| cgroup o contenedor | `/proc/<pid>/cgroup` |
| Entorno | `/proc/<pid>/environ` (solo si es tuyo) |

Además: vista de hilos global (`H`) y nuevas columnas (`IO_R/s`, `IO_W/s`,
`FDS`, `THR`, `PSS`, `SWAP`, `CGROUP`).

### Estado de la fase 5 (parte de datos)

Implementado el recolector selectivo de E/S, descriptores, PSS/swap, cgroup y
hilos; el detalle completo en `procinfo.c`; la caché fija de cgroups y las
columnas opcionales `tgid`, `io_r`, `io_w`, `fds`, `pss`, `swap` y `cgroup`.
La configuración por defecto conserva su coste. Las muestras anteriores se
identifican por `(pid, starttime)`: un PID reutilizado no hereda tasas. El
detalle conserva sus últimos datos y marca `alive = 0` al desaparecer o ser
reemplazado. Sus búferes de entorno e hilos solo crecen cuando hace falta.

La memoria usa `Pss_Anon`, `Pss_File` y `Pss_Shmem` si el rollup los ofrece;
en kernels sin ese desglose y en `smaps`, usa `Anonymous` para anon y
`max(Rss - Anonymous, 0)` para file. En ese caso file incluye memoria
compartida no anónima y shmem queda en cero: no se inventa una separación que
la fuente no proporciona. PSS y swap se suman en bytes. En `proc_t`,
`ULLONG_MAX` indica memoria o contadores de E/S desconocidos; las tasas
negativas y `nfds = -1` también se muestran como `-`.

En modo hilo hay una fila por TID, con `tgid` del proceso dueño, nombre y CPU
propios; memoria y FDS son del proceso compartido, E/S se lee por tarea.
`nrun`, `nsleep`, `nstop` y `nzomb` siguen contando procesos (estado del líder),
mientras `nprocs` es el número de filas/hilos; el contrato de la foto no tiene
un contador separado de procesos. Si no puede abrirse `task`, se conserva una
fila del proceso. La activación de `H`/`-H` depende de que la UI solicite
`PROC_NEED_THREADS`; la prueba de datos activa ese flag directamente.

Cgroup v2 conserva su ruta; el detalle v1 conserva las líneas originales y
la columna elige la ruta más larga, abreviada a sus dos últimos componentes.
La caché admite 1024 entradas y textos de 1024 bytes en dos arenas fijas;
conserva también resultados ausentes, expulsa por uso y recoge entradas
muertas una vez por frame. Detecta docker, containerd, podman, lxc y kubepods
con identificadores de hasta doce caracteres. El entorno solo se abre si
`Uid:` confirma que el uid real coincide con `getuid()`.

Medición del 2026-12-09: Linux x86_64, 16 CPUs, GCC 15.2 `-O2`, glibc 2.43,
469–477 procesos y unos 2120 hilos, sin controlar la carga del sistema.
Medianas de tres ejecuciones de 30 refrescos de `build/bench_data 30`:

| Datos solicitados (sin SHR salvo su pasada) | ms/frame, media | ms/frame, máximo |
|---|---:|---:|
| Base | 4,444 | 5,672 |
| SHR | 6,779 | 7,520 |
| I/O | 5,854 | 6,330 |
| FDS | 6,765 | 8,756 |
| SMAPS | 172,603 | 181,856 |
| CGROUP, caché caliente | 4,599 | 6,059 |
| THREADS | 25,604 | 27,178 |
| Todas las anteriores salvo SHR | 231,240 | 245,943 |

RSS máximo de las tres ejecuciones: 2,0–2,9 MiB. El coste de smaps procede de
recorrer las tablas de memoria del kernel y confirma que debe pedirse solo
cuando hace falta. `make bench-data` añade estas pasadas en un ejecutable
independiente de `--bench`: `main.c` pertenece a la parte de UI durante esta
fase y no se modifica aquí.

Validación: `make test`, `make debug` y `make test BIN=./mtop-debug` con
ASan/UBSan; regresión batch de todas las columnas nuevas; detalle con
archivos ausentes, doce variantes de cgroups, entorno de uid ajeno,
reutilización de PID, smaps por bloques y tasas por TID. `make static`
compila con musl y `-Werror`, y el binario arranca en Alpine 3.20 y Debian 12.

### Estado de la fase 5: interfaz

Hecho en la rama de interfaz contra el contrato de `src/procinfo.h` y los
campos nuevos de `proc_t`, probado con el *stub* (solo identidad y `stat`)
y con un `procinfo` falso local que lee `/proc` de verdad (línea de
comandos, rutas, `io`, `smaps_rollup`, descriptores, entorno e hilos), para
ver todas las secciones y los permisos denegados. Con la parte de datos
real todo se enciende sin tocar la interfaz.

- **Panel `detail`** (`src/panel_detail.c`, `PANEL_DETAIL`, nombre `detail`
  en la distribución). Un solo detalle abierto a la vez: `detail_show()`
  abre `(pid, starttime)` con `procinfo_open()`, `detail_refresh()` lo
  relee en `ui_snapshot_ready()` (mismo ritmo que la lista, con `mono()`) y
  ordena los hilos por %CPU solo entonces, no en cada dibujo. El contenido
  se dibuja con un «emisor» que cuenta filas virtuales y solo pinta las que
  caen en la ventana desplazada: sin búfer de líneas ni reservas por frame
  (el array de orden de hilos solo crece). Secciones *Summary*, *Command*,
  *Paths*, *Memory* (barras respecto a RAM, swap o RSS), *I/O*, *Files and
  cgroup*, *Threads* (los más ocupados que caben en una pantalla, el total y
  cuántos corren; en modo hilos se resalta el hilo desde el que se abrió) y
  *Environment* (plegado, `e`). Dos columnas de secciones desde 100
  columnas de ancho. Cada `have_*` distinto de `PI_YES` sale como `-` o
  `permission denied`; con `alive = 0`, franja `process exited`, título
  `(exited)` y los últimos datos. Recortes con `…` (`~` en ASCII,
  `glyph_ellipsis()` nuevo); las rutas y la línea de comandos se parten en
  varias filas (16 como mucho para el comando, 4 por ruta).
- **Dónde se muestra**: si la distribución tiene `detail`, ahí (el foco se
  queda en la lista). Si no, `layout.c` añade al analizar un panel extra, la
  *superposición*, fuera del árbol de divisiones: mientras está abierta
  toma el rectángulo de la lista (el *host*). Con la lista de 140 columnas o
  más se pone a la derecha en la mitad (separador en la misma columna que el
  `hsplit(50%)` de arriba, para que se unan en `┼`); más estrecha, la tapa
  entera. Elegido frente a partir en vertical porque a 80×24 la lista solo
  tiene ~12 filas y dos mitades de 6 no se leen, y a 160×45 el lado a lado
  deja ver ~30 filas de cada cosa. La superposición es un panel normal para
  el foco, el ratón y `Tab`; la lista tapada queda plegada pero conserva su
  estado. `fix_focus()` mira ahora también el ancho, así que al
  redimensionar de 160 a 80 columnas el foco pasa al detalle en vez de
  quedarse en la lista oculta.
- **Teclas**: `Enter` abre el detalle desde la lista o desde un bloque del
  panel `watch` (doble clic también); con el foco en el detalle hay un
  contexto propio `KCTX_DETAIL` (y su barra inferior): `Esc`, `q` y `Enter`
  lo cierran (decidido: ahí `q` no sale, como en un paginador; `F10` y
  `Ctrl-C` sí), flechas, `PgUp`/`PgDn`, `g`/`G`, `Home`/`End` y la rueda
  desplazan, `e` pliega el entorno (también desde la lista si el detalle
  está en un panel propio). `x`, `F9`, `[`, `]`, `w`, `f`, `R` y `espacio`
  actúan sobre el proceso del detalle **y solo sobre él**, aunque haya
  marcas: `ui_act_single()` hace que esas acciones ignoren las marcas, y la
  confirmación, el menú de señales y el formulario de reglas guardan si
  eran para las marcas en el momento de abrirse (antes se volvía a mirar
  `marks_count()` al aceptar).
- **`H`** (y `-H`/`threads = on` al arrancar): `ui_needs()` añade
  `PROC_NEED_THREADS` (también en batch), el título de la lista pasa a
  `Threads` (gancho nuevo `dyn_title` en `panel_ops_t`) y la columna de
  comando muestra el `comm` de cada hilo. El árbol se desactiva mientras se
  ven hilos (`t` lo explica en la línea de estado; `--tree -H` en batch sale
  plano): `tree.c` cuelga cada fila de su `ppid` y agrupar hilos bajo su
  `tgid` exige cambiarlo. Al salir del modo hilos, un hilo seleccionado pasa
  a ser su proceso. `Enter` sobre un hilo abre el detalle de su proceso.
- **Ayuda, barra y README** desde la tabla de teclas: desaparecen las
  entradas reservadas de `Enter` y `H`; nueva sección *Process detail*.
- **Pruebas**: casos `basic-H` (`-H`) y `tree-H-tree` (`-H --tree`, sale
  plano). Con el *stub* coinciden con `basic` y con la lista plana de
  `tree`; hay que regenerarlos (`UPDATE=1 tests/run.sh`) cuando la parte de
  datos lea `task/` y las fixtures tengan hilos. El enlace de `test_guard`
  no incluía `sigtab.c` (fallaba ya antes de esta rama): arreglado en el
  `Makefile`.

Mediciones de `--bench-draw 300` a 200×60 (~490 procesos, 3 ejecuciones
intercaladas con el binario anterior, 2026-12-09):

| Medida | Antes | Después |
|---|---|---|
| frame completo | 0.130–0.135 ms | 0.130–0.139 ms |
| frame por diferencias | 0.132–0.134 ms | 0.131–0.135 ms |
| detalle abierto (de mtop), por diferencias, *stub* | — | 0.152–0.159 ms |
| ídem con el `procinfo` falso (datos reales) | — | 0.171–0.174 ms |

La relectura de `procinfo_refresh()` va dentro de la recolección y no entra
en esa medida.

Pendiente o a revisar con la parte de datos:

- El contrato no tiene `have_*` para uid/gid, cambios de contexto, picos
  de memoria ni hilos: el *stub* deja `gid 0/0` (se muestra tal cual), y la
  interfaz trata `vol_ctxt = invol_ctxt = 0`, `vm_peak`/`vm_hwm = 0` y
  `threads = NULL` como «no se sabe» (`-`).
- `pcpu` del *stub* es 0, no -1 (calloc): la interfaz usa `procinfo.pcpu`
  y, si es negativo (primera lectura), el %CPU de la lista salvo en modo
  hilos. Conviene que la parte de datos lo deje en -1 hasta tener dos
  lecturas, como `read_rate`.
- Columnas `io_r`, `io_w`, `fds`, `pss`, `swap`, `cgroup` y `tgid`: aún no
  existen en `columns.c` (`--columns` las rechaza). La lista dibuja
  cualquier ancho fijo y el texto que devuelva el formateador; para que
  queden bien, los valores desconocidos deberían ser `-` alineado como los
  números y `cgroup` debería ser de ancho fijo (~16) con prioridad alta de
  ocultación, porque solo puede haber una columna flexible (`command`).
- Con `c` (línea de comandos) en modo hilos, `view_command()` muestra la del
  proceso en cada hilo, que tapa el nombre del hilo.

### Integración de la fase 5

- **PSS y SWAP espaciados**: `smaps_rollup` cuesta unos 0,35 ms por proceso
  (172 ms por frame con unos 470 procesos). Con esas columnas visibles se lee
  cada 5 s y entre medias se arrastra el último valor de cada proceso. Medido: veinte
  frames a 0,1 s con la columna `pss` tardan 2,22 s, frente a 2,08 s sin ella
  (leyendo `smaps` en cada frame serían unos 3,4 s más, por estimación).
- **Panel `topmem` en modo hilos**: cuenta cada proceso una vez (por su hilo
  principal); antes repetía el RSS del proceso en cada hilo.
- Pendiente: en modo hilos la cabecera `Tasks` cuenta filas (hilos) en el
  total y procesos en los estados; el árbol no agrupa hilos bajo su proceso.

## Fase 6 — Más paneles del sistema (v0.8)

Cada uno es un panel que se puede poner en cualquier hueco de la distribución:

- `disk`: tasas por dispositivo (`/proc/diskstats`).
- `net`: tasas por interfaz (`/proc/net/dev`).
- `psi`: presión de CPU, memoria e I/O.
- `temp`: `/sys/class/hwmon` (si existe).
- `cgroups`: CPU y memoria sumadas por contenedor o servicio.
- `graph`: historial de cualquier métrica en sparklines.

### Estado de la fase 6 (parte de datos)

Implementados los cinco orígenes del contrato `src/sysstats.h` y el historial
de doce métricas. Cada uno se lee solo si algún panel o gráfica lo pide
(`SYS_NEED_*` y `hist_needs()`); una distribución sin esos paneles no paga
nada.

- **Disco** (`src/sysstats.c`): una lectura de `<proc_root>/diskstats` por
  frame. Solo se conservan discos enteros: un nombre es disco si existe
  `<sys_root>/block/<nombre>`, respuesta que se cachea por dispositivo.
  Las particiones y `loop*`/`ram*` se descartan; los discos con cero E/S
  desde el arranque se conservan (zram y similares son discos válidos y sus
  tasas pueden empezar después). Las tasas son sectores×512 por segundo,
  peticiones completadas por segundo y `util = Δio_ticks / Δms × 100`,
  acotada a 0–100. Un contador que baja se trata como reinicio y da tasa 0
  ese frame; el primer frame de cada dispositivo da tasas −1 (nunca un 0
  falso). Al desaparecer un dispositivo se borra su muestra, así que un USB
  que vuelve empieza de nuevo con −1.
- **Red** (`net/dev`): tasas por interfaz y errores/descartes acumulados.
  `lo` se coloca siempre al final y el resto conserva el orden del fichero.
  `operstate` se lee como mucho cada 5 s y se cachea; `up` vale 1, `down` 0
  y cualquier otro texto (`unknown`) −1. Los reinicios de contadores se
  tratan como en disco.
- **PSI** (`pressure/{cpu,memory,io}`): se leen las líneas `some` y `full`;
  si el fichero no existe (kernel viejo, contenedor) `have = 0`.
- **Temperaturas** (`class/hwmon`): la lista de sensores se descubre una vez
  y se repite cada 30 s o cuando una lectura falla. En cada refresco solo se
  abren y leen los `temp*_input` (en milésimas de grado); el nombre del chip,
  la etiqueta y los límites `temp*_max`/`temp*_crit` (con `temp*_high` como
  respaldo) se guardan durante el descubrimiento. Los sensores que fallan se
  omiten ese frame y fuerzan otro descubrimiento. La salida se ordena por
  chip y luego etiqueta.
- **Cgroups**: se suman `%CPU`, RSS y número de procesos por el nombre de
  `cgroup_get()` sobre la foto, saltando hilos del kernel y mostrando
  `(none)` cuando el nombre viene vacío. Se usa una tabla hash abierta
  dimensionada al número de procesos y ordenación por CPU y luego RSS
  descendente, sin reservas por frame una vez alcanzado el tamaño estable.
  En la vista global de hilos el `%CPU` se suma por hilo, pero RSS y el
  recuento de procesos solo los aporta el líder del grupo (`tgid == pid`),
  para no multiplicar la memoria del proceso por cada hilo.
- **Historial** (`src/hist.c`): doce anillos de `HIST_LEN` muestras, creados
  solo al activarse la métrica y contados por referencias, para que dos
  paneles sobre la misma métrica compartan el anillo. `hist_needs()` devuelve
  los orígenes que necesitan las métricas activas; CPU, memoria, swap y load
  salen de la foto y no piden nada. Las tasas agregadas de red (sin `lo`) y
  de disco omiten la muestra cuando aún valen −1, y PSI/temperatura omiten
  la muestra si la fuente no está disponible; nunca se registra un 0 falso.

Medición del 2026-12-09: Linux x86_64, 16 CPUs, GCC 15.2 `-O2`, glibc 2.43,
478–483 procesos, 1 disco entero (`nvme0n1`), 24 interfaces y 8 sensores en
8 chips hwmon. 300 refrescos por pasada, tres ejecuciones; se da la mediana
de las medianas. El coste es el de `sysstats_refresh()` con la caché caliente,
sin contar la recolección de procesos:

| Fuente pedida | Coste por refresco |
|---|---:|
| `SYS_NEED_DISK` | 84 µs |
| `SYS_NEED_NET` | 145 µs |
| `SYS_NEED_PSI` | 26 µs |
| `SYS_NEED_TEMP` | 10,9 ms |
| `SYS_NEED_CGROUPS` | 26–78 µs |
| todas | 11,6 ms |

Las temperaturas dominan el coste: en esta máquina algunas lecturas de
`temp*_input` llegan a tardar decenas de milisegundos porque el driver
consulta el sensor por hardware. Sin `temp`, las otras cuatro fuentes suman
menos de 0,5 ms. El panel de temperaturas, por tanto, solo cuesta mientras
está visible. `hist_push()` no reserva memoria y su coste es el de recorrer
las listas de discos e interfaces para las métricas agregadas. Las cifras se
repiten con `make bench-sysstats` (300 refrescos por pasada con la caché de
cgroups caliente).

Pruebas: `tests/fixtures/sysdata/` tiene `diskstats`, `net/dev`,
`pressure/*`, un árbol `sys/` (discos, operstate y hwmon) y un `proc` mínimo
para cgroups. `tests/unit/test_sysstats.c` copia la fixture a un directorio
temporal y reescribe los ficheros entre refrescos para comprobar tasas,
reinicios, desaparición/reaparición de un disco, particiones fuera, `lo` al
final, caché de `operstate`, PSI ausente, orden y etiquetas de temperaturas,
sumas por cgroup y el anillo del historial (incluido el primer frame de red
sin muestra). Está enganchado a `make test`; `make debug` y
`make test BIN=./mtop-debug` pasan con ASan/UBSan.

### Estado de la fase 6: interfaz

Hecho en la rama de interfaz contra el contrato de `src/sysstats.h`, probado
con el *stub* (todas las fuentes vacías y sin historial: cada panel muestra
su estado vacío) y con un `sysstats` falso local, no incluido en la rama,
que inventa discos, interfaces, PSI, sensores, cgroups e historial para ver
los paneles con valores. Con la parte de datos real todo se enciende sin
tocar la interfaz.

- **Paneles nuevos** (`src/panel_stats.c`): `disk`, `net`, `psi`, `temp` y
  `cgroups`, cada uno con `needs()` que devuelve su `SYS_NEED_*` (`cgroups`
  también `PROC_NEED_CGROUP`) solo mientras tiene sitio: antes de la
  primera distribución siempre, plegado o tapado nunca. `pref_h` es título
  + cabecera + una fila por elemento. Sin datos todavía, `collecting…`; sin
  elementos, `no disks`, `no interfaces`, `no sensors`, `no cgroup data` o
  `PSI not available (kernel without CONFIG_PSI)` (en dos líneas si no cabe).
  Las tasas negativas (primera lectura) salen como `-`. Las columnas
  secundarias se caen por prioridad con el ancho: IOPS y barra en `disk`,
  estado del enlace y barras en `net`, chip y barra en `temp`, procesos en
  `cgroups`, avg60/avg300 en `psi`.
- **Listas**: `disk`, `net`, `temp` y `cgroups` se desplazan con las
  teclas de movimiento y la rueda; cuando no caben todas las filas, el
  título añade `3-8/12` (al principio se probó una flecha en el borde
  derecho, pero tapaba el último carácter de los valores). `cgroups` tiene
  selección guardada por nombre, así que sigue a su cgroup aunque cambie el
  orden, y clic para elegir fila. `net` escala sus barras al máximo de
  todas las interfaces salvo `lo`, con un decaimiento de 0,9 por
  instantánea (no por dibujo: se mira el cambio de `uptime`) y suelo de
  4 KB/s; `lo` sale en gris. `temp` colorea con `high`/`crit` del sensor
  (o 80/95 °C) y `psi` con umbrales propios (5 % y 25 %).
- **Panel `graph`** (`src/panel_graph.c`): una columna por muestra, lo nuevo
  a la derecha, rellena con octavos de bloque `▁…█` (8·h niveles; en ASCII
  `#` y ` .:-=+*#`). Eje con la escala arriba, la mitad (desde 5 filas) y 0;
  `cpu`, `mem` y `swap` de 0 a 100, el resto al máximo visible redondeado a
  1/2/5 (los bytes/s en la unidad que se imprime, para que salga `2.0M` y no
  `1.9M`; `temp` a decenas, mínimo 50). Las métricas en % llevan degradado
  vertical (o los tres colores de CPU sin degradado). Se eligieron los
  octavos frente al braille porque dan relleno de área, se leen en la
  consola y ya estaban en `glyph_spark()`.
- **Gramática**: `graph:METRICA` (dos puntos, sin paréntesis, para que no se
  confunda con una división; `graph` solo es `graph:cpu`). Una métrica
  desconocida, `graph:` vacío, `disk:x` o `graph(cpu)` son errores con
  columna y circunflejo; el de métrica lista `hist_name()` de
  `hist_metrics()`. Con el foco en la gráfica, `[`/`]` o `←`/`→` cambian de
  métrica. `graph_attach()` mantiene `hist_enable()`/`hist_disable()`
  equilibrados: la distribución activa las métricas solo cuando el análisis
  termina bien y las libera antes de volver a analizar, y cambiar de
  métrica libera la vieja.
- **Distribuciones predefinidas**: `--layout default|server|laptop` (también
  `layout =` en `mtoprc`), resueltas en `layout_parse()` con una tabla; el
  mensaje de panel desconocido en el nivel superior las menciona. La
  distribución por defecto no cambia.
- **Ayuda y README**: sección *System panels* en la tabla de teclas, sección
  *Layout* en la ayuda (paneles, `graph:M`, métricas generadas con
  `hist_name()`, predefinidas), `--help` y README con la gramática, las
  métricas, los paneles y tres distribuciones de ejemplo. Temas: papeles
  nuevos `ROLE_RX`, `ROLE_TX`, `ROLE_GRAPH`, `ROLE_LINK_UP` y
  `ROLE_LINK_DOWN`; `fmt_rate()` en `format.c` y `glyph_degree()`.
- **Pruebas**: caso `basic-sys-layout` (todos los paneles nuevos en batch;
  la salida es la de `basic`) y casos de error nuevos en `tests/run.sh`
  (`tests/cases/*.errargs`: código 2, nada en la salida y el mensaje de
  error comparado con `tests/expected/*.err`): `layout-bad-metric` y
  `layout-panel-arg`. Si la parte de datos cambia la lista de métricas, hay
  que regenerar `layout-bad-metric.err` (`UPDATE=1 tests/run.sh`).

Mediciones de `--bench-draw 300` a 200×60 (~475 procesos, 3 ejecuciones
intercaladas, 2026-12-09):

| Medida | Antes | Después |
|---|---|---|
| frame completo, distribución por defecto | 0.133–0.136 ms | 0.132–0.135 ms |
| frame por diferencias, distribución por defecto | 0.135–0.138 ms | 0.135–0.137 ms |
| frame completo, los seis paneles nuevos con datos falsos | — | 0.124–0.126 ms, ≈ 10.2 KB |
| frame por diferencias, ídem | — | 0.142–0.145 ms, ≈ 6.4 KB |

La distribución con todos los paneles es la tercera de ejemplo del README
(`graph:net.rx`, `psi`, `temp`, `net`, `disk`, `cgroups` y `procs`). Su frame
completo es más barato que el de la distribución por defecto porque la lista
de procesos ocupa menos filas. Con el *stub* el frame por diferencias baja a
≈ 1.9 KB (los paneles vacíos no cambian).

Pendiente o a revisar con la parte de datos:

- `Enter` en `cgroups` no filtra la lista: `view.c` solo filtra por texto y
  usuario, así que de momento lo dice en la línea de estado. Hace falta un
  `view_set_cgroup()` (comparando con `cgroup_get()`) para hacerlo bien.
- El contrato no dice si `hist_count()` vuelve a 0 al desactivar una
  métrica ni si una métrica recién activada tiene historial: la gráfica
  dibuja lo que haya y `collecting…` mientras no hay muestras.
- `net_stat_t.up = -1` (desconocido) sale como `?`. `lo` se dibuja en gris
  donde venga; el contrato lo pone al final y la interfaz no reordena.
- Con `cgroups` en pantalla, cada recolección pide `PROC_NEED_CGROUP` para
  todos los procesos: el coste es de la parte de datos (caché de
  `cgroup_get()`), no del dibujo.

## Fase 7 — Personalización desde la UI y salida para scripts (v0.9)

- Editor de distribución y columnas dentro de la propia UI (`F2` o `S`):
  añadir, quitar y redimensionar paneles; `W` guarda en `mtoprc`.
- Redimensionar paneles arrastrando sus bordes con el ratón (terminales
  modernas) o con `Alt+flechas` sobre el panel con foco (cualquier terminal).
- Temas de color en el fichero de configuración, definidos en color real y
  degradados automáticamente a 256/16/8 colores. Incluir al menos un tema
  oscuro, uno claro y uno de alto contraste.
- `--json` y `--csv` a partir de la misma foto, y registro del vigilante en
  JSON por líneas.

### Estado de la fase 7 (parte de datos)

Implementada la parte de datos de los contratos de la fase 7; el editor de
distribución y columnas, el redimensionado con ratón y los temas se
desarrollan en la rama de interfaz. No cambia ninguna firma pública.

- **`config_path()` y `config_write_keys()`** (`src/config.c`): el guardado
  conserva byte a byte lo que no toca (comentarios, líneas vacías, claves
  desconocidas, reglas y `color.*`, incluidos los finales CRLF). Sustituye la
  primera aparición de cada clave, elimina sus duplicados y añade al final las
  que faltan, con salto de línea previo si el fichero no terminaba en uno. Un
  valor `NULL` borra la clave. La escritura es atómica: `mkstemp()` en el
  mismo directorio (nunca sigue un enlace para el temporal), escritura,
  `fsync`, `rename` y `fsync` del directorio; conserva el modo del fichero
  original y usa 0600 para uno nuevo. Ante cualquier error se borra el
  temporal y el original queda intacto. Los directorios que falten se crean
  0700. Si `mtoprc` es un enlace simbólico, se reescribe su destino y el
  enlace se mantiene. Los valores con espacios en los extremos, `#`, comillas
  o barras invertidas se escriben entre comillas dobles, y `config_load()`
  deshace `\"` y `\\` dentro de ese tipo de comillas, de modo que la lectura
  devuelve exactamente el valor guardado. La prueba incluye ida y vuelta,
  CRLF, duplicados, fichero sin salto final, modos, enlace simbólico y un
  directorio de solo lectura (se salta si se ejecuta como *root*): el error es
  explícito y el contenido original no cambia.
- **`src/output.c`**: `--json` escribe un objeto por fotograma en una línea
  (JSON Lines con `-n N`) con hora, uptime, carga, CPU, memoria, tareas y un
  elemento por proceso de la **vista** (filtros de usuario, texto, hilos del
  kernel y `-p` incluidos). Los bytes son enteros; los porcentajes llevan un
  decimal; `NULL`, NaN e infinito salen como `null`. Las cadenas escapan
  comillas, barras invertidas y los caracteres de control como `\u00XX`; un
  UTF-8 inválido se sustituye por U+FFFD y el UTF-8 válido se conserva. La
  línea de comandos solo se lee con `cmdline` activo. Los campos opcionales
  `shr`, `io_r`, `io_w`, `fds`, `pss`, `swap` y `cgroup` aparecen únicamente
  cuando las columnas activas piden esos datos, que es lo que el colector
  tiene realmente. `MTOP_FAKE_TIME` fija el campo `time` para las pruebas y
  está documentada en el README. `--csv` emite las columnas activas en RFC
  4180 (cabecera con ids solo en el primer fotograma, CRLF, entrecomillado y
  duplicado de comillas) con valores crudos: bytes enteros, `%CPU` con un
  decimal, tiempo en segundos y campo vacío si el dato se desconoce. La
  conversión cruda vive en `column_raw_value()` (`src/columns.c`, declaración
  nueva en `columns.h`); no se cambió la estructura pública `column_t`.
- **Registro JSON del vigilante** (`guard_set_json_log()`): cada evento de
  registro produce además una línea JSON con `time`, `rule`, `event`,
  `action`, `pid`, `comm`, `value`, `unit` y `message`, y se vacía tras cada
  línea. Los tipos son `pending`, `fired`, `would_fire`, `rearmed`, `error`,
  `child_exit` e `info`. `pending` y `rearmed` no entran en el anillo de texto
  de la UI (no cambian su comportamiento); sí van al JSON. El `child_exit`
  sale cuando `guard_child_reaped()` recoge el comando lanzado. Si el
  vigilante se desprende con un registro JSON activo, el hijo escribe
  `<fichero de estado>.jsonl` (0600, sin seguir enlaces) en el directorio
  privado; ese `.jsonl` **se conserva** al salir y solo se borra el estado,
  para poder consultarlo después.
- **Pruebas**: `tests/unit/test_config.c` cubre el guardado (ida y vuelta,
  bytes preservados, CRLF, duplicados, borrado, comillas, modos, enlace
  simbólico, directorios y directorio de solo lectura).
  `tests/unit/test_output.c` construye fotos sintéticas con comillas, barras,
  controles y UTF-8 inválido, y valida cada documento con un analizador RFC
  8259 propio; además ejecuta las fixtures `basic` y `escapes` y comprueba el
  CSV. `tests/unit/test_guard.c` prueba el formato de línea JSON con el hook
  de señales falso, `would_fire`, `error`, `child_exit` y el `.jsonl` del
  desprendido. Los casos batch nuevos son `basic-json`, `basic-csv`,
  `escapes-json`, `escapes-csv`, `escapes-json-cmdline` y
  `escapes-csv-cmdline`; `tests/run.sh` fija `MTOP_FAKE_TIME` y no descarta la
  primera línea de las salidas máquina. `make test` y
  `make test BIN=./mtop-debug` (ASan/UBSan) pasan.

Notas y pendientes de esta parte:

- El JSON y el CSV comparten la vista y respetan los filtros, como pedía el
  contrato. Los campos opcionales dependen de las columnas activas: para
  verlos hay que pedirlos con `--columns` (o tenerlos en `mtoprc`).
- `tasks.total` cuenta filas de la foto, igual que el resto del programa; en
  modo hilos (`-H`) son hilos, no procesos.
- La rama de interfaz sigue siendo la dueña de `W` (guardar), de la lista de
  nombres de papel de los temas en la ayuda y de los paneles nuevos.

### Estado de la fase 7: interfaz

Hecho en la rama de interfaz contra los contratos de `src/config.h`
(`colors_over`, `config_path()`, `config_write_keys()`), probado con los
*stubs* de guardar (que responden «not implemented yet»): `W` calcula qué
guardar, llama a `config_path()` y a `config_write_keys()` y enseña el
error en la línea de estado. Con la parte de datos real guardará sin tocar
la interfaz.

- **Pantalla de configuración** (`S`, `F2`; `src/setup.c`): un panel a la
  izquierda (un tercio del ancho, entre 34 y 48 columnas) con las pestañas
  *Layout*, *Columns*, *Colors* y *General*, y a la derecha la
  distribución **real** calculada en el espacio que queda, de modo que cada
  cambio se ve al momento con los datos vivos. Se eligió frente a una
  miniatura de rectángulos porque es el mismo código de dibujo (lo que se ve
  es lo que habrá) y no cuesta nada aparte; el nodo elegido se resalta
  sobre ella (el título de un panel, la línea de una división). Si la
  distribución no cabe al lado (menos de 34 + 1 + 40 columnas), el panel
  ocupa toda la pantalla. Todo con teclado; con ratón, pestañas, filas y
  paneles de la derecha se pueden pulsar.
  - *Layout*: esquema sangrado del árbol; `h`/`v` parten un panel
    (lista de tipos generada con `panel_names()`, más `topmem:watch` y
    `guard:auto`; `graph` pregunta la métrica con `hist_name()`), `c`
    cambia el tipo, `Supr`/`x` quitan un panel o una división (el hermano
    ocupa su sitio), `s` intercambia los lados, `+`/`-` y `e` cambian el
    tamaño, `p` carga una predefinida.
  - *Columns*: todas las columnas (las visibles primero, en su orden) con
    `[✓]`; `espacio` muestra/oculta, `[`/`]` mueven, `s` ordena. Siempre
    queda al menos una.
  - *Colors*: los temas (se aplican al moverse) y una muestra de cada papel
    con su nombre estable.
  - *General*: intervalo, árbol, línea de comandos, hilos del kernel, una
    fila por hilo, ratón y ASCII, como interruptores.
- **Edición del árbol**: `layout_to_string()` escribe el árbol en la
  gramática (`ser()` en `layout.c`) y cada edición es esa escritura con un
  cambio aplicado al vuelo (partir, sustituir, quitar, intercambiar) seguida
  de un nuevo análisis. Así no hay dos caminos para crear paneles y el
  equilibrio `hist_enable()`/`hist_disable()` de las gráficas lo sigue
  llevando `layout_parse()`. La escritura registra qué panel viejo es cada
  panel nuevo, y `reload()` copia su estado (selección, desplazamiento,
  plegado; la métrica es la del panel nuevo) y deja `layout_remap()` para
  que `ui.c` mueva el foco y el anfitrión de la superposición del detalle.
  Si el texto editado no se puede analizar (más de 32 paneles, anidado
  excesivo), se vuelve a analizar el anterior y no cambia nada. Los
  tamaños (`+`/`-`, `Alt+flechas`, arrastre) se cambian en el nodo sin
  reanalizar. Prueba unitaria `test_layout`: ida y vuelta de todas las
  predefinidas y de los ejemplos del README, nombre de predefinida y
  ediciones.
- **Gramática**: `topmem:watch` y `guard:auto`. El hueco `topmem`/`watch`
  y la franja `guard` de la distribución por defecto eran propiedades de
  «la integrada» (comparando punteros); al poder editarla y guardarla se
  habrían perdido en cuanto se tocara algo. Ahora son argumentos de panel
  como `graph:cpu`, la distribución por defecto es
  `vsplit(auto, header, vsplit(auto, hsplit(50%, cpu, topmem:watch),
  vsplit(70%, procs, guard:auto)))` y cualquier distribución propia puede
  usarlos. El mensaje de argumento no válido cambió
  (`layout-panel-arg.err` regenerado) y hay un caso nuevo,
  `layout-bad-slot`.
- **Redimensionar**: `Alt+←↑↓→` (`ESC [ 1 ; 3 A`, también `;9`, y
  `ESC ESC [ A` / `ESC ESC O A`, en `term.c`) sobre el panel con foco, o
  sobre el elegido en la pestaña Layout: `↓`/`→` lo agrandan y `↑`/`←` lo
  encogen moviendo una celda la división antecesora más cercana en esa
  dirección. Se eligió «flecha hacia abajo/derecha = más grande» en vez de
  «mover el borde en la dirección de la flecha» (como tmux) porque cada
  panel puede crecer y encoger con las cuatro teclas sin pensar en qué
  borde tiene. Los tamaños fijos siguen fijos; `auto` y los porcentajes
  pasan a porcentaje (sigue escalando con la ventana). Se respetan los
  mínimos. **Ratón**: pulsar en la columna separadora de un `hsplit` o en
  la fila de título del hijo de abajo de un `vsplit` empieza el arrastre;
  solo entonces se pide el modo 1002 (movimiento con botón pulsado), que se
  apaga al soltar y en todas las secuencias de salida, así que sin arrastre
  no llega ningún evento de movimiento. Con 1002 cada evento llega solo al
  cambiar de celda; sin él, el borde salta al soltar. Las franjas
  `guard:auto` no se redimensionan.
- **Temas** (`theme.c`): `dark` (el de siempre), `light` y
  `high-contrast`, en 24 bits y cuantizados como antes; el degradado de las
  barras sale de `cpu_low`/`cpu_mid`/`cpu_high` del tema. Con `light`, a 16
  y 8 colores el texto gris oscuro va a negro en vez de a blanco (la regla
  de evitar el negro era para fondo oscuro). `color.<papel>` aplica encima
  de cualquier tema con `FG [on BG] [bold] [dim] [reverse]` (FG y BG
  `#rrggbb` o `default`) o `default`; un papel desconocido, un valor mal
  escrito o un tema desconocido salen con código 2 al arrancar, listando
  lo válido (casos `color-bad-role`, `color-bad-spec`, `theme-unknown`,
  y `basic-theme` para uno válido; el ejecutor de pruebas hace ahora
  `cd` a la raíz para que los casos puedan nombrar ficheros relativos).
  Nombres de papel estables en minúsculas, documentados en el README.
- **Guardar** (`W`, en la pantalla principal y en la de configuración):
  `ui.c` guarda al configurar el valor de cada clave guardable tal como
  queda aplicado (`layout` por nombre si es una predefinida, `columns`,
  `sort` con `-`/`+` solo si difiere del orden natural, `theme`, `delay`,
  `tree`, `cmdline`, `hide_kthreads`, `threads`, `mouse`, `ascii`) y `W`
  escribe solo las que difieren de eso o del último guardado correcto.
  Decidido así para que las opciones de la línea de comandos que no se
  tocaron no acaben en el fichero, y para no reescribir lo que el usuario
  no cambió. `main.c` pasa la ruta de `--config` con
  `ui_set_config_file()`, para guardar donde se leyó.
- **Ayuda, barra y README** desde la tabla de teclas: contextos nuevos
  `KCTX_SETUP` (común) y uno por pestaña más el de las listas; la barra
  enseña los de la pestaña a la izquierda y los comunes (`Esc close`,
  `W save`, `Tab tab`) a la derecha. Desaparecen las entradas reservadas
  de `S`/`F2` y `W`; `Alt+flechas` está en *General*. La ayuda dice cómo
  arrastrar bordes, las palabras `topmem:watch`/`guard:auto` y los temas.

Probado en tmux a 80×24 y 160×45 (partir, cambiar, quitar, intercambiar,
tamaños, predefinidas, columnas, temas, opciones, `Alt+flechas`, arrastre
con secuencias SGR inyectadas con `send-keys -l`, cambio de tamaño de la
ventana con la pantalla abierta), con `TERM=linux --ascii` (solo teclado)
y con `mtop-debug` (ASan/UBSan) recorriendo todas las pestañas: sin
avisos, y la terminal queda restaurada al salir. Sin bucle activo: con la
pantalla abierta y `-d 2`, 5 *ticks* de CPU en 10 s, como la pantalla
principal (4–5; es la recolección).

Mediciones de `--bench-draw 300` a 200×60 (~495 procesos, 3 ejecuciones
intercaladas con el binario anterior, 2026-12-09):

| Medida | Antes | Después |
|---|---|---|
| frame completo | 0.133–0.148 ms | 0.133–0.134 ms |
| frame por diferencias | 0.136–0.139 ms | 0.135–0.138 ms |
| pantalla de configuración abierta (pestaña Layout), por diferencias | — | 0.151–0.152 ms |

`--bench-draw` añade esa última pasada. La pantalla abierta no reserva
memoria: esquema, listas y elecciones son arrays fijos.

Pendiente o a revisar con la parte de datos:

- `config_path()` y `config_write_keys()` son *stubs*: hasta que lleguen,
  `W` dice `cannot save: not implemented yet`. El contrato no dice qué
  pasa con `layout = ...` de más de 511 bytes (el campo de `config_t`): una
  distribución editada muy grande no se guardaría bien. La interfaz no
  guarda si `layout_to_string()` no cabe en 512 bytes.
- `config_t` no recuerda la ruta de `--config`; se pasa aparte con
  `ui_set_config_file()` desde `main.c`. Sería más limpio un campo en
  `config_t`.
- Las líneas `color.*` no se guardan desde la interfaz (no hay editor de
  colores por papel, solo de tema); se escriben a mano en `mtoprc`.
- En la consola de Linux `Alt+←`/`Alt+→` cambian de consola virtual: ahí
  quedan `+`/`-` en la pestaña Layout.

## Fase 8 — Distribución y pulido (v1.0)

- Binarios estáticos por arquitectura publicados en cada versión.
- `make install PREFIX=...` que instale binario y página de manual (`mtop.1`).
- Paquetes sencillos: `.deb`, `PKGBUILD` y `APKBUILD` (Alpine).
- Pruebas en tmux, screen, consola de Linux sin UTF‑8, SSH lento y
  terminales claras/oscuras.
- Casos límite: `/proc` con `hidepid=2`, contenedores sin permisos, procesos
  que mueren a mitad de lectura y terminales de menos de 80 columnas
  (las columnas se ocultan por prioridad).
- CHANGELOG y etiquetas de versión.

### Estado de la fase 8

- [x] `make install PREFIX=... DESTDIR=...`, `make uninstall` y `mtop(1)`
  (prueba: todas las opciones de `--help` están en el manual; `groff -ww` sin avisos).
- [x] Estáticos x86_64 / aarch64 / armv7 (~360 KB cada uno) compilados sin
  binfmt (zig cc en Alpine) y ejecutados con qemu de usuario en contenedor.
- [x] `make dist` (tarball + SHA256SUMS), `.deb` (instalado en Debian 12),
  PKGBUILD (`makepkg` en Arch) y APKBUILD (`abuild` en Alpine).
- [x] CI (gcc y clang 18, sanitizadores) y publicación con etiquetas `v*`
  (no ejecutadas todavía en GitHub).
- [x] Probado en tmux y GNU screen: 80×24 a 1×1 y redimensionado rápido;
  consola de Linux sin UTF‑8 (0 bytes no ASCII); fondo claro.
- [x] Bytes por frame (120×40): 47 B con datos fijos, ~3,8 KB en un sistema
  real con 24 bits, ~2,2 KB con 16 colores.
- [x] `hidepid` y contenedores sin permisos detectados (probado con fixtures,
  no con un `/proc` real montado con `hidepid`). Ahora también con un
  `/proc` real montado con `hidepid=2` dentro de un contenedor
  (`tests/container/hidepid.sh`).
- [x] Analizadores de reglas, distribuciones, `mtoprc` y líneas de `/proc`
  con libFuzzer (`make fuzz`) y una regresión portable que corre en
  `make test`.
- [x] 5000 procesos (fixture): 75,6 ms por frame con SHR, 45,7 ms sin él. El
  fixture lee además `status` para el uid; en `/proc` real esa lectura sobra.
- Pendiente: editor de colores por papel; ASan con Clang < 18 falla en
  kernels con `mmap_rnd_bits=32` (limitación del entorno, no de mtop).
  `-p PID` invisible por `hidepid` ya distingue la falta de permisos de un
  proceso inexistente (código 2 en ambos casos).

---

## Red por proceso (1.1): optimización y medidas

Máquina de referencia: 16 CPUs, ~520 procesos reales, 2026-12-12. La carga
del sistema no estaba controlada (otros trabajos saturaban varios núcleos),
así que se midió el **tiempo de CPU del proceso** por frame con
`clock_gettime(CLOCK_PROCESS_CPUTIME_ID)` y se alternaron el binario anterior
y el nuevo en cada repetición; los tiempos de pared solo se usan como
referencia. Cada cifra es la mediana de 5–7 repeticiones, 40–60 frames por
repetición.

### Lo que dijo el perfilado

- El coste del volcado completo **no** dependía del número de sockets. Con
  todos los estados, `sendto`+`recv` costaban ~12–15 ms; filtrar estados
  (281 → 103 sockets activos) bajaba a ~8 ms, pero una máscara con **cero**
  sockets coincidentes seguía costando 8–12 ms. El kernel recorre la tabla
  *ehash* completa aunque el filtro descarte todo, así que filtrar estados
  solo no bastaba.
- Entre 2 y 5 sockets nuevos por cada recorrido de 2 s, casi todos `unix`:
  pedir un volcado por cada uno habría vuelto al coste de antes.
- Leer `/proc/net/tcp` + `/proc/net/tcp6` cuesta ~2,3 ms con ~280 sockets
  (y crece con el número de sockets del *netns*).
- Una petición exacta `SOCK_DIAG_BY_FAMILY` por socket, agrupada en un solo
  `sendmsg` por lote de 64, cuesta ~0,3 ms con ~60 sockets y ~0,5 ms con
  ~100. Devuelve el mismo `tcp_info` que el volcado.

### Qué se cambió

- `idiag_states` pide solo los estados que pueden mover bytes:
  ESTABLISHED, SYN_SENT, SYN_RECV, FIN_WAIT1/2, CLOSE_WAIT, LAST_ACK y
  CLOSING. LISTEN no tiene carga útil y TIME_WAIT/CLOSE no tienen fd.
  Decisión: un socket que pasa a TIME_WAIT pierde su último delta parcial
  (el tramo entre la última muestra y el cierre); se documenta en
  `netproc.c`, igual que la regla de la primera muestra.
- Cada recorrido de fd (2 s) lee `/proc/net/tcp{,6}` y obtiene el *4-tuple*
  exacto de cada socket activo. Entre recorridos, cada frame pide los
  contadores con una petición exacta por socket, en lotes. El volcado
  completo queda como **respaldo** (si `/proc/net/tcp` no se puede leer o
  falla la vía exacta).
- El recorrido sigue siendo el único que asigna dueños. Si un inodo ahora
  tiene otro *4-tuple* (inodo reutilizado por una conexión nueva), se
  reinicia su base: la primera muestra vuelve a ser 0.
- El socket netlink se reutiliza entre frames, los búferes son de 64 KiB y
  solo se pide `INET_DIAG_INFO`.
- El recorrido se salta hilos del kernel y zombis. Si ningún proceso
  visible tiene sockets, no hay ni volcado ni consultas.

### Medidas

Coste aislado de `netproc_update()` (la lista de procesos ya está leída),
~520 procesos, 60 frames:

| Escenario | Antes | Después |
|---|---|---|
| frames sin recorrido de fd (mediana) | 18,1 ms (13,0–20,2) | 0,43 ms (0,30–0,44) |
| frame que recorre fds (recorrido forzado en cada frame) | 29,8 ms (28,4–48,0) | 22,7 ms (21,7–33,0) |

En el segundo escenario el frame nuevo incluye la lectura de
`/proc/net/tcp{,6}` (~2,3 ms) y ya no incluye el volcado (~8–12 ms). La
varianza es alta porque el resto de la máquina competía por CPU y caché.

Frame completo con y sin las columnas `net_rx`/`net_tx` (copia de
`tests/bench_data.c` con una pasada `NET`, 40 frames seguidos; el frame de
calentamiento queda fuera de la mediana):

| Medida | Antes | Después |
|---|---|---|
| extra de `net_rx`/`net_tx` sobre el mismo frame sin ellas | 14,0 ms (12,3–14,0) | 1,0 ms (0–3) |
| `/proc` real, vista sin columnas de red | ~11–14 ms | ~11–14 ms |

El `--bench` de `main.c` no pide columnas de red, por eso la tabla usa el
banco equivalente con una pasada `NET`. El primer frame con red paga el
recorrido completo (~30 ms) y solo sirve de base.

Verificación funcional real: `python3 -m http.server` en un puerto alto y
`curl --limit-rate 800k` contra él, con
`--columns "pid net_rx net_tx command"` y `-d 1`. Las tasas de `curl`
(RX) y de `python3` (TX) coinciden frame a frame (±10 %) con el límite, y
la primera muestra es 0. `tests/unit/test_netproc.c` añade dos casos
extremo a extremo (IPv4 e IPv6 sobre `::1`) que comprueban la base 0, la
vía exacta, el tiempo transcurrido y el descubrimiento de una conexión
nueva en el siguiente recorrido; se saltan si no hay netlink o
`tcp_info`.

### Límites que quedan

- El recorrido de fds sigue costando ~20–30 ms cada 2 s. Con el `delay`
  por defecto (2,0 s) cae en **cada** frame, así que el frame real con red
  cuesta ~22–31 ms, no < 5 ms; el objetivo de < 5 ms solo se cumple entre
  recorridos. Reducirlo exige otra fuente de dueños (eBPF, fuera del
  alcance) o espaciar más el recorrido. Se evaluó saltarse procesos cuyo
  número de fds no cambia, pero un cambio de socket que reutiliza el mismo
  número de fd se perdería hasta el siguiente barrido completo; no se
  implementó.
- Una conexión abierta entre dos recorridos aparece en el siguiente
  (≤ 2 s). Los bytes anteriores al descubrimiento no se atribuyen y su
  primera muestra es 0. Una conexión que nace y muere dentro de esos 2 s
  puede no verse.
- TIME_WAIT pierde el último delta parcial, como se ha dicho.
- `/proc/net/tcp` se lee en cada recorrido que vea algún fd de socket
  (~2,3 ms con ~280 sockets). Si no se puede leer, se vuelve al volcado
  completo de respaldo, con el coste antiguo.
- La petición exacta usa `idiag_if = 0` porque `/proc/net/tcp` no publica
  el ifindex; para sockets atados a una interfaz concreta el respaldo por
  volcado sí lo rellena. En sockets normales está verificado con IPv4 e
  IPv6 en las pruebas.
- `netproc.h` sigue describiendo en su párrafo de coste el volcado por
  frame; actualizar ese texto queda fuera de los ficheros de esta rama.
- Los sockets de otros usuarios siguen sin poder atribuirse sin root (sin
  cambios).

---

## Esquema de teclas propuesto (propio, parecido a htop)

| Tecla | Acción |
|---|---|
| `q`, `F10` | salir |
| `?`, `F1` | ayuda |
| `Tab` / `Shift-Tab` | cambiar el panel con foco |
| `↑ ↓ j k`, `PgUp PgDn`, `g G` | moverse |
| `/` | filtrar |
| `u` | filtrar por usuario |
| `<` `>` | columna de orden anterior/siguiente |
| `P` `M` `T` `N` | ordenar por CPU, memoria, tiempo o PID (atajos de top) |
| `I` | invertir el orden |
| `t` | vista de árbol |
| `c` | línea de comandos completa |
| `H` | mostrar hilos |
| `Enter` | detalle del proceso |
| `espacio` | marcar o desmarcar |
| `F9` | menú de señales (`k` se queda para moverse) |
| `x` | SIGTERM rápido (con confirmación) |
| `[` `]` | renice |
| `f` | fijar la selección al proceso |
| `w` | añadir o quitar de vigilados |
| `R` | crear una regla para el proceso seleccionado |
| `D` | dejar las reglas en segundo plano de forma temporal (pregunta el `ttl`) |
| `a` / `d` | escribir una regla / modo de prueba (*dry run*) |
| `g`, `espacio`, `Supr` | (en el panel `guard`) vigilantes en segundo plano, encender/apagar y quitar regla |
| `Alt+←↑↓→` | redimensionar el panel con foco (`↓`/`→` lo agrandan) |
| `z` | pausar el refresco |
| `+` `-` | cambiar el intervalo |
| `S`, `F2` | configurar paneles y columnas |
| `W` | guardar la configuración |

Cambios respecto a v0.1: `espacio` pasa de pausar a marcar (la pausa pasa a
`z`) y `r` deja de refrescar (se puede usar `Ctrl-L`).

## Orden y estimación orientativa

| Fase | Esfuerzo aproximado |
|---|---|
| 0 Cimientos y portabilidad | 1–2 fines de semana |
| 1 Paneles, columnas y estilo | 2–3 fines de semana |
| 2 Uso diario | 1 fin de semana |
| 3 Árbol, control y seguimiento | 2 fines de semana |
| 4 Vigilante con reglas | 2 fines de semana |
| 5 Detalle de proceso | 1–2 fines de semana |
| 6 Paneles de sistema | 1–2 fines de semana |
| 7 Personalización desde la UI y JSON | 2 fines de semana |
| 8 Distribución | continuo |

## Decisiones tomadas

- Objetivo: htop más amigable, con **distribución en paneles personalizable**.
- Teclas: **esquema propio parecido a htop**.
- **Alternativa en ASCII** desde la fase 1.
- **Tabla de columnas en la fase 1**.
- Prioridades: **ligereza extrema** y **binario estático portable**.
- Nuevas funciones: **seguimiento de PIDs** (fase 3) y **vigilante con reglas**
  que puede matar procesos (fase 4).
- Vigilante: **para pruebas puntuales y con la app abierta**. Se puede dejar
  en segundo plano de forma **temporal** (con `ttl` obligatorio y fin
  automático cuando mueren los vigilados), nunca como servicio permanente.
- Ratón: **completo en terminales modernas**. En la consola de Linux, **solo
  lo funcional** (todo con el teclado).
- Terminales modernas: **color real**, **ocupar toda la terminal** y
  **adaptarse al redimensionar** la ventana.
