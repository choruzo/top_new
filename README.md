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
-d   segundos entre refrescos (por defecto 2.0)
-n   número de frames y salir
-h   ayuda
-V   versión
```

Ejemplos:

```bash
./mtop                 # interactivo
./mtop -d 1            # refresco cada segundo
./mtop -b -n 3 -d 2    # tres capturas de texto, separadas 2s
```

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
| `/proc/<pid>/statm` | páginas `size` / `resident` / `shared` para VIRT / RES / SHR |
| `/proc/<pid>/status` | la línea `Uid:` para la columna USER |

La lista de PIDs sale de recorrer el directorio `/proc` y quedarse con los
nombres numéricos.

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
- `SIGWINCH` redimensiona: el tamaño se relee con `ioctl(TIOCGWINSZ)` y las
  líneas se recortan al ancho actual.

## Limitaciones (a propósito, para la primera versión)

- Sin colores.
- Sin búsqueda ni filtro.
- Sin vista de árbol (`/proc/<pid>/stat` da el `ppid`, es fácil añadirlo).
- Sin hilos: se muestra el proceso, no cada `task`.
- Sin cgroups ni detección de contenedores.
- Sin I/O por proceso (`/proc/<pid>/io`).
- En sistemas con muchos procesos el refresco es O(n²) al cruzar la foto previa
  (lineal por proceso, pero sin índice); con miles de procesos se nota.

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

Todo está en `mtop.c`, en este orden:

1. utilidades (`slurp`, caché de usuarios)
2. lectura de `/proc/stat` y `/proc/meminfo`
3. lectura de procesos (`read_one_proc`)
4. cálculo de deltas y porcentajes
5. ordenación
6. terminal (modo crudo, tamaño, teclas)
7. dibujo (buffer de frame + secuencias ANSI)
8. refresh y bucle principal

Para añadir una columna: se añade el campo a `proc_t`, se rellena en
`read_one_proc`, se formatea en `draw` y se ajusta la cabecera y el ancho.
