# mtop

Un clon pequeño de `top` escrito en **C puro** para Linux. Sin ncurses, sin
librerías externas: todo sale de leer `/proc` a mano y de escribir secuencias
ANSI en la terminal.

Lo justo para entender cómo funciona un monitor de procesos y para tener tu
propio binario, no una copia del de procps.

## Compilar y ejecutar

```bash
make
./mtop
```

Opciones:

```
-b   modo batch (texto plano, sin pantalla alternativa). Es el modo por
     defecto si la salida no es un terminal.
-d   segundos entre refrescos (0.1 a 3600; por defecto 2.0)
-n   número de frames y salir
--config FILE
     lee la configuración de FILE en vez de la ruta por defecto
--colors=MODE
     profundidad de color: auto, none, 8, 16, 256 o true
--ascii
     usa el juego de glifos ASCII
--no-mouse
     desactiva el ratón
--layout EXPR
     expresión de distribución de paneles
--columns LIST
     ids de columna separados por espacios
--sort COL
     columna de orden; el prefijo - ordena descendente y + ascendente
--proc-root DIR
     lee todos los datos de procesos de DIR en vez de /proc; la variable
     MTOP_PROC_ROOT hace lo mismo
--bench N
     hace N refrescos sin dibujar con los datos de la vista por defecto
     (incluida SHR) y otros N sin leer statm; muestra ms por frame
     (media y máximo) y el RSS máximo
-h   ayuda
-V   versión
```

Ejemplos:

```bash
./mtop                 # interactivo
./mtop -d 1            # refresco cada segundo
./mtop -b -n 3 -d 2    # tres capturas de texto, separadas 2s
MTOP_PROC_ROOT=tests/fixtures/basic ./mtop -b -n 1
./mtop --config ./mtoprc --sort=-cpu --colors=256
```

## Configuración

La configuración se lee de `$XDG_CONFIG_HOME/mtop/mtoprc` o, si esa
variable no está definida, de `$HOME/.config/mtop/mtoprc`. `--config FILE`
usa otra ruta. Que el fichero por defecto no exista no es un error; una ruta
explícita que no exista sí lo es.

El formato es una línea por opción, `clave = valor`. Los espacios alrededor
de la clave y del valor se ignoran, las líneas vacías y las que empiezan por
`#` se saltan y el valor puede ir entre comillas simples o dobles. Un error
se anuncia como `fichero:línea: mensaje` y no se trunca ningún valor: si no
cabe en su campo, es un error.

| Clave | Valor | Por defecto |
|---|---|---|
| `layout` | expresión de distribución de paneles (la interpreta la UI) | integrada |
| `columns` | ids de columna separados por espacios | integrada |
| `sort` | columna de orden; `-col` descendente, `+col` ascendente | la de la columna |
| `delay` | segundos entre refrescos, de 0.1 a 3600 | `2.0` |
| `colors` | `auto`, `none`, `8`, `16`, `256` o `true` | `auto` |
| `ascii` | `auto`, `on`, `off`, `yes`, `no`, `true` o `false` | `auto` |
| `mouse` | igual que `ascii` | `auto` |
| `theme` | nombre del tema de color | integrado |

La precedencia es: valores integrados < fichero < línea de comandos. Las
opciones de la línea de comandos (`-d`, `--colors`, `--ascii`,
`--no-mouse`, `--layout`, `--columns`, `--sort`) se aplican después del
fichero, sin importar el orden en que aparezcan.

Ejemplo de `mtoprc`:

```
# Distribución de la fase 1: CPU arriba, procesos abajo.
layout = vsplit(40%, cpu, procs)
columns = pid user cpu mem res state time command
sort = -cpu
delay = 1.0
colors = 256
ascii = auto
mouse = on
theme = dark
```

`sort = -cpu` fija el orden descendente; `sort = +cpu` lo fija ascendente y
`sort = cpu` deja que la columna decida su orden natural.

## Pruebas y compilaciones especiales

```bash
make test                        # salida batch de las fixtures
make debug                       # mtop-debug con ASan/UBSan
make test BIN=./mtop-debug       # las mismas pruebas con el binario de depuración
make static                      # binario estático con musl vía Docker
UPDATE=1 tests/run.sh            # regenerar tests/expected/
scripts/mkfakeproc.sh 5000 /tmp/fakeproc
MTOP_PROC_ROOT=/tmp/fakeproc ./mtop --bench 20
```

Las fixtures de `tests/fixtures/` son árboles de `/proc` mínimos: `basic`,
`oldkernel` (sin `MemAvailable`) y `vanishing` (procesos que desaparecen entre
lecturas). `cores` guarda dos versiones de `stat` para los tests unitarios de
CPU por núcleo.

## Teclas

| Tecla | Acción |
|---|---|
| `q` / `Ctrl-C` | salir |
| `P` | ordenar por CPU |
| `M` | ordenar por memoria |
| `T` | ordenar por tiempo acumulado |
| `N` | ordenar por PID |
| `j` / `k` / flechas | mover la selección |
| `PgUp` / `PgDn` | saltar 10 filas |
| `g` / `G` | ir al principio / final |
| `x` | matar el proceso seleccionado (pide confirmación, manda `SIGTERM`) |
| `espacio` | pausar / reanudar el refresco |
| `+` / `-` | subir / bajar el intervalo |
| `r` | refrescar ya |
| `Ctrl-Z` | suspender (devuelve la terminal; `fg` para volver) |

## Columnas

```
    PID USER       PR  NI     VIRT      RES      SHR S  %CPU  %MEM     TIME+ COMMAND
```

- `PR` / `NI`: prioridad y nice del proceso (valores del kernel).
- `VIRT`: memoria virtual (VSZ), de `/proc/<pid>/statm` campo `size`.
- `RES`: memoria residente, campo `resident`.
- `SHR`: memoria compartida, campo `shared`.
- `S`: estado (`R` corriendo, `S` durmiendo, `D` esperando I/O, `T` parado,
  `Z` zombi).
- `%CPU`: uso de CPU desde el último refresco. **100% = un núcleo saturado**,
  así que en una máquina de 16 núcleos un proceso puede pasar de 100.
- `%MEM`: `RES / MemTotal`.
- `TIME+`: tiempo de CPU acumulado (user + system).

## Cómo funciona

Cada frame se lee esto:

| Fichero | Para qué |
|---|---|
| `/proc/stat` | jiffies de CPU (user, nice, system, idle, iowait, irq, softirq, steal) |
| `/proc/meminfo` | `MemTotal`, `MemFree`, `MemAvailable`, `Buffers`, `Cached`, `SReclaimable`, `Swap*` |
| `/proc/loadavg` | los tres load averages |
| `/proc/uptime` | segundos desde el arranque |
| `/proc/<pid>/stat` | estado, nice, prioridad, ticks de CPU, `starttime`, `vsize`, `rss` |
| `/proc/<pid>/statm` | páginas `size` / `resident` / `shared`, **solo si el colector pide SHR** |
| `/proc/<pid>/status` | la línea `Uid:`, **solo con una raíz falsa** (`--proc-root`) |

La lista de PIDs sale de recorrer el directorio de la raíz con `getdents64` y
quedarse con los nombres numéricos.

`/proc/stat` se lee **una sola vez por frame**. De esa misma lectura salen la
línea agregada `cpu` y todas las líneas `cpuN`; el delta por núcleo se calcula
con la misma fórmula que el agregado y se publica en `snapshot_t.cores`
(`ncores`). Los números `cpuN` pueden tener huecos si hay CPUs desconectadas,
así que el estado previo se guarda por id, no por posición.

Todas las rutas se construyen sobre una raíz configurable (`/proc` por
defecto, o `MTOP_PROC_ROOT` / `--proc-root`). Además, el número de CPUs se
cuenta siempre a partir de las líneas `cpuN` de `<raíz>/stat`; `sysconf()` solo
se usa como respaldo si ese fichero no existe.

### Leer /proc sin ahogarse en syscalls

Cada frame abre la raíz una vez y guarda el descriptor; a partir de ahí todo
son `openat()` relativos (`openat(rootfd, "1234/stat", …)`) con un `read()`
por fichero y sin `stdio` para los datos de proceso. Las rutas no se formatean
con `snprintf`: el nombre del PID que devuelve `getdents64` se reutiliza tal
cual y solo se le añade `/stat`, `/statm` o `/status`.

El uid de un proceso no hace falta leerlo de `status`: en procfs el dueño del
directorio `/proc/<pid>` es su uid real, así que se obtiene gratis con un
`fstatat()`. Eso vale para `/proc`, pero no para las fixtures: un árbol
`--proc-root` es un directorio normal y su `st_uid` es el del usuario que creó
la fixture, no el del proceso simulado. Por eso `proc_root_is_procfs()`
comprueba el tipo de sistema de ficheros (`statfs`); si no es procfs se sigue
parseando `Uid:` de `status`, que es lo que verifican los tests.

Qué se lee de cada proceso lo decide un conjunto de flags del colector
(`PROC_NEED_SHR`, con `PROC_NEED_CMDLINE` y `PROC_NEED_IO` reservados para
fases futuras). `VIRT` y `RES` ya vienen en `stat`; `statm` solo aporta `SHR`.
La vista por defecto muestra `SHR`, así que lo pide, pero `snapshot_refresh_ex()`
permite saltárselo: `--bench` mide justo los dos casos.

### Las dos fórmulas que importan

Porcentaje global de CPU: se guarda una foto de `/proc/stat` y en el frame
siguiente se calcula el delta.

```
%cpu = 100 * (valor_actual - valor_previo) / (total_actual - total_previo)
```

Porcentaje por proceso, equivalente al de `top`:

```
%cpu = 100 * ticks_del_proceso * n_nucleos / ticks_totales_del_sistema
```

Por eso se multiplica por el número de núcleos: un proceso a tope en un núcleo
de 16 marca 100, no 6.25.

En el **primer frame** no hay foto previa, así que se usan los totales desde el
arranque (promedio de toda la vida del proceso), igual que hace `top` al
arrancar. A partir del segundo frame todo son deltas reales.

### Detalles que no son obvios

- Parsear `/proc/<pid>/stat` es delicado porque el nombre del proceso va entre
  paréntesis y puede contener espacios o paréntesis. Por eso se busca el
  **último** `)` de la línea y se parsea lo que viene detrás; los campos que no
  interesan se saltan con `%*s` en vez de convertirlos.
- `starttime` (campo 22) es la clave para no matar al proceso equivocado: si un
  PID se reutiliza, el `starttime` cambia. Antes de mandar la señal se relee y
  se compara.
- El refresco espera en `poll()` con timeout, así la pantalla se actualiza sola
  pero el teclado responde al instante.
- La terminal se pone en modo crudo (sin eco ni línea) y se usa la pantalla
  alternativa (`\x1b[?1049h`), así al salir tu terminal queda como estaba.
  También al salir por `SIGINT`, `SIGTERM`, `SIGHUP` o `SIGQUIT`, al cerrarse
  la terminal y tras un fallo (`SIGSEGV`, `SIGBUS`, `SIGABRT`, `SIGFPE`,
  `SIGILL`): el manejador restaura con `write()` y `tcsetattr()` y vuelve a
  lanzar la señal para que el estado de salida sea el correcto.
- En modo crudo `Ctrl-Z` llega como el byte `0x1A` y se trata como
  suspensión: se devuelve la terminal, el proceso se para con `SIGTSTP` y, con
  `fg`, vuelve al modo crudo y redibuja. Un `SIGTSTP`/`SIGCONT` externo hace lo
  mismo.
- `SIGWINCH` solo marca un indicador. Las ráfagas (arrastrar el borde de la
  ventana) se agrupan: se redibuja cuando pasan 30 ms sin otro `SIGWINCH`, pero
  nunca más de 100 ms después del primero, y siempre una última vez con el
  tamaño final. Tras un cambio de tamaño se borra la pantalla entera; la
  selección y el desplazamiento de la lista se conservan.
- Por debajo de 40×10 se muestra `terminal too small (AxB)` centrado en lugar
  de un dibujo recortado (el texto es ASCII para terminales sin UTF‑8).
- Cada frame se construye en un búfer que crece si hace falta y se manda con
  un único `write()`. Las líneas se sobrescriben en su sitio (`\x1b[K` limpia
  el resto), así que no hay parpadeo. El recorte al ancho cuenta columnas
  visibles: no parte secuencias de escape ni caracteres UTF‑8, y los bytes de
  control de un nombre de proceso se muestran como `?`.

## Limitaciones (a propósito, para la primera versión)

- Sin colores.
- Sin búsqueda ni filtro.
- Sin vista de árbol (`/proc/<pid>/stat` da el `ppid`, es fácil añadirlo).
- Sin hilos: se muestra el proceso, no cada `task`.
- Sin cgroups ni detección de contenedores.
- Sin I/O por proceso (`/proc/<pid>/io`).
- Con miles de procesos el coste dominante son las lecturas de
  `/proc/<pid>/{stat,statm,status}`; la búsqueda de la foto anterior ya es
  logarítmica.

## Ideas para la siguiente iteración

1. **Buscar/filtrar** con `/` y un buffer de texto sobre `comm`.
2. **Árbol de procesos** usando el `ppid` que ya se parsea (campo 4) y dibujar
   con `├─`/`└─`.
3. **Barras por núcleo**: `/proc/stat` tiene una línea `cpuN` por CPU.
4. **Colores**: verde/amarillo/rojo según `%CPU` y `%MEM`; el estado en rojo.
5. **I/O y memoria detallada** desde `/proc/<pid>/io` y `/proc/<pid>/smaps_rollup`.
6. **Hilos** leyendo `/proc/<pid>/task/`.
7. **Salida JSON** (`--json`) para scripts, reutilizando el mismo `refresh_data()`.

## Estructura

El código está partido en módulos con una frontera clara entre recolección de
datos y dibujo:

| Fichero | Responsabilidad |
|---|---|
| `src/util.c/.h` | utilidades comunes: `mono()`, `slurp()`, `is_all_digits()`, la caché de usuarios (`user_of()`) y las constantes del sistema (`sysconst_init()` / `sysconst()`: HZ, tamaño de página y número de CPUs). También `proc_path()`, el único sitio que construye rutas de `/proc`. |
| `src/sysinfo.c/.h` | `/proc/stat`, `/proc/meminfo`, `/proc/loadavg` y `/proc/uptime`, más los deltas globales de CPU. Entrega también las muestras `cpuN` de la misma lectura de `stat`. |
| `src/proc.c/.h` | `proc_t`, lectura de `/proc/<pid>/{stat,statm,status}`, `prev_t`, cálculo de `%CPU` y `%MEM`, `starttime` y ordenación (`cmp_proc` con el criterio explícito). |
| `src/snapshot.c/.h` | `snapshot_t`, la foto de un frame, y `snapshot_refresh()`: junta todo lo anterior, calcula el delta por núcleo y ordena. El estado previo vive aquí, nunca en la UI. |
| `src/term.c/.h` | terminal: modo crudo, pantalla alternativa, restauración, tamaño (`TIOCGWINSZ`), `read_key()` y manejadores de señal. |
| `src/ui.c/.h` | dibujo: buffer de frame, formateadores, mensajes de estado, selección, `draw()`, `render()` y `handle_key()`. Solo lee el snapshot. |
| `src/main.c` | opciones (`getopt`), arranque y bucles batch e interactivo con `poll()`. |
| `tests/` | fixtures de `/proc` y `run.sh`, que compara la salida batch con `tests/expected/`. |
| `scripts/` | `mkfakeproc.sh` (árbol de `/proc` sintético) y `build-static.sh` (musl estático con Docker). |
| `Makefile` | `make`, `test`, `debug`, `static` y `clean`. |

La UI consume `const snapshot_t *`; lo único que puede pedir es un refresco o
un re-orden. Para añadir una columna: se añade el campo a `proc_t`, se rellena
en `read_one_proc`, se formatea en `draw` y se ajusta la cabecera y el ancho.

