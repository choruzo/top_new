# mtop

English: [README.md](README.md)

Un clon pequeño de `top` escrito en **C puro** para Linux. Sin ncurses, sin
librerías externas: todo sale de leer `/proc` a mano y de escribir secuencias
ANSI en la terminal.

Lo justo para entender cómo funciona un monitor de procesos y para tener tu
propio binario, no una copia del de procps.

## Capturas

![Demostración: árbol, filtro, detalle, configuración, distribución server y una regla que para una prueba](docs/demo.gif)

El GIF se graba con `scripts/demo/record.sh` dentro de un contenedor Debian
desechable, así que solo muestra procesos de ejemplo.

Vista por defecto: núcleos, memoria por proceso y lista de procesos.

![Vista por defecto](docs/screenshots/normal.png)

Árbol de procesos (`t`) con la selección fijada a un proceso (`f`).

![Árbol y seguimiento](docs/screenshots/tree-follow.png)

Prueba lanzada con una regla (`mtop --rule "children-of:PID rss > 300M for
2s -> term" -- ./prueba`): el panel de vigilados muestra el consumo y la
franja del vigilante, la regla. Cuando se dispara, el vigilante termina la
prueba y muestra el resumen.

![Vigilante armado](docs/screenshots/guard-armed.png)
![Vigilante disparado](docs/screenshots/guard-fired.png)

Detalle de un proceso (`Enter`): identidad, línea de comandos, rutas,
memoria (PSS, swap, anónima, de ficheros), E/S, descriptores, cgroup,
hilos y entorno.

![Detalle de un proceso](docs/screenshots/detail.png)

Panel `gpu` (1.1) con `graph:gpu` al lado y las columnas `gpu`/`gpu_mem`,
con una codificación VA-API en marcha.

![Panel GPU](docs/screenshots/v1.1-gpu-panel.png)

Pestaña Profiles de la configuración (1.1): cambiar de perfil, guardar el
actual como perfil nuevo, sobrescribir y borrar.

![Perfiles](docs/screenshots/v1.1-profiles.png)

Un hilo por fila (`H` o `-H`).

![Hilos](docs/screenshots/threads.png)

Distribuciones predefinidas con los paneles de sistema: `--layout server`
(red, discos y gráfica de CPU) y `--layout laptop` (memoria, temperaturas y
presión).

![Distribución server](docs/screenshots/layout-server.png)
![Distribución laptop](docs/screenshots/layout-laptop.png)

Pantalla de configuración (`S` o `F2`): a la izquierda el árbol de la
distribución y las pestañas de columnas, colores y opciones; a la derecha,
la distribución real, que cambia al momento. `W` guarda en `mtoprc`.

![Pantalla de configuración](docs/screenshots/setup.png)

Tema `light`, para terminales con fondo claro.

![Tema claro](docs/screenshots/theme-light.png)

Modo ASCII para la consola de Linux (`--ascii`).

![Modo ASCII](docs/screenshots/ascii.png)

Hilos en árbol (`-H --tree`, con `c`): cada hilo cuelga de su proceso y
lleva su propio nombre; solo el hilo principal muestra la línea de comandos.

![Árbol de hilos](docs/screenshots/v1-thread-tree.png)

`Enter` (o doble clic) en el panel `cgroups` filtra la lista por ese cgroup.

![Filtro por cgroup](docs/screenshots/v1-cgroup-filter.png)

Terminal de 60×20 y consola de Linux sin UTF-8 (`TERM=linux LANG=C`).

![60x20](docs/screenshots/v1-narrow-60x20.png)
![Consola de Linux](docs/screenshots/v1-linux-console-ascii.png)

Las capturas salen de `tmux capture-pane -e` convertidas con
`scripts/ansi2png.py` (Python 3 y Pillow; con `light` como quinto argumento
simula una terminal de fondo claro).

## Instalación

La forma más rápida es el instalador, que descarga el binario estático de la
última versión para tu arquitectura, comprueba su SHA256 y lo instala con su
página de manual en `~/.local` (en `/usr/local` si lo ejecutas como root):

```sh
curl -fsSL https://raw.githubusercontent.com/choruzo/top_new/main/install.sh | sh
# o, sin curl:
wget -qO- https://raw.githubusercontent.com/choruzo/top_new/main/install.sh | sh
```

Acepta `PREFIX=/ruta`, `MTOP_VERSION=v1.0` para una versión concreta y
`UNINSTALL=1` para desinstalar, por ejemplo
`curl -fsSL …/install.sh | PREFIX=/opt/mtop sh`. Si prefieres leerlo antes
de ejecutarlo, descárgalo con `curl -fsSLO …/install.sh` y lánzalo con
`sh install.sh`.

También puedes hacerlo a mano. Para Linux x86_64, aarch64 y ARMv7 hay binarios estáticos con musl en
[las versiones publicadas](https://github.com/choruzo/top_new/releases).
Descarga `mtop-linux-x86_64`, `mtop-linux-aarch64` o `mtop-linux-armv7`
y `SHA256SUMS` de la misma versión. Comprueba el fichero descargado con
`sha256sum --ignore-missing -c SHA256SUMS`, dale permiso de ejecución
(`chmod +x mtop-linux-x86_64`) y ejecútalo o cópialo a tu `PATH`.
No necesita bibliotecas compartidas.

Para compilar desde el código fuente solo hacen falta un compilador C11
y `make` en Linux:

```sh
make
make install PREFIX=~/.local   # ~/.local/bin/mtop y ~/.local/share/man/man1/mtop.1
# Instalación de sistema (con permisos sobre /usr/local):
make install                  # PREFIX=/usr/local por defecto
make uninstall PREFIX=~/.local
```

Añade `~/.local/bin` al `PATH` si tu distribución no lo incluye.
`BINDIR` y `MANDIR` permiten cambiar los destinos; `DESTDIR` prepara una
raíz de empaquetado sin cambiar el prefijo final:
`make install PREFIX=/usr DESTDIR="$PWD/build/package"`.
La documentación instalada se consulta con `man mtop`.

También hay paquetes `.deb` (`sudo dpkg -i mtop_<versión>_amd64.deb`) y
`.rpm` (`sudo dnf install ./mtop-<versión>-1.x86_64.rpm`) en las versiones
publicadas; para aarch64 se usa el fichero `arm64` o `aarch64`
correspondiente. Para construirlos:

```sh
make deb                      # estático; requiere Docker, dpkg-deb y readelf
BINARY=./mtop make deb         # nativo; además requiere dpkg-shlibdeps
make rpm                      # estático; requiere rpmbuild y readelf
BINARY=./mtop make rpm         # nativo; rpm calcula las dependencias
cd packaging/arch && makepkg -si
# En Alpine, con abuild configurado y como usuario del grupo abuild:
cd packaging/alpine && abuild checksum && abuild -r
```

`packaging/arch/PKGBUILD` y `packaging/alpine/APKBUILD` descargan el tarball
de la etiqueta de versión. El checksum `SKIP` de Arch debe
sustituirse por el de la publicación; `abuild checksum` genera el de Alpine
antes de construir. Guarda esos checksums al distribuir las recetas.

`make static ARCH=aarch64` compila con Zig/musl en un contenedor Alpine
nativo, sin registrar binfmt en el host, y prueba el binario con QEMU en
modo usuario dentro del contenedor. Acepta `x86_64` (por defecto), `aarch64`
y `armv7`. `make dist` genera los tres binarios, el tarball del árbol de
trabajo seguido por Git y `SHA256SUMS` en `build/dist/`. Estas tareas de
distribución requieren Docker, Git, tar y sha256sum; no son requisitos para
compilar y usar mtop de forma normal.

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
--diagnose
     informe de anomalías por muestra (batch; también con --replay);
     con --json, un objeto JSON por muestra
--exit-code
     con --diagnose, termina con código 3 si hubo algún aviso
--history MIN
     minutos de historial para F7 (0 lo desactiva; por defecto 5, máx. 60)
--record FILE
     graba las muestras en un archivo nuevo y privado
--replay FILE
     abre una grabación (en batch, imprime resúmenes)
--compare A B
     compara dos grabaciones, de A (base) a B (también con --json)
--config FILE
     lee la configuración de FILE en vez de la ruta por defecto
--profile NAME
     aplica el perfil guardado NAME ("" = ninguno)
--list-profiles
     imprime los nombres de los perfiles guardados, uno por línea
--colors=MODE
     profundidad de color: auto, none, 8, 16, 256 o true
--ascii
     líneas y barras en ASCII en lugar de UTF-8
--no-mouse
     desactiva el ratón
--layout EXPR
     distribución de paneles o una predefinida (default, server, laptop;
     ver "Paneles y distribución")
--columns LIST
     columnas de la lista de procesos, en orden (ver "Columnas")
--sort COL
     columna de orden (por defecto cpu); el prefijo - ordena descendente
     y + ascendente
-u USER
     solo los procesos de USER (nombre o uid numérico)
-p, --pid PID[,PID...]
     vigila estos procesos (en batch, lista solo esos)
--watch-name STR
     vigila también los procesos cuyo nombre contiene STR
--cmdline
     muestra la línea de comandos completa en lugar del nombre
--hide-kthreads
     oculta los hilos del kernel
--tree
     empieza en la vista de árbol
-H, --threads
     una fila por hilo en lugar de una por proceso (también en batch;
     threads = on en la configuración; la tecla H lo alterna)
--json
     un objeto JSON por frame (ver "Salida para scripts")
--csv
     CSV de las columnas activas (implica -b)
--proc-root DIR
     lee todos los datos de procesos de DIR en vez de /proc; la variable
     MTOP_PROC_ROOT hace lo mismo
--sys-root DIR
     lee los datos de sysfs de DIR en vez de /sys; la variable
     MTOP_SYS_ROOT hace lo mismo
--bench N
     hace N refrescos sin dibujar con SHR y otros N sin leer statm;
     muestra ms por frame (media y máximo) y el RSS máximo
--bench-draw N
     dibuja N frames a 200x60 sin escribirlos: N completos y N por
     diferencias (con un refresco entre cada uno, fuera de la medida)
-h   ayuda
-V   versión
```

Las opciones del vigilante (`--rule`, `--guard`...) se explican en su sección
([Vigilante](#vigilante)).

Ejemplos:

```bash
./mtop                 # interactivo
./mtop -d 1            # refresco cada segundo
./mtop -b -n 3 -d 2    # tres capturas de texto, separadas 2s
MTOP_PROC_ROOT=tests/fixtures/basic ./mtop -b -n 1
./mtop --config ./mtoprc --sort=-cpu --colors=256
./mtop --layout server  # CPU, gráfica, red y discos sobre la lista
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
| `theme` | tema de color: `dark`, `light` o `high-contrast` | `dark` |
| `color.<papel>` | cambia un color del tema: `#rrggbb [on #rrggbb] [bold\|dim\|reverse]` o `default` (ver [Colores y glifos](#colores-y-glifos)) | el del tema |
| `cmdline` | `on` u `off`: línea de comandos completa en vez de `comm` | `off` |
| `hide_kthreads` | `on` u `off`: oculta los hilos del kernel | `off` |
| `threads` | `on` u `off`: una fila por hilo (como `-H`) | `off` |
| `user` | nombre o uid numérico; vacío = todos (máx. 63 caracteres) | vacío |
| `alert.<nombre>` | umbrales del diagnóstico (ver [Diagnóstico automático](#diagnóstico-automático)) | los de la tabla |
| `profile` | perfil que se aplica después de este fichero (vacío = ninguno) | vacío |

### Perfiles

Un perfil es una superposición con nombre en
`$XDG_CONFIG_HOME/mtop/profiles/NOMBRE.rc` (normalmente
`~/.config/mtop/profiles/NOMBRE.rc`), con las mismas claves que `mtoprc`.
La configuración efectiva es: valores integrados, luego `mtoprc`, luego el
perfil y por último las opciones de la línea de comandos; un perfil solo
necesita las claves que cambia. Se elige con `--profile NOMBRE` o con
`profile = NOMBRE` en `mtoprc`; `--profile ""` desactiva el perfil que
seleccione `mtoprc`.

```sh
./mtop --profile server
./mtop --list-profiles
```

Los nombres usan letras, dígitos, `.`, `_` y `-`, no empiezan por punto y
tienen como máximo 32 bytes. Un fichero de perfil no puede seleccionar otro
perfil (sin cadenas). Los perfiles son ficheros de texto: edítalos
directamente o copia en ellos las claves que quieras cambiar respecto a
`mtoprc`.

**Cambiar de perfil en marcha.** `p` abre un menú con los perfiles
guardados (el activo marcado) y `(none)` para quedarse solo con `mtoprc`;
lo elegido se aplica al momento. La pantalla de configuración tiene además
una pestaña **Profiles** (`S` y luego `5`): `Enter` cambia al perfil
elegido, `n` guarda la configuración actual como perfil nuevo (se escribe
el nombre y `Enter`), `o` sobrescribe el elegido y `Supr`/`x` lo borra;
las dos últimas piden `y/N` en la línea de estado, y borrar el perfil que
selecciona `mtoprc` quita también su línea `profile =`. Un perfil guardado
lleva las mismas claves que `W` escribe en `mtoprc` (layout, columns,
sort, theme, delay, tree, cmdline, hide_kthreads, threads, mouse, ascii)
con sus valores actuales, más los colores personalizados; el resto de
líneas de un fichero que ya existía se conserva. El perfil activo aparece
en la línea de estado, junto al intervalo, y `W` guarda además la elección
como `profile =` en `mtoprc`.

El cambio solo toca el aspecto: distribución, columnas, orden, tema y
colores, intervalo, árbol e hilos, y los filtros de usuario, línea de
comandos e hilos del kernel. **Nunca añade ni quita reglas del vigilante**:
las líneas `rule` de un perfil solo se aplican al arrancar. `--colors`,
`--ascii` y `--no-mouse` describen la terminal y se mantienen tras el
cambio; el resto de opciones de la línea de comandos ceden ante el perfil
elegido.

La precedencia es: valores integrados < fichero < perfil < línea de
comandos. Las opciones de la línea de comandos (`-d`, `--colors`, `--ascii`,
`--no-mouse`, `--layout`, `--columns`, `--sort`, `-u`, `--cmdline`,
`--hide-kthreads`) se aplican después del fichero, sin importar el orden en
que aparezcan.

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
cmdline = off
hide_kthreads = off
```

`sort = -cpu` fija el orden descendente; `sort = +cpu` lo fija ascendente y
`sort = cpu` deja que la columna decida su orden natural. `user = alice` (o
`user = 1000`) limita la lista a ese usuario; vacío no filtra. `cmdline = on`
muestra la línea de comandos completa y `hide_kthreads = on` quita los hilos
del kernel de la lista.

### Guardar la configuración

La UI puede guardar sus cambios de distribución y columnas en el mismo
`mtoprc`. El guardado conserva **byte a byte** todo lo que no cambia:
comentarios, líneas vacías, claves desconocidas, reglas y líneas `color.*`
que no se tocan, incluidos los finales de línea CRLF. De cada clave guardada
se sustituye su primera aparición y se eliminan las copias posteriores; las
claves que no estaban se añaden al final. Una clave retirada (valor `NULL`)
se borra; un valor vacío se guarda tal cual. La escritura es atómica: fichero
temporal en el mismo directorio,
`fsync`, `rename` y se mantiene el modo del fichero (0600 si es nuevo). Si
algo falla, el original queda intacto. Si `mtoprc` es un enlace simbólico, se
reescribe su destino y el enlace se conserva.

Los valores que empiezan o acaban en espacio, o que contienen `#`, comillas o
una barra invertida, se guardan entre comillas dobles; dentro de ellas `\"` y
`\\` son los únicos escapes. Al volver a leer, el valor es exactamente el
original.

### Colores por papel en la configuración

Además de `theme = ...`, se puede redefinir un color con una línea
`color.<papel> = <especificación>`:

```
color.cpu_high = #e05555 bold
color.selection = #303040 on #d0d0d0
color.border = default dim
```

La especificación es `#rrggbb` (color real), opcionalmente `on #rrggbb` para
el fondo y los atributos `bold`, `dim` o `reverse`; `default` deja el color
de la terminal. El tema lo cuantiza al nivel disponible (256, 16, 8 o
monocromo). Los nombres de papel válidos son los que aparecen en la ayuda
(`?`, sección del tema) y en la sección *Colores y glifos* de este README
(`cpu_high`, `selection`, `border`, `label`...).

## Salida para scripts (`--json` y `--csv`)

`--json` escribe un objeto JSON por fotograma, en una sola línea; con `-n N`
sale una línea por refresco (JSON Lines). Usa la misma vista que el modo
batch, así que los filtros `-u`, `-p`, `--hide-kthreads`, la búsqueda de texto
y `--cmdline` se aplican igual. Lleva la hora, la carga, la CPU agregada, la
memoria, las tareas y un elemento por proceso con los datos que la vista
recoge. Los bytes son enteros, los porcentajes llevan un decimal y lo
desconocido es `null`, nunca un cero inventado. La línea de comandos solo
aparece si el modo `cmdline` está activo. Los campos opcionales (`shr`,
`io_r`, `io_w`, `net_rx`, `net_tx`, `fds`, `pss`, `swap`, `gpu`, `gpu_mem`, `cgroup`) se
incluyen cuando las columnas activas piden esos datos; si no, se omiten.

```sh
mtop -d 1 --json | jq -r '.procs[] | select(.cpu > 25) | "\(.pid) \(.cpu)% \(.comm)"'
mtop -n 1 --json | jq '[.procs[] | {pid, res}] | sort_by(.res) | reverse | .[0:5]'
mtop -n 1 --json --columns pid,user,cpu,res,shr,io_r,fds,command
```

`--csv` (implica `-b`) escribe las columnas activas en CSV RFC 4180: cabecera
con los ids de columna solo en el primer fotograma, valores crudos sin
unidades (bytes enteros, `%CPU` con un decimal, tiempo en segundos), campo
vacío cuando el dato no se conoce, y comillas dobles (duplicadas) cuando el
campo contiene `,`, `"` o un salto de línea. Las filas terminan en CRLF.

```sh
mtop -n 1 --csv > procesos.csv
mtop -n 1 --csv --columns pid,user,cpu,command | head -3
```

La variable `MTOP_FAKE_TIME` (segundos desde la época) sustituye el campo
`time` del JSON. La usan `tests/run.sh` y las pruebas para que la salida sea
reproducible; no hace falta en el uso normal.

### Guardar desde la interfaz (`W`)

`W` (en la pantalla principal o en la de configuración) escribe en `mtoprc`
(o en el fichero de `--config`) **solo los ajustes cuyo valor actual es
distinto del que tenía mtop al arrancar** (fichero + línea de comandos) o
del último guardado: `layout`, `columns`, `sort`, `theme`, `delay`, `tree`,
`cmdline`, `hide_kthreads`, `threads`, `mouse` y `ascii`. Así, una opción
de la línea de comandos que no se tocó no acaba en el fichero, y un valor
que se cambió y se devolvió a como estaba tampoco. El resto del fichero
(comentarios, reglas, líneas `color.*`, claves no nombradas) se conserva
tal cual. La distribución se guarda por su nombre si coincide con una
predefinida (`layout = server`) y si no como expresión completa. La línea
de estado dice qué claves se guardaron y en qué ruta, o el error.

## Pruebas y compilaciones especiales

```bash
make test                        # salida batch de las fixtures
make debug                       # mtop-debug con ASan/UBSan
make test BIN=./mtop-debug       # las mismas pruebas con el binario de depuración
make fuzz                        # libFuzzer (clang 18) en un contenedor
make fuzz FUZZ_TIME=600          # 10 minutos por harness
tests/container/hidepid.sh       # /proc con hidepid real, en un contenedor
make static                      # binario estático con musl vía Docker
UPDATE=1 tests/run.sh            # regenerar tests/expected/
scripts/mkfakeproc.sh 5000 /tmp/fakeproc
MTOP_PROC_ROOT=/tmp/fakeproc ./mtop --bench 20
```

Las fixtures de `tests/fixtures/` son árboles de `/proc` mínimos: `basic`,
`tree` (la misma con una jerarquía de `ppid` para la vista de árbol),
`oldkernel` (sin `MemAvailable`) y `vanishing` (procesos que desaparecen entre
lecturas). `escapes` reúne nombres con caracteres de control, comillas y barras
invertidas, y una línea de comandos con comas y comillas. `cores` guarda dos
versiones de `stat` para los tests unitarios de CPU por núcleo. La salida
`--json` y `--csv` tiene casos propios (`basic-json`, `basic-csv`,
`escapes-json`, `escapes-csv` y sus variantes con `--cmdline`); `test_output`
comprueba su validez con un analizador RFC 8259, los escapes y el filtrado.
`MTOP_FAKE_TIME` fija el campo `time` para que los ficheros esperados no
cambien.

Los analizadores de reglas, distribuciones, `mtoprc` y de las líneas de
`/proc` tienen harnesses de libFuzzer en `tests/fuzz/` y un reproductor
portable que forma parte de `make test`; ver [docs/fuzzing.md](docs/fuzzing.md).
El caso real de `/proc` montado con `hidepid` se prueba sin tocar el host con
`tests/container/hidepid.sh` (Docker, no forma parte de `make test`).

## Máquina del tiempo y grabación

Pulsa **F7** en la lista de procesos para investigar un pico reciente.
El historial se inicia al abrir mtop y conserva hasta cinco minutos por
defecto. Usa `mtop --history 15` para cambiar la ventana (1 a 60 minutos)
o `--history 0` para desactivarla. Al alcanzar 64 MiB se descartan las
muestras más antiguas, aunque todavía estén dentro de la ventana.

| Tecla | Acción |
|---|---|
| ← / → | Retroceder o avanzar una muestra |
| Inicio / Fin | Ir a la primera o última muestra disponible |
| Espacio | Reproducir con los intervalos originales o pausar |
| `[` / `]` | Saltar al pico anterior o siguiente |
| `s` | Ordenar por CPU, memoria residente, lectura o escritura |
| ↑ / ↓, Re Pág / Av Pág | Desplazar la lista de procesos |
| Esc | Volver al directo o cerrar la reproducción de un archivo |

Cada columna de las gráficas representa una muestra. El cursor `^` indica
el instante seleccionado y `!` marca el inicio de un tramo al 90 % o más
de CPU, RAM, GPU o disco. Se toma la GPU y el disco con mayor ocupación.
La red suma las interfaces salvo `lo`. Los datos desconocidos aparecen
como `?` en las gráficas y `-` en las cifras. La tabla conserva los procesos
observados aunque hayan terminado. Un proceso que nace y muere entre dos
muestras puede pasar inadvertido.

La vista es de solo lectura. El muestreo en directo continúa mientras
navegas, salvo si lo pausaste con `z`. Las reglas del vigilante en directo
siguen activas. La reproducción de un archivo no activa reglas.

```sh
mtop --record sesion.mtop                      # grabar hasta salir
mtop -b -d 2 -n 150 --record prueba.mtop >/dev/null
mtop --replay prueba.mtop                      # abrir la primera muestra
mtop -b --replay prueba.mtop                   # resumen por muestra
```

La grabación requiere un archivo nuevo y privado (0600). Incluye **todas
las tareas recogidas**, independientemente de los filtros de pantalla,
con PID, instante de inicio, nombre corto, CPU, RSS y tasas de E/S.
La línea de comandos y las variables de entorno quedan fuera. El archivo
crece con cada muestra (96 bytes más 80 por tarea, tras 8 bytes de firma).
El límite de memoria del historial no limita el archivo. Usa `-n` para
acotar la grabación. El lector carga el índice de muestras (hasta 64 MiB)
y la lista de tareas del instante elegido.

Desde el repositorio compilado, con systemd de usuario, puedes iniciar una
captura temporal antes de abrir la interfaz. El servicio termina solo,
sin leer reglas de tu configuración. Guarda 450 muestras por defecto
(unos 15 minutos), con un máximo de 1800 y un intervalo de dos segundos.

```sh
scripts/record-background.sh "$HOME/incidente.mtop" 450
./mtop --replay "$HOME/incidente.mtop"
```

### Capturas de incidentes

No hace falta estar grabando cuando ocurre algo: pulsa `w` en F7 o F8 para
guardar el historial que ya está en memoria, o deja que lo haga una regla.

```sh
mtop --rule 'system psi.mem > 20 for 10s -> snapshot'
mtop --guard --ttl 7200 --rule 'name:miservidor rss > 2G -> snapshot'
```

El archivo lleva el historial anterior al disparo y los 30 segundos
siguientes. Otro disparo en ese tiempo alarga el mismo archivo, hasta cinco
minutos. Se guardan en `$XDG_STATE_HOME/mtop/incidents` (normalmente
`~/.local/state/mtop/incidents`), son privados y se abren con `--replay`. Los
automáticos se llaman `auto-FECHA-HORA.mtop`; mtop conserva los 20 más
recientes dentro de 256 MiB y borra los más antiguos. Los guardados con `w`
(`snap-*`) no se borran nunca. Un vigilante sin interfaz (`--guard`, `D`)
muestrea todos los procesos cada `-d` segundos mientras alguna de sus reglas
use `snapshot`. Las capturas necesitan historial: `--history 0` las desactiva.

## Comparación de grabaciones

`mtop --compare base.mtop despues.mtop` compara dos grabaciones: A es la
base y B la captura posterior. Muestra la media, el percentil 95 y el
máximo de CPU, RAM, GPU, disco, tasas de red y PSI, y los diez procesos
con mayor cambio de CPU media y los diez con mayor cambio de memoria
residente. Los procesos se agrupan por nombre porque los PID cambian
entre ejecuciones; los que solo están en A aparecen como `gone` y los que
solo están en B como `new`. Los datos desconocidos siguen siendo
desconocidos (`-`, o `null` en JSON). Con `--json` escribe un objeto JSON
en una sola línea. La comparación se ejecuta antes de leer mtoprc y no se
puede combinar con grabación, reproducción, vigilante, CSV ni benchmark.

## Diagnóstico automático

Pulsa **F8** desde la lista para seguir el estado del sistema. Si aparece
`F8 !2` en la barra inferior hay dos avisos activos. Las flechas ← y →
permiten investigar muestras anteriores. Pulsa **F7** para ver los procesos
del mismo instante y **F8** para volver al diagnóstico. Fin reanuda el
seguimiento en directo. También puedes abrir F8 dentro de una grabación.

Las gráficas terminan en la muestra seleccionada. Cada columna representa
una muestra. `?` o `-` indican datos ausentes. Los avisos desaparecen cuando
la evidencia deja de cumplir la regla. Estos son los umbrales iniciales.

| Señal | Condición del aviso |
|---|---|
| CPU, RAM, GPU o disco | Al menos 90 % durante 10 s en tres o más muestras consecutivas. Para GPU y disco se usa el dispositivo más ocupado en cada muestra. |
| Presión de CPU, memoria o E/S | PSI `some avg10` de al menos 20 %, 10 % o 10 %, respectivamente, con la misma duración y mínimo de muestras. Mide el tiempo con tareas esperando ese recurso. |
| Crecimiento de RSS | El mismo PID e instante de inicio gana al menos 1 MiB en cada uno de cuatro intervalos, con un aumento total de al menos 64 MiB y 25 %. Se muestra el mayor aumento que cumple la regla. |
| Subida de tráfico RX o TX | Dos muestras consecutivas alcanzan al menos cuatro veces la media anterior y la superan en al menos 1 MiB/s. La subida puede ser una transferencia normal. |

Las tendencias usan la muestra seleccionada y cuatro puntos anteriores a
unos 10, 20, 30 y 40 segundos. La media de red usa solo esos cuatro puntos
anteriores, sin solapar las dos muestras evaluadas. Con muestras cada
diez segundos usa los puntos de hace 20, 30, 40 y 50 segundos. Una separación superior
a diez segundos interrumpe el análisis. Se recomienda `-d 2`. El diagnóstico
en directo requiere historial habilitado. Un proceso con el mayor consumo
observado es una pista para investigar. La E/S del proceso suma todos los
dispositivos y el crecimiento de RSS también puede deberse a una caché.

```sh
./mtop --diagnose -d 2 -n 25
./mtop --diagnose --replay sesion.mtop
```

`--diagnose` imprime un informe por muestra sin ejecutar reglas del vigilante.
En modo interactivo el vigilante conserva sus reglas mientras consultas F8.
**En F8**, ↑ y ↓ eligen un aviso. Enter abre el proceso implicado (o la lista
de procesos de esa muestra si ya terminó) y `R` escribe una regla del vigilante
para él, lista para editar. `w`, en F7 o F8, guarda el historial en un archivo.

**Para scripts**, `--diagnose --json` imprime un objeto por muestra y
`--exit-code` hace que mtop termine con código 3 si hubo algún aviso:

```sh
mtop --diagnose --json --exit-code -d 2 -n 25 > salud.jsonl || echo "revísalo"
jq -c 'select(.alerts != []) | {time, rules: [.alerts[].rule]}' salud.jsonl
```

Cada objeto lleva `time`, `tasks`, `metrics` (`cpu`, `ram`, `gpu`, `disk` y
`psi_*` en porcentaje, `net_rx` y `net_tx` en bytes/s; lo desconocido es
`null`), `status` (`collecting` hasta que hay tendencias, `ok` o `incomplete`),
`trend_seconds` y `alerts`. Un aviso lleva `rule` (`cpu`, `ram`, `gpu`, `disk`,
`psi_cpu`, `psi_mem`, `psi_io`, `net_rx`, `net_tx` o `rss_growth`), `value`,
`limit`, `unit`, `seconds`, `pid`, `comm` y `message`. En directo sale una línea
por refresco, así que un aviso que dura se repite.

**Los umbrales** se cambian en `mtoprc` o en un perfil. Se leen al arrancar.

```ini
alert.ram = 97%
alert.gpu = off
alert.net_rx = 20M
alert.rss_growth = 256M
alert.seconds = 30
```

`cpu`, `ram`, `gpu`, `disk` y `psi_*` admiten de 1 a 100 por ciento. `net_rx` y
`net_tx` son el aumento mínimo por segundo y `rss_growth` el aumento total
mínimo. `alert.seconds` (de 5 a 60) es cuánto debe durar una carga.
Las marcas `!` de F7 siguen en el 90 %.

La v1.3 lee archivos de la v1.2 sin datos PSI. Las grabaciones nuevas incluyen
PSI y requieren un lector v1.3 o posterior.

## Teclas

El mapa de teclas está en una sola tabla (`src/keys.c`); la ayuda (`?`) y
la barra inferior se generan a partir de ella. La barra cambia según el
contexto (lista, línea de filtro, formulario de reglas, menú, ayuda) y, en terminales estrechas,
oculta primero los atajos menos importantes.

Generales:

| Tecla | Acción |
|---|---|
| `?` / `F1` | ayuda (en varias columnas si caben; flechas y `PgUp`/`PgDn` para desplazarse, cualquier otra tecla la cierra) |
| `q` / `F10` / `Ctrl-C` | salir |
| `Tab` / `Shift-Tab` | pasar el foco al panel siguiente / anterior |
| `z` | pausar / reanudar el refresco |
| `+` / `-` | subir / bajar el intervalo |
| `Ctrl-L` | recolectar ya y repintar toda la pantalla |
| `Ctrl-Z` | suspender (devuelve la terminal; `fg` para volver) |
| `S` / `F2` | pantalla de configuración (distribución, columnas, colores y opciones; ver abajo) |
| `W` | guardar en `mtoprc` los ajustes cambiados (ver [Guardar desde la interfaz](#guardar-desde-la-interfaz-w)) |
| `p` | cambiar de perfil: solo el aspecto, las reglas del vigilante no cambian (ver [Perfiles](#perfiles)) |
| `Alt+←↑↓→` | redimensionar el panel con foco: `↓`/`→` lo agrandan, `↑`/`←` lo encogen (mueve la división más cercana en esa dirección) |

Lista de procesos:

| Tecla | Acción |
|---|---|
| `j` / `k` / flechas | mover la selección |
| `PgUp` / `PgDn` | saltar una página |
| `g` / `G` / `Home` / `End` | ir al principio / final |
| `F6` | menú para elegir la columna de orden (elegir la actual invierte) |
| `<` / `>` | ordenar por la columna anterior / siguiente |
| `I` | invertir el orden |
| `P` / `M` / `T` / `N` | ordenar por CPU / memoria / tiempo / PID |
| `/` | filtrar por nombre (y por línea de comandos si `c` está activo) |
| `Esc` | quitar un filtro: primero el de texto, luego el de cgroup y luego el de usuario |
| `u` | menú de usuarios: solo los procesos de uno |
| `c` | alternar nombre (`comm`) y línea de comandos completa (con hilos, solo el hilo principal lleva la línea de comandos; los demás, su propio nombre) |
| `K` | ocultar / mostrar los hilos del kernel |
| `H` | una fila por hilo en lugar de una por proceso (el título pasa a `Threads`; en el árbol cada hilo cuelga de su proceso, antes que sus procesos hijos) |

Acciones sobre procesos (si hay procesos marcados, se aplican a **todos los
marcados** en lugar de al seleccionado):

| Tecla | Acción |
|---|---|
| `espacio` | marcar / desmarcar el proceso y bajar una fila |
| `U` | quitar todas las marcas |
| `x` | mandar `SIGTERM` (pide confirmación) |
| `F9` | menú de señales; con un solo proceso el menú es la confirmación, con marcas pide `[y/N]` |
| `[` / `]` | nice −1 (más prioridad; hace falta ser root) / nice +1, un paso por pulsación |
| `f` | seguir el proceso: la selección se queda en él aunque cambie el orden; `f` otra vez, mover la selección o que muera lo suelta. En el árbol, si un antepasado plegado lo ocultaría, se despliega |
| `w` | vigilar / dejar de vigilar el proceso (panel `watch`); con marcas, vigila todos los marcados (o deja de vigilarlos si ya lo estaban todos) |
| `Supr` | olvidar los vigilados que ya terminaron (con el foco en el panel `guard`, quita la regla elegida) |
| `R` | nueva regla del vigilante para el proceso (formulario; con marcas, una regla por cada proceso marcado) |

Detalle de un proceso (fase 5):

| Tecla | Acción |
|---|---|
| `Enter` | abrir el detalle del proceso elegido (también sobre un bloque del panel `watch`, o con doble clic en la lista) |
| `Esc` / `q` / `Enter` | con el foco en el detalle, cerrarlo; ahí `q` **no** sale de mtop (`F10` y `Ctrl-C` sí) |
| `↑` / `↓` / `j` / `k`, `PgUp` / `PgDn`, `g` / `G`, `Home` / `End` | desplazar el detalle (también la rueda) |
| `e` | mostrar / ocultar el entorno del proceso (plegado al abrir) |
| `x` / `F9` / `[` / `]` / `w` / `f` / `R` / `espacio` | actuar sobre el proceso del detalle, y solo sobre él aunque haya marcas |

Vigilante (reglas, fase 4):

| Tecla | Acción |
|---|---|
| `a` | escribir una regla nueva (formulario vacío; `Tab` propone plantillas) |
| `d` | activar / desactivar el modo de prueba (*dry run*: se evalúa y se registra, nunca se actúa) |
| `D` | dejar las reglas funcionando en segundo plano: pregunta el `ttl` (por defecto `guard_ttl`, 1 h) |
| `↑` / `↓`, `Home` / `End` | (panel `guard`) elegir regla |
| `espacio` | (panel `guard`) encender / apagar la regla elegida |
| `Supr` | (panel `guard`) quitar la regla elegida (pide `[y/N]`) |
| `g` | (panel `guard`) vigilantes en segundo plano: elegir uno y pararlo o traer sus reglas aquí |

`a`, `d` y `D` funcionan desde cualquier panel; el resto, con el foco en el
panel `guard` (`Tab`).

Formulario de reglas (`R`, `a`): una caja sobre la línea de estado con la
regla en una línea. `R` la rellena para el proceso elegido con
`pid:<PID> rss > <2 × su RSS, redondeado> for 5s -> term` y el cursor al
final. Se edita como el filtro (`Ctrl-U`, `Ctrl-W`, flechas, `Home`/`End`),
cada cambio se valida con el analizador del vigilante y el error sale debajo
del texto; `Enter` la añade, `Esc` cancela y `Tab` / `Shift-Tab` recorren
plantillas (RSS, CPU y `%mem` con `term`, `notify`, `stop` o
`term, kill after 5s`; sin proceso, plantillas con `name:`, `user:` y
`system`). **Con procesos marcados**, `R` añade una regla por cada marcado:
el texto empieza por `pid:<PID> ` del seleccionado y, al aceptar, ese
selector se cambia por el de cada marca (el umbral es el mismo para todos).
Si se edita el selector, solo se añade la regla tal cual. `D` usa la misma
caja para pedir el `ttl` (`3600`, `90s`, `30m`, `2h`, `1d`; de 1 s a 7 días).

Paneles del sistema (fase 6), con el foco en ellos:

| Tecla | Acción |
|---|---|
| `↑` / `↓` / `j` / `k`, `PgUp` / `PgDn`, `g` / `G`, `Home` / `End` | desplazar `disk`, `net` y `temp`; en `cgroups`, mover la selección (también la rueda; en `cgroups`, clic elige fila) |
| `[` / `]` o `←` / `→` | (panel `graph`) métrica anterior / siguiente |
| `Enter`, doble clic | (panel `cgroups`) la lista muestra solo los procesos de ese cgroup y los de debajo (`cgroup: ...` en el título de la lista); otra vez sobre el mismo, o `Esc`, lo quita |

Vista de árbol:

| Tecla | Acción |
|---|---|
| `t` | activar / desactivar el árbol (`--tree` o `tree = on` para empezar con él) |
| `←` | plegar el nodo; si ya está plegado o no tiene hijos, ir al padre |
| `→` | desplegar el nodo; si ya está desplegado, ir al primer hijo |
| `*` | desplegar todo |

En el árbol, la columna `COMMAND` lleva el prefijo `├─ └─ │` (en ASCII
`` |- `- | ``) y un nodo plegado se marca con `+` (`├+`, o `+ ` delante de una
raíz). El orden elegido se aplica entre hermanos. Con árboles muy profundos
se omiten los niveles más externos para que el nombre conserve al menos la
mitad de la columna. El modo batch también respeta `--tree` (también con
`-H`: los hilos bajo su proceso).

Los procesos marcados se ven en amarillo con `●` (`*` en ASCII) en una
columna a la izquierda, y los vigilados con `◆` (`w`). Esa columna solo
aparece mientras hay algo marcado o vigilado. Las marcas se guardan por
`(pid, starttime)` y las de procesos que terminan se borran solas en el
siguiente refresco. Los resultados (y errores como `permission denied`,
`process gone or replaced` o `not available`) salen en la línea de estado.

Filtro (`/`): se escribe en la barra inferior y la lista se filtra mientras
escribes. Es una subcadena sin distinguir mayúsculas (ASCII). `Enter` lo
mantiene y vuelve a la lista, `Esc` lo borra; `Backspace`, `Supr`,
`Ctrl-U` (borrar todo), `Ctrl-W` (borrar palabra), flechas, `Home`/`End`
editan, y `↑`/`↓`/`PgUp`/`PgDn` siguen moviendo la lista. Con un filtro
activo el título del panel muestra `filter: xyz  (n/total)`. La selección
se conserva por PID mientras siga visible.

Menús (`u`, `F6`, `F9`): cajas centradas que se adaptan al tamaño de la terminal.
Flechas, `j`/`k`, `PgUp`/`PgDn`, `Home`/`End`, `Enter` y `Esc`. Teclear
letras salta al primer elemento que empieza por ellas, o si no hay
ninguno al primero con una palabra que empiece por ellas (en `F9`, `9`
o `K` llevan a `KILL`) (`j`/`k` mueven,
salvo que ya estés tecleando un prefijo: dentro de 1 s también cuentan
como letras).

Ya no quedan teclas reservadas. `k` es "subir"
(como en vim) y el menú de señales va en `F9`, como en htop. Respecto a v0.3:
`espacio` ya no pausa (ahora es `z`) y `r` ya no refresca (`Ctrl-L`).

### Pantalla de configuración (`S`, `F2`)

A la izquierda, un panel con cinco pestañas (si no caben sus nombres
largos se abrevian: `Cols`, `Gen`, `Prof`); a la derecha, la distribución
real, que se actualiza en cada cambio (con menos de 75 columnas el panel
ocupa toda la pantalla). Todo se aplica al momento; `Esc` (o `q`, `S`,
`F2`) cierra y `W` guarda. Cerrar con el editor de colores abierto equivale
a `Esc`: el papel vuelve a lo que tenía. `Tab`/`Shift-Tab` o `1`–`5`
cambian de pestaña,
`↑`/`↓`/`j`/`k`, `PgUp`/`PgDn`, `Home`/`End` se mueven por la lista.

| Pestaña | Teclas |
|---|---|
| **Layout**: el árbol de divisiones como esquema sangrado; el nodo elegido se resalta en la distribución de la derecha (el título de un panel o la línea de una división) | `h` / `v` parten el panel y añaden uno nuevo a la derecha / debajo (se elige de una lista; `graph` pregunta la métrica); `c` cambia el tipo del panel; `Supr`/`x` quitan el panel o la división (el otro lado ocupa su sitio); `s` intercambia los dos lados de una división; `+`/`-` cambian su tamaño (5 % o una fila/columna; `auto` pasa al porcentaje que daba); `e` lo escribe (`40%`, `12` o `auto`); `p` carga una predefinida; `Enter` cambia el tipo de un panel o escribe el tamaño de una división; `Alt+flechas` redimensionan el panel elegido |
| **Columns**: todas las columnas, primero las visibles en su orden, con `[✓]` y la flecha de orden | `espacio`/`Enter` muestran u ocultan; `[`/`]` (o `-`/`+`) la mueven a la izquierda / derecha; `s` ordena por ella (otra vez: invierte) |
| **Colors**: los temas y, debajo, cada papel con su nombre y una muestra (`*` marca los personalizados) | `Enter`/`espacio` sobre un tema lo aplica; sobre un papel abre el editor de colores; `Supr`/`x` devuelve el papel a los colores del tema |
| **General**: intervalo, árbol, línea de comandos, hilos del kernel, una fila por hilo, ratón y ASCII | `espacio`/`Enter` alternan; `+`/`-`, `←`/`→` cambian el intervalo |
| **Profiles**: `(none)` y los perfiles guardados, el activo con `*` | `Enter`/`espacio` (o un segundo clic) cambian a él; `n` guarda el actual como perfil nuevo; `o` sobrescribe el elegido; `Supr`/`x` lo borra (los dos preguntan); las reglas del vigilante nunca cambian |

En las listas para elegir panel, métrica o predefinida: flechas, `Enter`,
`Esc` (volver sin cambiar nada) y una letra salta al siguiente nombre que
empieza por ella. Cada edición del árbol se hace escribiendo el árbol
editado con la gramática y volviéndolo a analizar; los paneles que siguen
conservan su estado (selección, desplazamiento, métrica) y el foco.

**Editor de colores.** Muestra el primer plano y el fondo del papel (cada
uno `default` o RGB, con filas R, G y B), sus atributos `bold`, `dim` y
`reverse`, y una paleta corta; cada cambio repinta toda la pantalla al
momento.

![Editor de colores](docs/screenshots/v1.1-color-editor.png)

- `↑`/`↓` pasan de un campo a otro y `Tab` salta al bloque siguiente;
- `←`/`→` cambian el canal en 1; `[`/`]` (o `-`/`+`, `PgDn`/`PgUp`) en 16;
- `#` permite escribir el color como `#rrggbb` o `#rgb`;
- `espacio` alterna entre `default` y RGB, activa o quita un atributo, o
  toma el color de la paleta (va al primer plano o al fondo, el último que
  se editó); `b`, `d` y `r` alternan los atributos;
- `x` vuelve a los colores del tema; `Enter` se queda con el resultado y
  `Esc` deja el papel como estaba;
- a 256, 16 u 8 colores una línea dice en qué se convierten (la muestra usa
  esa misma cuantización); sin color solo se ven los atributos;
- con ratón: clic en la barra fija el canal, en un atributo lo alterna y en
  una muestra de la paleta la usa; la rueda mueve el canal de 4 en 4.

`W` escribe los papeles cambiados como líneas `color.<papel>` (en su sitio o
al final) y quita las de los papeles devueltos al tema; el resto de
`mtoprc` queda como estaba. El tema de la lista se aplica ahora con
`Enter`, no al pasar por encima.

Con ratón: clic en una pestaña, en una fila (en Columns, clic en `[ ]`
muestra u oculta; en General, clic alterna) o en un panel de la derecha
(lo elige en el esquema); la rueda mueve la selección.

En la consola de Linux, `Alt+←`/`Alt+→` cambian de consola virtual y no
llegan a mtop: ahí se usa `+`/`-` sobre la división en la pestaña Layout.

### Ratón

Con el ratón activo (protocolo SGR 1006, `\e[?1000h\e[?1006h`):

- clic en una fila: la selecciona; doble clic (< 400 ms, misma fila):
  abre el detalle del proceso;
- rueda: desplaza 3 filas el panel que hay debajo del puntero (también el
  detalle);
- clic en un panel: le da el foco;
- clic en una cabecera de columna: ordena por ella; otro clic invierte;
- clic en la columna de marcas (borde izquierdo de la lista, cuando se
  ve): marca o desmarca esa fila;
- clic en un bloque del panel `watch`: selecciona ese proceso en la lista;
- clic en una regla del panel `guard`: la elige; la rueda sobre ese panel
  desplaza el registro;
- clic en un elemento de un menú lo elige y fuera del menú lo cierra;
  clic en un atajo de la barra inferior lo ejecuta;
- **arrastrar un borde** redimensiona: la columna que separa dos paneles
  uno al lado del otro, o la fila de título del panel de abajo en una
  división vertical (el clic también le da el foco). Mientras se arrastra,
  y solo entonces, se piden los movimientos con el botón pulsado
  (`\e[?1002h`); al soltar se apagan. Si la terminal no los manda, el
  borde salta al punto donde se suelta. Las franjas `guard:auto` no se
  arrastran (se ajustan solas).

Con el ratón activo, `Shift` + arrastrar sigue seleccionando texto en la
mayoría de terminales.

Cuándo se activa: `mouse = off` o `--no-mouse` lo desactivan; `mouse = on`
lo fuerza (salvo con `TERM=dumb`); con `auto` (por defecto) solo se activa
si `TERM` empieza por `xterm`, `screen`, `tmux`, `rxvt`, `alacritty`,
`foot`, `kitty`, `wezterm`, `st-` (o es `st`), `contour`, `konsole`,
`gnome`, `vte`, `iterm`, `mintty` o `putty`. En la consola de Linux
(`linux`), `vt100`/`vt102`, `dumb` o una `TERM` desconocida no se activa:
todo se hace con el teclado. Al salir por cualquier camino (`q`, `Ctrl-Z`,
señales, fallos) se envía `\e[?1006l\e[?1002l\e[?1000l`.

## Columnas

`--columns` (o `columns` en la configuración) elige y ordena las columnas,
separadas por espacios o comas:

| id | Título | Qué es |
|---|---|---|
| `pid` | `PID` | identificador del proceso |
| `user` | `USER` | dueño (uid real) |
| `pri` / `ni` | `PR` / `NI` | prioridad y nice (valores del kernel) |
| `virt` | `VIRT` | memoria virtual (VSZ) |
| `res` | `RES` | memoria residente |
| `shr` | `SHR` | memoria compartida; **obliga a leer `/proc/<pid>/statm`** |
| `state` | `S` | estado (`R` corriendo, `S` durmiendo, `D` esperando I/O, `T` parado, `Z` zombi) |
| `cpu` | `%CPU` | uso de CPU desde el último refresco; **100% = un núcleo saturado** |
| `mem` | `%MEM` | `RES / MemTotal` |
| `time` | `TIME+` | tiempo de CPU acumulado (user + system) |
| `threads` | `THR` | número de hilos del proceso |
| `tgid` | `TGID` | proceso dueño del hilo; coincide con PID en modo proceso |
| `io_r` / `io_w` | `IO_R/s` / `IO_W/s` | bytes leídos/escritos por segundo; lee `io`, primera muestra o sin permiso: `-` |
| `net_rx` / `net_tx` | `RX/s` / `TX/s` | bytes TCP por segundo leídos/confirmados por los sockets del proceso; solo TCP, primera muestra de cada socket: línea base |
| `fds` | `FDS` | descriptores abiertos; recorre `fd` solo si se pide |
| `pss` / `swap` | `PSS` / `SWAP` | memoria proporcional y swap; lee `smaps_rollup` o suma `smaps`, desconocido: `-` |
| `gpu` | `%GPU` | uso del motor DRM más ocupado del proceso desde la muestra anterior; lee `fdinfo`, desconocido: `-` |
| `gpu_mem` | `GPUMEM` | memoria DRM residente del proceso (`drm-resident-*`), desconocido: `-` |
| `cgroup` | `CGROUP` | últimos dos componentes de la ruta del cgroup, con caché por PID y `starttime` |
| `command` | `COMMAND` | nombre del proceso; ocupa el ancho que sobra |

`gpu` es el motor DRM más ocupado desde la muestra anterior (amdgpu, i915,
xe, nouveau y nvidia-open lo publican en `fdinfo`) y `gpu_mem` su memoria
residente. Se refrescan cada par de segundos porque recorrer los
descriptores no es gratis.

Por defecto: `pid user pri ni virt res state cpu mem time command`. Sin
`shr` no se abre `statm`, y un frame cuesta unos 4-5 ms en lugar de 7-8.
Cuando el panel se estrecha se ocultan columnas por prioridad (primero
`pri`, `ni`, `shr`, `virt`, `time`...); `command` y `pid` se quedan
siempre. Se puede ordenar por cualquier columna; los números empiezan de
mayor a menor y el texto en orden alfabético.

`net_rx` y `net_tx` (`RX/s`, `TX/s`) suman los bytes TCP que los sockets
del proceso han leído y confirmado desde el refresco anterior. Se obtienen
de un volcado NETLINK_SOCK_DIAG más los inodos de `/proc/<pid>/fd`; ese
recorrido de descriptores se hace como mucho cada dos segundos, así que un
socket recién abierto puede aparecer en el siguiente. Solo se cuenta TCP
(nada de UDP ni QUIC), un socket compartido por varios procesos se apunta
al PID más bajo y los procesos de otros usuarios necesitan root: sus
enlaces `fd` no se pueden leer y el valor queda desconocido. La primera
muestra de un socket solo fija la línea base, para que una conexión larga
no salga como un pico con toda su historia.

## Paneles y distribución

La pantalla es un árbol de divisiones (`--layout`, o `layout` en la
configuración):

```
node  := split | panel
split := ("vsplit" | "hsplit") "(" size "," node "," node ")"
size  := N% | N | auto
panel := header | cpu | mem | topmem [":watch"] | procs | watch
       | guard [":auto"] | detail | disk | net | psi | temp | cgroups
       | graph [":" métrica] | gpu
```

Tres paneles llevan argumento, pegado con dos puntos. `graph` lleva la
métrica cuyo historial dibuja (`graph:cpu`, `graph:net.rx`); `graph` a secas
es `graph:cpu`. `topmem:watch` es un `topmem` que pasa a `watch` mientras
haya procesos vigilados, y `guard:auto`, como segundo hijo de un `vsplit`,
es una franja que solo aparece mientras hay reglas (el tamaño de esa
división se ignora); en otro sitio es un `guard` normal. Son el hueco y la
franja de la distribución por defecto, escritos en la gramática para que
una distribución editada en la pantalla de configuración y guardada los
conserve.
Las métricas son `cpu` (CPU total, %), `mem` y `swap` (% usado), `load`
(carga a 1 minuto), `net.rx` y `net.tx` (bytes/s de todas las interfaces
salvo `lo`), `disk.rd` y `disk.wr` (bytes/s de todos los discos),
`psi.cpu`, `psi.mem` y `psi.io` (presión *some* avg10, %), `temp` (el
sensor más caliente, °C) y `gpu` (`graph:gpu`, la GPU con más ocupación
entre las que publican ese porcentaje, %). Una
métrica desconocida es un error de sintaxis que señala dónde está y lista
las válidas.

La expresión entera puede ser también el nombre de una **distribución
predefinida**: `default` (la integrada), `server` o `laptop`
(`mtop --layout server`, o `layout = laptop` en `mtoprc`).

`vsplit` apila sus dos hijos (arriba y abajo) y `hsplit` los pone uno al
lado del otro, separados por una columna. El tamaño es el del **primer**
hijo: un porcentaje del espacio, un número fijo de filas o columnas, o
`auto`, el tamaño cómodo del primer hijo (como mucho la mitad; en un
`hsplit`, `auto` es 50 %). La distribución por defecto es:

```
vsplit(auto, header, vsplit(auto, hsplit(50%, cpu, topmem:watch), vsplit(70%, procs, guard:auto)))
```

(La franja `guard` de abajo no ocupa nada mientras no haya reglas; ver más
abajo).

| Panel | Qué muestra | Mínimo (ancho×alto) |
|---|---|---|
| `header` | hora, uptime, carga, tareas, memoria y swap en una línea (con 2 filas, también el reparto de CPU) | 20×1 |
| `cpu` | barra media y una barra con % por núcleo, en 1–4 columnas según el ancho y el número de núcleos | 16×2 |
| `mem` | barras de RAM (usada + caché) y swap | 20×3 |
| `topmem` | los procesos con más RSS, con barras relativas al mayor | 16×2 |
| `procs` | la lista de procesos (o el árbol) | 30×3 |
| `watch` | los procesos vigilados: nombre, PID, estado (`alive` o `exited at HH:MM:SS`) y sparklines de CPU, RSS, hilos y descriptores con el último valor | 20×2 |
| `guard` | las reglas del vigilante: estado, procesos que casan, peor valor y texto; debajo, el registro de acciones | 30×2 |
| `detail` | el detalle del proceso abierto con `Enter` (ver más abajo) | 20×3 |
| `disk` | una fila por disco: lectura/s, escritura/s, IOPS y barra de % de uso | 20×2 |
| `net` | una fila por interfaz: estado (`up`/`down`), rx/s y tx/s con barras a la misma escala; `lo` en gris y al final | 20×2 |
| `psi` | presión de CPU, memoria e I/O: barra de *some* avg10 y las medias de 60 s y 300 s; *full* donde existe | 20×2 |
| `temp` | una fila por sensor (chip y etiqueta) con barra y valor coloreado según sus umbrales | 16×2 |
| `cgroups` | tabla de cgroups con procesos, %CPU y RSS sumados, en el orden que da la parte de datos | 24×2 |
| `graph` | historial de una métrica ocupando todo el panel (ver arriba) | 12×3 |
| `gpu` | (1.1) un bloque por tarjeta: nombre y driver, barra de ocupación, VRAM, reloj, temperatura y potencia; debajo, los procesos que más GPU usan | 20×2 |

Con la distribución por defecto (o cualquier `topmem:watch`), el hueco de `topmem` muestra `watch`
mientras la lista de vigilados no esté vacía (al arrancar con `-p` o
`--watch-name`, o al pulsar `w`) y vuelve a `topmem` cuando se vacía. Es un
solo panel que cambia de tipo, así que la lista conserva selección y foco.
Una distribución propia sin `watch` funciona igual: `w` marca la fila como
vigilada y un aviso recuerda que hace falta el panel para ver el historial.

La distribución por defecto tiene además una **franja `guard`** (`guard:auto`) bajo la
lista de procesos. Sin reglas no tiene filas (la lista ocupa todo); en
cuanto hay alguna (en `mtoprc`, con `--rule`, con `R`/`a` o al reengancharse
a un vigilante con `g`) o una prueba lanzada con `mtop ... -- CMD`, aparece
con su altura cómoda (estado + una fila por regla + hasta 4 líneas de
registro), como mucho el 40 % de ese espacio y sin dejar la lista por debajo
de su mínimo. Si se vacía, se cierra y el foco vuelve a la lista. Como en el
hueco de `watch`, el panel existe desde el principio y conserva su estado.
Con una distribución propia sin `guard` las reglas funcionan igual: los
avisos salen en la línea de estado y un mensaje recuerda que hay que añadir
`guard` para verlas.

El panel `guard` tiene una fila de estado (`DRY RUN` en rojo o `acting`, el
intervalo de muestreo y, si se lanzó una prueba, `test <PID> running` o su
resumen al terminar), una fila por regla y el registro (lo más nuevo abajo).
Cada regla muestra su estado: `ARMED` (vigilando, condición falsa),
`PENDING 3.2s/5s` (condición cierta desde hace 3,2 s de los 5 s pedidos),
`FIRED x2` (actuó dos veces), `OFF` (apagada con `espacio`) o `IDLE`
(ningún proceso casa); después, cuántos procesos casan, el peor valor con
su unidad y su PID, y el texto de la regla recortado. Las columnas opcionales
solo ocupan lo que necesitan y desaparecen si el texto de la regla se
quedaría con menos de 28 columnas. La pantalla solo se redibuja tras un tick
del vigilante si cambia algo de lo que se ve.

**Detalle de un proceso** (`Enter`). Si la distribución tiene un panel
`detail`, `Enter` lo rellena y el foco se queda en la lista (para ir
cambiando de proceso con `↑`/`↓` + `Enter`; `Tab` lleva al detalle). Si no
lo tiene (la distribución por defecto, por ejemplo), el detalle ocupa el
sitio de la lista mientras está abierto: con la lista de al menos 140
columnas se pone **a su derecha**, en la mitad, con el separador alineado
con el de `cpu | topmem`; si es más estrecha, **la tapa entera**. A 80×24
partirla dejaría dos paneles de ~6 filas ilegibles, y a 160×45 hay sitio
para ver la lista y el detalle a la vez. En ambos casos el detalle se lleva
el foco; al cerrarlo (`Esc`, `q` o `Enter`) el foco vuelve a donde estaba y
la lista conserva selección, desplazamiento y filtro. Al redimensionar se
pasa de un modo a otro sin cerrar nada.

El contenido son secciones con encabezado y filas clave/valor:
**Summary** (nombre, PID, padre con su nombre, estado, usuario con
uid/gid reales y efectivos, prioridad y nice, hilos, hora de inicio y
antigüedad, %CPU y tiempo de usuario/sistema, cambios de contexto),
**Command** (la línea de comandos partida en varias filas, saneada como el
resto de la interfaz), **Paths** (`exe` y `cwd`; un `(deleted)` final sale en
rojo), **Memory** (RSS, picos, virtual, PSS, swap, anónima, ficheros y
compartida, con barras pequeñas respecto a la RAM, la swap o el RSS),
**I/O** (bytes leídos y escritos con su tasa, caracteres y llamadas al
sistema), **Files and cgroup** (descriptores abiertos, cgroup y
contenedor), **Threads** (tabla de TID, estado, %CPU, CPU y nombre, los más
ocupados primero, tantos como quepan en una pantalla, y el total) y
**Environment** (plegado; `e` lo despliega, valores largos recortados con
`…`). Con 100 columnas o más las secciones van en dos columnas (resumen,
comando, rutas y ficheros a la izquierda; memoria, I/O e hilos a la
derecha); más estrecho, una debajo de otra, y lo que no cabe se recorta con
`…` (`~` en ASCII). Todo lo que no se pudo leer sale como `-` o con el
motivo (`permission denied`; el entorno de otro usuario, `not readable
(another user)`), nunca con un valor viejo. Si el proceso termina, una
franja `process exited` lo avisa, el título dice `(exited)` y se queda lo
último que se leyó. El detalle se relee con el refresco normal (`z` lo
pausa también).

El panel `watch` se adapta a su tamaño: cuatro líneas de métricas por
proceso, dos líneas de dos métricas si es ancho (≥ 64 columnas), menos
métricas si falta alto y, al final, una línea por proceso con la CPU. Las
sparklines usan `▁▂▃▄▅▆▇█` (en ASCII ` .:-=+*#`); la CPU va de 0 al máximo
de la ventana (mínimo 5 %) y RSS, hilos y descriptores del mínimo al máximo,
para que una fuga lenta se note. Cuando un vigilado termina, la línea de
estado lo avisa y su bloque queda en gris hasta `Supr`. Con el foco en el
panel, `↑`/`↓` eligen bloque (y seleccionan el proceso en la lista) y `w`
deja de vigilar el elegido.

**Paneles del sistema** (fase 6). Cada uno se puede poner en cualquier
hueco y solo pide sus datos (`/proc/diskstats`, `/proc/net/dev`,
`/proc/pressure/*`, `/sys/class/hwmon` o los cgroups de cada proceso)
mientras se ve; una distribución sin ellos no lee nada de eso. Antes de
tener dos lecturas las tasas salen como `-` y el título dice `collecting…`;
sin datos se explica (`no disks`, `no interfaces`, `no sensors`,
`no cgroup data`, `PSI not available (kernel without CONFIG_PSI)`).

- `disk`, `net`, `temp` y `cgroups` son listas: con el foco, `↑`/`↓`,
  `RePág`/`AvPág`, `g`/`G` (o `Inicio`/`Fin`) y la rueda las desplazan, y
  cuando no caben todas las filas el título dice cuáles se ven (`3-8/12`).
  Las columnas menos importantes (IOPS, barras, estado del enlace, chip del
  sensor, número de procesos) desaparecen si falta ancho.
- `net` escala las barras de rx y tx al máximo reciente de todas las
  interfaces (sin `lo`), que baja poco a poco, para que una ráfaga se siga
  leyendo un rato. El título suma rx y tx sin `lo`.
- `temp` colorea por los umbrales `high` y `crit` del sensor; si no los
  tiene, usa 80 °C y 95 °C. La barra va de 0 a `crit`.
- `psi` usa colores propios (amarillo desde el 5 %, rojo desde el 25 %),
  porque un 5 % del tiempo bloqueado ya se nota. La fila *full* de CPU solo
  sale si es distinta de cero; con poca altura se quitan primero las filas
  *full* y después la cabecera.
- `cgroups` tiene fila seleccionada (sigue a su cgroup aunque cambie el
  orden). `Enter` o doble clic filtra la lista de procesos por ese cgroup y
  los que cuelgan de él; repetirlo sobre el mismo cgroup, o `Esc` en la
  lista, lo quita. Cuando el cgroup es de un contenedor de Docker o Podman,
  la fila muestra su nombre (`docker web-1`, `podman db`) en vez del id
  hash; los nombres de Docker necesitan acceso a `/var/run/docker.sock`.
- `gpu` (1.1) lee `/sys/class/drm`: por tarjeta, nombre y driver, barra de
  ocupación, VRAM usada/total con barra, reloj actual/máximo y, si el
  driver los da, temperatura y potencia. Un driver sin cifra de ocupación
  (i915, xe, nvidia propietario) dice `busy n/a (i915 has no sysfs
  figure)` en vez de dibujar una barra vacía; sin tarjetas dice `no GPU
  found in /sys/class/drm`. Debajo, si cabe, los procesos que más GPU
  usan con `GPU%` y `VRAM` (de `fdinfo`; solo los tuyos salvo como root),
  desplazables con las teclas de lista y la rueda. Solo pide `fdinfo`
  (`PROC_NEED_GPU`) mientras esa lista se ve; con poca altura pasa a una
  línea por tarjeta.
- `graph` dibuja una columna por muestra (lo nuevo a la derecha) rellena
  desde abajo con octavos de bloque `▁▂▃▄▅▆▇█` (en ASCII `#` y
  ` .:-=+*#` para la celda de arriba): con h filas hay 8·h niveles. El eje
  izquierdo marca la escala arriba, la mitad y 0; `cpu`, `mem` y `swap` van
  siempre de 0 a 100 %, el resto se ajusta al máximo visible redondeado
  (1, 2 o 5 por potencia de diez; en bytes/s, en la unidad que se muestra).
  Las métricas en % van de verde a rojo según la altura. El título lleva la
  métrica y el valor actual. Con el foco, `[`/`]` o `←`/`→` cambian de
  métrica.

Ejemplos de distribuciones (también como `--layout server` y
`--layout laptop`):

```
# server: CPU con su historial, red y discos arriba, procesos abajo
vsplit(auto, header, vsplit(40%, hsplit(50%, vsplit(50%, cpu, graph:cpu), vsplit(50%, net, disk)), procs))

# laptop: memoria y CPU a la izquierda, temperaturas y presión a la derecha
vsplit(auto, header, vsplit(40%, hsplit(50%, vsplit(auto, mem, cpu), vsplit(50%, temp, psi)), procs))

# todos los paneles nuevos (mejor desde 160×45)
vsplit(auto, header, vsplit(60%, hsplit(50%, vsplit(50%, graph:net.rx, vsplit(50%, psi, temp)), vsplit(50%, net, vsplit(50%, disk, cgroups))), procs))
```

A 80×24, `server` deja 8 filas arriba (en una máquina de 16 núcleos la CPU
muestra 6 y la gráfica tiene 3 filas) y 14 para la lista; a 160×45, 17 y
26.

Los mínimos incluyen la fila de título. Si un panel no llega a su mínimo
se pliega a su título; por debajo de 40×10 se muestra
`terminal too small`. Un error de sintaxis se explica con la columna y sale
con código 2 antes de tocar la pantalla:

```
$ mtop --layout 'vsplit(40% hsplit(50%, cpu, topmem), procs)'
mtop: layout: expected ',' at column 12
  vsplit(40% hsplit(50%, cpu, topmem), procs)
             ^
```

El panel con foco tiene el título resaltado y recibe las teclas; la última
fila es la línea de estado (atajos, mensajes y confirmaciones).

## Terminales y casos límite

- **Tamaño**: por debajo de 40×10 solo se ve `terminal too small` y el
  tamaño actual (lo que quepa, hasta 1×1). Por debajo de 80 columnas las
  columnas se ocultan por prioridad (primero `PR`, `NI`, `VIRT`, `TIME+`...)
  y `COMMAND` conserva al menos 12 celdas; `PID`, `%CPU` y `%MEM` se
  quedan hasta las 40 columnas.
- **Cabecera**: `tasks 312, 1840 thr; 2 running` separa procesos e hilos
  (con `-H` también); si no cabe, se acorta hasta dejar solo los procesos.
  En batch con `-H` la línea pasa a llamarse `Threads:`, como en `top -H`.
- **`/proc` restringido**: con `hidepid` la cabecera avisa
  `(/proc hidepid: only your processes are visible)` (o `(hidepid)` si no
  cabe) y sin `/proc/stat` o `meminfo`, `(system stats unavailable)`. Los
  procesos que se ven pero no se pueden leer se cuentan como `N unreadable`
  en la cabecera. En batch salen como líneas `Note:` tras la de swap.
- **Conexiones lentas**: después del primer frame solo se envían los tramos
  de celdas que cambian, con el SGR mínimo. A 120×40 un frame sin cambios
  (salvo el reloj) son unos 50 bytes; con 16 núcleos y ~500 procesos
  moviéndose, unos 4 KB en 24 bits (2 KB a 16 colores) frente a ~10 KB de
  un frame completo.
- **Consola de Linux sin UTF-8** (`TERM=linux`, `LANG=C`): glifos ASCII,
  16 colores aunque `COLORTERM` diga otra cosa, y sin ratón. Los nombres
  con caracteres no ASCII se muestran con `?`.
- **GNU screen** (`screen`, `screen-256color`): 16 o 256 colores (screen 4
  no pasa los de 24 bits) y ratón SGR.

## Colores y glifos

- **Glifos**: UTF-8 (cajas `─│┬┴` y barras con resolución de 1/8,
  `▏▎▍▌▋▊▉█`) si la primera variable no vacía de `LC_ALL`, `LC_CTYPE` y
  `LANG` habla de UTF-8; si no, ASCII (`-|+` y barras `[###|  ]`).
  `--ascii` lo fuerza.
- **Nivel de color**: `NO_COLOR` o `TERM=dumb` → sin color (negrita e
  inverso); `TERM=linux` → 16 aunque haya `COLORTERM`;
  `COLORTERM=truecolor|24bit` → 24 bits (salvo con `TERM=screen*`: GNU
  screen 4 no los pasa); `TERM=*-256color` → 256;
  terminales conocidas (`xterm`, `linux`, `screen`, `tmux`...) → 16; el
  resto (`vt100`...) → 8. `--colors` lo fuerza.
- **Tema**: los paneles piden colores por papel (`cpu_high`, `selection`,
  `border`...). Hay tres temas integrados, `theme = dark` (el de siempre),
  `light` (para terminales de fondo claro: texto oscuro y tonos más
  oscuros; a 16/8 colores el texto gris va a negro en vez de a blanco) y
  `high-contrast` (colores puros, negrita y barras de selección sólidas,
  para fondo oscuro). Se elige también en la pestaña Colors de `S`. Todos
  están definidos en 24 bits y se cuantizan al nivel disponible: a 256 por el color más cercano del cubo o la rampa de
  grises, a 16/8 por tono (la distancia RGB pura manda los colores suaves a
  blanco). Las barras de CPU llevan un degradado verde → amarillo → rojo
  en 24 bits y 256 colores; con 16/8 se colorean por umbral. El degradado
  usa los colores `cpu_low`, `cpu_mid` y `cpu_high` del tema.
- **Cambiar un color**: `color.<papel> = <spec>` en `mtoprc`, encima de
  cualquier tema. `<spec>` es `FG [on BG] [bold] [dim] [reverse]`, donde FG
  y BG son `#rrggbb` o `default` (el color de la terminal); `default` solo
  deja los colores de la terminal sin atributos. Los atributos que se den
  sustituyen también a los que se usan sin color. Un papel desconocido o un
  valor mal escrito es un error al arrancar (código 2) que lista los
  papeles. Ejemplo: `color.cpu_high = #ff5555 bold`,
  `color.selection = #000000 on #ffd75f`. También se editan desde la
  pestaña Colors de `S` (ver «Editor de colores»).

  Papeles: `default`, `dim`, `label`, `value`, `border`, `border_focus`,
  `title`, `title_focus`, `col_header`, `col_sorted`, `selection`,
  `selection_dim`, `status`, `status_key`, `alert`, `cpu_low`, `cpu_mid`,
  `cpu_high`, `mem_used`, `mem_cache`, `swap`, `bar_track`, `state_run`,
  `state_bad`, `state_stop`, `mark`, `watched`, `tree`, `guard_armed`,
  `guard_pending`, `guard_fired`, `rx`, `tx`, `graph`, `link_up` y
  `link_down`.

## Cómo funciona

Cada frame se lee esto:

| Fichero | Para qué |
|---|---|
| `/proc/stat` | jiffies de CPU (user, nice, system, idle, iowait, irq, softirq, steal) |
| `/proc/meminfo` | `MemTotal`, `MemFree`, `MemAvailable`, `Buffers`, `Cached`, `SReclaimable`, `Swap*` |
| `/proc/loadavg` | los tres load averages |
| `/proc/uptime` | segundos desde el arranque |
| `/proc/<pid>/stat` | estado, `ppid`, `flags` (hilo del kernel), nice, prioridad, ticks de CPU, `starttime`, `vsize`, `rss` |
| `/proc/<pid>/statm` | páginas `size` / `resident` / `shared`, **solo si el colector pide SHR** |
| `/proc/<pid>/status` | la línea `Uid:`, **solo con una raíz falsa** (`--proc-root`) |
| `/proc/<pid>/cmdline` | la línea de comandos completa, **solo si la UI la pide** (columna `cmdline` o filtro) |

La lista de PIDs sale de recorrer el directorio de la raíz con `getdents64` y
quedarse con los nombres numéricos. `ppid` (campo 4) y `flags` (campo 9) se
parsean de la misma línea de `stat` que el resto, sin ninguna lectura extra;
`PF_KTHREAD` (0x00200000) se publica como `PROC_F_KTHREAD` para que la UI
pueda ocultar los hilos del kernel.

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
(`PROC_NEED_SHR`, con `PROC_NEED_IO` reservado para fases futuras). `VIRT` y
`RES` ya vienen de `stat`; `statm` solo aporta `SHR`. La UI calcula las flags
a partir de las columnas visibles y `main` se las pasa a
`snapshot_refresh_ex()`: la vista por defecto no muestra `SHR` y no lee
`statm`. `--bench` mide los dos casos.

La línea de comandos no viaja en `proc_t` ni se lee en cada frame: `cmdline.c`
la guarda en una caché por `(pid, starttime)` con una tabla hash abierta,
1024 entradas como máximo y dos arenas estáticas que se compactan en
`cmdline_gc()` (una vez por frame, con la lista de procesos de ese frame).
Cada lectura es un único `openat()` + `read()` a través del descriptor de la
raíz, así que funciona igual con `--proc-root`. Los NUL se convierten en
espacios, los caracteres de control en `?`, se quitan los separadores finales
y el texto se corta a 1 KiB en un límite de carácter UTF-8 añadiendo `...`.
Un fichero vacío o ilegible (hilos del kernel, zombis, sin permiso) da `NULL`
y la UI vuelve a `comm`. En régimen estable cada fila visible es solo una
consulta a la tabla: sin `malloc`, sin `openat()` y sin crecer.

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
- Los paneles dibujan en una rejilla de celdas (`canvas.c`). Al emitir, cada
  fila se serializa y se compara un hash de 64 bits de sus bytes con el del
  frame anterior: solo se escriben las filas que cambian, y el frame entero
  va en un único `write()` dentro de una actualización sincronizada
  (`\x1b[?2026h` … `\x1b[?2026l`; las terminales que no la conocen la
  ignoran). Tras un cambio de tamaño, una reanudación o `Ctrl-L` se reescribe
  todo. El texto se recorta por columnas visibles sin partir caracteres
  UTF‑8; los bytes de control de un nombre de proceso se muestran como `?`
  y en modo ASCII también cualquier carácter no ASCII.
- La salida batch es texto plano sin escapes: el resumen tipo `top` y la
  tabla con las columnas configuradas (por defecto sin `SHR`), sin recortar.
  Aplica el usuario (`user`), la línea de comandos (`cmdline`) y la
  ocultación de hilos del kernel (`hide_kthreads`) de la configuración; el
  resumen sigue contando todas las tareas. El filtro de texto `/` es solo
  interactivo.
- La entrada se lee con un búfer: una ráfaga (texto pegado, la rueda del
  ratón) se procesa entera y se dibuja una vez. Un `Esc` aislado se
  distingue del inicio de una secuencia esperando 50 ms al siguiente byte;
  una secuencia ya empezada espera hasta 100 ms por byte, y las
  desconocidas o malformadas se descartan sin bloquear. Si una secuencia
  llega partida con más pausa, su resto se descarta (no se convierte en
  teclas). Se entienden las
  teclas de función de xterm (`ESC O P`, `ESC [ 21 ~`), VT220
  (`ESC [ 11 ~`) y la consola de Linux (`ESC [ [ A`).
- La línea de comandos (`c`) solo se pide (`cmdline_get()`) para las filas
  visibles; para todas, solo si además hay un filtro de texto. La caché se
  limpia una vez por frame (`cmdline_gc()`) tras recolectar. El filtro usa
  una tabla KMP precalculada, así que cada cadena se recorre una vez.

## Limitaciones

- Los datos de GPU salen solo de sysfs y `/proc/<pid>/fdinfo`, nunca de una
  biblioteca del fabricante. El driver propietario de NVIDIA no expone casi
  nada (solo nombre y driver); las columnas `gpu`/`gpu_mem` por proceso
  funcionan con amdgpu, i915, xe, nouveau y nvidia-open. i915 y xe no
  publican un porcentaje de ocupación global, así que el grafo `gpu` queda
  vacío en ellos aunque las columnas por proceso sí funcionen.
- Con miles de procesos el coste dominante son las lecturas de
  `/proc/<pid>/{stat,statm,status}` (unos 75 ms por frame con 5000 procesos
  y la columna SHR, 46 ms sin ella); la búsqueda de la foto anterior ya es
  logarítmica.
- No hay editor de colores por papel en la interfaz: las líneas `color.*`
  se escriben a mano en `mtoprc`.
- Con `hidepid` solo se ven los procesos propios, y `-p` con un PID ajeno
  falla.

## Vigilante

El vigilante aplica reglas temporales a pruebas y procesos. Empieza con
`--dry-run` para ver qué acciones se tomarían. Cada regla ocupa una línea y
se puede repetir en la configuración (`rule = ...`) o con `--rule`:

```text
<selector> <métrica> <operador> <umbral> [for <duración>] -> <acción>
```

```sh
mtop --guard --dry-run --ttl 30 \
  --rule 'name:stress rss > 2G for 5s -> term, kill after 3s'
mtop --guard --ttl 60 --guard-interval 0.1 \
  --rule 'children-of:4321 rss > 256M for 500ms -> term'
mtop --guard --rule 'name:^mi_prueba$ cpu > 200% for 5s -> stop' -- ./mi_prueba
mtop --guard --rule 'system memavail < 300M for 2s -> term largest rss of user:1000' --ttl 30
```

| Elemento | Valores |
|---|---|
| Selector | `pid:N`, `name:STR`, `user:NOMBRE` o UID, `children-of:N`, `cgroup:RUTA` (procesos en esa ruta o debajo, como el filtro de cgroup), `system` |
| Métrica de proceso | `cpu`, `rss`, `mem`, `threads`, `fds`, `io`, `net` (TCP rx + tx, bytes/s; desconocido si no se puede leer) |
| Métrica global (`system`) | `memavail`, `swap` usado, `psi` de memoria (`some avg10`), `psi.cpu`, `psi.mem` (alias de `psi`), `psi.io` y los disparadores `stall.*` |
| Operador | `>`, `<`, `>=`, `<=` |
| Umbral | Número; `K`, `M`, `G`, `T` son potencias de 1024; `io` y `net` aceptan `/s` |
| Porcentaje | `cpu` (100 % = un núcleo), `mem` (% RAM); en `rss`/`memavail`, `%` de MemTotal; en `swap`, `%` de SwapTotal |
| Duración | `5s`, `500ms`, `1m`; sin `for`, se evalúa desde la primera muestra válida |
| Acción | `notify`, `stop`, `cont`, `term`, `kill`, `term, kill after 3s`, `exec "comando"`, `snapshot` (ver [Capturas de incidentes](#capturas-de-incidentes)) |
| Destino global | Para señales: `kill`, `term` o `stop` seguido de `largest rss` o `largest cpu`, y opcionalmente `of user:NOMBRE` |

`name:` busca una subcadena de `comm`, sin distinguir mayúsculas; admite
`^` al principio y `$` al final para anclarla. `children-of:` incluye todos
los descendientes actuales y los redescubre en cada tick. Nombre y usuario
redescubren nuevos procesos como máximo cada segundo, mientras que los
conocidos se muestrean al intervalo del vigilante (250 ms por defecto,
configurable entre 0,05 y 60 s). CPU, I/O y `net` necesitan una muestra anterior
propia. Sin acceso a una métrica, la regla no actúa sobre ese proceso: `net`
vale `-1` (por ejemplo, sockets de otro usuario sin raíz, sin netlink o con
una raíz de pruebas) y nunca cumple la condición.

Los disparadores de atasco son reglas `system` con una sintaxis distinta:

```text
system stall.mem > 150ms [in 1s] -> kill largest rss
```

`stall.cpu`, `stall.mem`, `stall.io` y las variantes `.full`
(`stall.mem.full`, `stall.io.full`) usan tiempo de atasco en `ms` o `us`; la
ventana tras `in` va de 500 ms a 10 s (1 s por defecto), solo se acepta `>` y
no se usa `for`. mtop registra un disparador PSI del kernel para reaccionar
dentro de la ventana; si el kernel lo rechaza (sin PSI, sin disparadores para
usuarios sin privilegios, una ventana que no sea múltiplo de 2 s o una raíz
`--proc-root` que no sea procfs), muestrea el contador `total=` en cada tick
con el mismo umbral y ventana y escribe una línea informativa. La regla se
rearma tras una ventana completa por debajo del umbral.

La condición debe cumplirse en **todas** las muestras durante la duración
indicada: una muestra falsa reinicia la espera. Una regla de proceso solo
actúa una vez por `(pid, starttime)`; una global se rearma después de pasar
una duración completa en falso. TERM→KILL solo escala contra la misma
identidad. `exec` usa `/bin/sh -c`, con `MTOP_PID`, `MTOP_RULE` y `MTOP_VALUE`
en el entorno, y como máximo un comando activo por regla. Sus descriptores
apuntan a `/dev/null` para no interferir con el terminal.

Las salvaguardas excluyen siempre de las señales a PID 1, mtop y sus
antecesores, y los hilos del kernel. Se comprueba `starttime` de nuevo justo
antes de enviar cada señal. `--dry-run` registra `would term ...` y no envía
señales ni ejecuta comandos; tampoco puede producir un escalado real más
tarde. Desactivar una regla cancela su escalado pendiente.

`--guard-log FICHERO` escribe además el registro del vigilante como JSON por
líneas (`-` es la salida estándar). Cada línea tiene la forma

```
{"time":1720000000.123,"rule":"...","event":"pending|fired|would_fire|rearmed|error|child_exit|info","action":"term"|null,"pid":123|null,"comm":"..."|null,"value":1234|null,"unit":"B","message":"HH:MM:SS ..."}
```

y se vacía (`fflush`) después de cada línea. `pending` avisa de que la
condición acaba de empezar a cumplirse; `fired` y `would_fire` acompañan a
una acción (o a la que se habría tomado con `--dry-run`); `rearmed` indica
que una regla global ha vuelto a armarse; `error` recoge fallos de señal o de
`exec`; `child_exit` es el resumen del comando lanzado; `info` agrupa el resto.
Si el vigilante se desprende a segundo plano con un registro JSON activo, el
proceso hijo escribe el mismo formato en `<fichero de estado>.jsonl` dentro de
su directorio privado. Ese `.jsonl` **se conserva** al terminar el vigilante,
para poder leerlo después; el fichero de estado sí se borra.

Con `-- CMD argumentos`, el comando tiene grupo propio, entrada desde
`/dev/null` y salida en `$XDG_RUNTIME_DIR/mtop/PID.log` (o
`/tmp/mtop-$UID/PID.log`). Al terminar se informa de su estado y sus picos
muestreados de RSS/CPU. `--guard` ejecuta sin interfaz y devuelve el estado
del comando. Sin hijo, termina cuando desaparecen todas las identidades
que sus reglas llegaron a observar, o al vencer `--ttl` (3600 s por defecto,
entre 1 s y 7 días). Si ninguna coincidió, espera al TTL. SIGINT/SIGTERM
devuelven 130/143. El vencimiento del TTL detiene el vigilante y deja vivo
al comando si aún sigue ejecutándose.

Las reglas se pueden dejar temporalmente en segundo plano desde la UI.
El estado y las últimas 200 líneas se guardan en el mismo directorio privado;
se rechaza un directorio ajeno o escribible por grupo/otros. El proceso
termina por TTL o al desaparecer sus coincidencias. Los estados remotos se
verifican por PID, `starttime` y ejecutable antes de cualquier parada:

```sh
mtop --guard-list
mtop --guard-stop 12345
```

El reenganche restaura las reglas y `dry-run`, con una histéresis nueva.
No se permite desprender mientras siga vivo un comando lanzado por mtop.
El vigilante está pensado para pruebas puntuales. Para un **límite duro**
de memoria, utiliza el cgroup del kernel, por ejemplo:

```sh
systemd-run --scope -p MemoryMax=2G ./mi_prueba
```

## Estructura

El código está partido en módulos con una frontera clara entre recolección de
datos y dibujo:

| Fichero | Responsabilidad |
|---|---|
| `src/util.c/.h` | utilidades comunes: `mono()`, `slurp()`, `is_all_digits()`, la caché de usuarios (`user_of()`, `user_lookup()` para resolver `config_t.user`) y las constantes del sistema (`sysconst_init()` / `sysconst()`: HZ, tamaño de página y número de CPUs). También `proc_path()`, el único sitio que construye rutas de `/proc`. |
| `src/config.c/.h` | `config_t`, valores por defecto, parser de `mtoprc` (`clave = valor`, comillas y escapes, errores `fichero:línea`), validación de claves, `config_dir()`, `config_path()` y guardado atómico con `config_write_keys()`. |
| `src/profile.c/.h` | perfiles guardados: validación de nombres, listado ordenado, carga en capas (integrada → `mtoprc` → perfil), guardado y borrado; el perfil activo queda disponible para la interfaz con `profile_active()`. |
| `src/sysinfo.c/.h` | `/proc/stat`, `/proc/meminfo`, `/proc/loadavg` y `/proc/uptime`, más los deltas globales de CPU. Entrega también las muestras `cpuN` de la misma lectura de `stat`. |
| `src/proc.c/.h` | `proc_t`, lectura de `/proc/<pid>/{stat,statm,status}`, `ppid`, `flags`/`PROC_F_KTHREAD`, `nthreads` y `starttime` del mismo `stat`, `prev_t`, cálculo de `%CPU` y `%MEM`, comprobación de `starttime` para señales y renice (`proc_signal_checked()`, `proc_renice_checked()`), recuento de descriptores (`proc_count_fds()`) y ordenación (`cmp_proc` con el criterio explícito). |
| `src/cmdline.c/.h` | línea de comandos completa (`/proc/<pid>/cmdline`) con caché acotada por `(pid, starttime)`, tabla hash abierta, arena compactable y `cmdline_gc()` una vez por frame. |
| `src/snapshot.c/.h` | `snapshot_t`, la foto de un frame, y `snapshot_refresh()`: junta todo lo anterior, limpia la caché de cmdlines, calcula el delta por núcleo y ordena. El estado previo vive aquí, nunca en la UI. |
| `src/term.c/.h` | terminal: modo crudo, pantalla alternativa, restauración, tamaño (`TIOCGWINSZ`), decodificación de teclas y ratón con búfer de entrada, activación del ratón y manejadores de señal. |
| `src/ui.c/.h` | orquesta el dibujo: configuración, foco, barra inferior, línea de filtro, menús, ayuda, despacho de teclas y ratón, salida batch y el búfer del frame. Solo lee el snapshot. |
| `src/ui_*.c`, `src/ui_internal.h` | el resto de la UI, partido por temas: salida batch (`ui_batch`), ayudas de dibujo y barra inferior (`ui_draw`), menús (`ui_menu`), ayuda (`ui_help`), diálogos y ticks del guard (`ui_guard`), detalle del proceso (`ui_detail`), edición de línea y filtro (`ui_edit`), ratón (`ui_mouse`), guardado y perfiles (`ui_save`). `ui_internal.h` declara solo lo que comparten. |
| `src/keys.c/.h` | la tabla única del mapa de teclas (contexto, teclas, acción, ayuda y etiqueta en la barra). |
| `src/setup.c/.h` | la pantalla de configuración (`S`, `F2`): pestañas Layout, Columns, Colors y General sobre la distribución en vivo. |
| `src/marks.c/.h` | procesos marcados con `espacio`, por `(pid, starttime)`, en una tabla fija; se purgan tras cada recolección. |
| `src/panel_watch.c` | el panel `watch`: bloques con sparklines de los vigilados. |
| `src/panel_detail.c` | el panel `detail`: secciones del proceso abierto con `Enter` (a partir de `procinfo.h`), desplazamiento, entorno plegable y acciones sobre ese proceso. |
| `src/panel_guard.c` | el panel `guard`: estado, reglas con su insignia y el registro del vigilante; su firma (`guard_panel_signature()`) evita redibujar si nada cambia. |
| `src/view.c/.h` | la vista filtrada de la lista (texto, usuario, hilos del kernel, línea de comandos, solo vigilados) como array de índices sobre la foto; la usan el panel de procesos y la salida batch. |
| `src/tree.c/.h` | orden en profundidad sobre la vista para la vista de árbol: raíces cuando falta el padre (o `ppid` 0), orden de hermanos de la vista, plegado por `(pid, starttime)`, profundidad, marca de último hijo y bits de continuación. Sin acceso a `/proc`. |
| `src/guard.c/.h`, `src/guard_rule.c`, `src/guard_bg.c` | vigilante de reglas: parser, muestras propias, histéresis, señales con protecciones, ejecución de pruebas, modo sin interfaz, desprendido temporal y estados remotos. `guard_internal.h` es privado. |
| `src/watch.c/.h` | lista fija de procesos vigilados, identificados por `(pid, starttime)`, con historial circular de CPU, RSS, hilos y descriptores, detección de muerte con aviso, regla por nombre y lista de ignorados. |
| `src/sigtab.c/.h` | tabla de señales en orden de menú con nombre y descripción, y `sig_from_name()` para aceptar `TERM`, `SIGTERM`, `term` o un número. |
| `src/layout.c/.h` | parser de la distribución y cálculo de rectángulos; dibuja separadores y títulos. Desde la fase 7 también la escribe de vuelta (`layout_to_string()`), la edita (partir, cambiar, quitar, intercambiar, cargar una predefinida) y la redimensiona (`+`/`-`, `Alt+flechas`, arrastrar bordes). |
| `src/panel.h`, `src/panel*.c` | interfaz común de panel (`needs`, `pref_h`, `draw`, `key`...) y los paneles `header`, `cpu`, `mem`, `topmem` y `procs`. |
| `src/panel_stats.c`, `src/panel_graph.c` | paneles de la fase 6: `disk`, `net`, `psi`, `temp` y `cgroups`; `graph` (historial de una métrica). |
| `src/procinfo.c/.h`, `src/procdata.h` | detalle de un proceso con tasas de E/S y CPU por hilo, memoria proporcional, cgroup/contenedor y entorno limitado al uid real del usuario; lectores privados compartidos con el recolector. |
| `src/cgroup.c` | caché de cgroups por `(pid, starttime)`, hash y arenas fijas, sin asignaciones por refresco. |
| `src/sysstats.c/.h` | fuentes de sistema de la fase 6: `/proc/diskstats`, `/proc/net/dev`, `/proc/pressure/*`, `/sys/class/hwmon` y sumas por cgroup. Solo lee lo que piden los paneles (`SYS_NEED_*`), cachea discos enteros y `operstate`, y calcula tasas con reinicio de contadores. También `sys_root_set()` para `--sys-root`/`MTOP_SYS_ROOT`. |
| `src/hist.c` | los doce anillos del panel `graph` (`HIST_LEN`), activados por referencia desde `sysstats.h`; no reserva mientras no haya una gráfica visible. |
| `src/columns.c/.h` | tabla de columnas: formateo, comparadores, ocultación por prioridad, orden y valores crudos para CSV (`column_raw_value()`). |
| `src/output.c` | salida `--json` (JSON Lines, escapes RFC 8259, UTF-8 inválido a U+FFFD, nulos para datos desconocidos) y `--csv` (RFC 4180) sobre la vista filtrada. |
| `src/canvas.c/.h` | rejilla de celdas, texto recortado, líneas, barras y redibujado por diferencias. |
| `src/theme.c/.h`, `src/glyphs.c/.h` | colores por papel con detección de nivel y cuantización; glifos UTF-8 o ASCII. |
| `src/format.c/.h` | formateadores de tamaños y tiempos. |
| `src/main.c` | opciones (`getopt`), arranque y bucles batch e interactivo con `poll()`. |
| `tests/` | fixtures de `/proc`, `run.sh` (salida batch contra `tests/expected/`) y `tests/unit/` (parser y guardado de configuración, núcleos, `ppid`/`flags`, caché de cmdlines, `user_lookup`, árbol, vigilados, tabla de señales, motor del vigilante y salida JSON/CSV). `test_procinfo.c` cubre el detalle, archivos ausentes, contenedores, tasas e hilos; `test_sysstats.c` usa `tests/fixtures/sysdata/` (disco, red, PSI, hwmon y cgroups) y reescribe los ficheros entre refrescos para probar tasas, reinicios e historial. `test_output.c` valida el JSON con un analizador RFC 8259 y el CSV con comillas. `bench_data.c` mide los flags opcionales con `make bench-data`; `bench_sysstats.c` mide cada fuente de la fase 6 con `make bench-sysstats`. `guard.sh` ejecuta pruebas de señales contra hijos propios; `bench_guard.c` mide el coste con `make bench-guard`. |

| `tests/` | fixtures de `/proc`, `run.sh` (salida batch contra `tests/expected/`) y `tests/unit/` (parser de configuración, núcleos, `ppid`/`flags`, caché de cmdlines, `user_lookup`, árbol, vigilados, tabla de señales y motor del vigilante). `test_procinfo.c` cubre el detalle, archivos ausentes, contenedores, tasas e hilos; `test_sysstats.c` usa `tests/fixtures/sysdata/` (disco, red, PSI, hwmon y cgroups) y reescribe los ficheros entre refrescos para probar tasas, reinicios e historial. `bench_data.c` mide los flags opcionales con `make bench-data`; `bench_sysstats.c` mide cada fuente de la fase 6 con `make bench-sysstats`. `guard.sh` ejecuta pruebas de señales contra hijos propios; `bench_guard.c` mide el coste con `make bench-guard`. `test_layout.c` comprueba que `parse(to_string(parse(x)))` da el mismo árbol para las predefinidas y los ejemplos, y las ediciones del árbol. Los casos `tests/cases/*.errargs` con `--config tests/cases/*.rc` prueban temas y colores mal escritos. |
| `scripts/` | `mkfakeproc.sh` (árbol de `/proc` sintético) y `build-static.sh` (musl estático con Docker). |
| `Makefile` | `make`, `test`, `debug`, `static` y `clean`. |

La UI consume `const snapshot_t *`; lo único que puede pedir es un refresco o
un re-orden, y le dice a `main` qué datos necesitan los paneles visibles
(`ui_needs()` → `PROC_NEED_*`). Para añadir una columna: se añade el campo a
`proc_t` y se rellena en `read_one_proc`, y en `columns.c` se añade un
descriptor con su formateador, su comparador y sus flags `need`.


## Licencia

mtop se distribuye bajo la licencia Apache 2.0. El texto completo está en [LICENSE](LICENSE).
