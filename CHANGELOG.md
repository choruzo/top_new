# Historial de cambios

Los cambios destacados siguen el formato de Keep a Changelog.
Las versiones corresponden a las etiquetas del repositorio.

## 1.4 — 2026-12-23

### Añadido

- Capturas de incidentes: `w` en F7 o F8 guarda el historial en memoria, y la
  acción `snapshot` del vigilante lo hace sola, con los 30 segundos siguientes.
  También en `--guard` y en los vigilantes en segundo plano.
- En F8 se elige un aviso con las flechas; `Enter` abre su proceso y `R`
  prepara una regla del vigilante.
- `--diagnose --json` y `--exit-code` (código 3 si hubo avisos).
- Umbrales del diagnóstico configurables con `alert.<nombre>` en `mtoprc`.
- `mtop --compare A.mtop B.mtop [--json]` compara dos grabaciones (A como
  base y B como captura posterior): media, percentil 95 y máximo de las
  métricas del sistema, mayores cambios de CPU media y RSS máximo por
  proceso, procesos nuevos o desaparecidos y salida JSON en una línea.
- Panel `cgroups` y fila «Container» del detalle: los cgroups de
  contenedores muestran el nombre de Docker o Podman en vez del id hash
  (`docker web-1`, `podman db`). Los nombres de Docker necesitan acceso al
  socket `/var/run/docker.sock`; con `--proc-root`/`MTOP_PROC_ROOT` no se
  lee ninguna fuente del host.

### Cambiado

- README en español sin opciones ni claves repetidas.
- `src/ui.c` dividido en módulos (`ui_*.c`), sin cambios de comportamiento.

## 1.3 — 2026-12-23

### Añadido

- Diagnóstico automático con F8, avisos de carga sostenida y presión PSI,
  tendencias de memoria residente por proceso y subidas de tráfico.
- Informes de texto con `--diagnose` en directo y sobre grabaciones.
- Las nuevas grabaciones MTOPTM02 incluyen PSI. Se mantiene la lectura de
  MTOPTM01 de la v1.2, donde esas métricas no están disponibles.

## 1.2 — 2026-12-14

### Añadido

- Máquina del tiempo con F7, historial limitado por tiempo y memoria,
  navegación por picos y reproducción de muestras de procesos ya terminados.
- Grabaciones privadas con `--record`, reproducción interactiva o resumen
  con `--replay` y captura temporal mediante `scripts/record-background.sh`.

- Paquetes `.rpm` x86_64 y aarch64 equivalentes a los `.deb` (`make rpm`),
  con LICENSE como `%license` y el manual comprimido.

## 1.1 — 2026-12-12

### Añadido

- Panel `gpu`: ocupación, VRAM, reloj, temperatura y potencia de cada GPU
  desde `/sys/class/drm` (amdgpu, i915, xe, nouveau; el driver propietario
  de NVIDIA solo da nombre y driver) y los procesos que más GPU usan.
  Métrica `graph:gpu`.
- Columnas `gpu` (%GPU) y `gpu_mem` por proceso, leídas de `fdinfo` DRM.
- Columnas `net_rx` y `net_tx`: tráfico TCP por proceso con
  `NETLINK_SOCK_DIAG`, sin root ni eBPF (los procesos de otros usuarios
  necesitan root; UDP no cuenta).
- Vigilante:
  - selector `cgroup:PATH` para aplicar una regla a un servicio entero;
  - métrica `net` por proceso y `psi.cpu`, `psi.mem`, `psi.io` de sistema;
  - disparadores `stall.mem`, `stall.io`, `stall.cpu` (y `.full`) con los
    triggers PSI del kernel, que reaccionan sin esperar al muestreo; si el
    kernel no los admite se mide el contador `total=` en cada tick.
- Perfiles: configuraciones con nombre en `~/.config/mtop/profiles/` que se
  aplican encima de `mtoprc`; `--profile`, `--list-profiles`, clave
  `profile =`, selector rápido con `p` y pestaña Profiles en la
  configuración. Cambiar de perfil nunca toca las reglas del vigilante.
- Editor de colores por papel en la pestaña Colors, con vista previa en
  vivo, canales RGB, `#rrggbb`, paleta y atributos; guarda las líneas
  `color.<role>` en `mtoprc`.
- GIF de demostración en el README, grabado con `scripts/demo/record.sh` en
  un contenedor desechable.

### Cambiado

- En la pestaña Colors un tema se aplica con `Enter`, no al pasar por
  encima.

## 1.0.1 — 2026-12-12

### Añadido

- `install.sh`: instalación desde GitHub con `curl … | sh` o `wget`, con
  comprobación SHA256, `PREFIX`, `MTOP_VERSION` y `UNINSTALL=1`.
- Harnesses de libFuzzer (`make fuzz`) para reglas, distribuciones, `mtoprc`
  y los analizadores de `/proc`, con corpus y regresiones; un reproductor
  portable sin clang corre en `make test`.
- Prueba real de `/proc` con `hidepid` en un contenedor, sin tocar el host.

### Corregido

- `-p PID` de un proceso oculto o ilegible distingue «no such process» de
  «permission denied (is /proc mounted with hidepid?)» y sigue saliendo con
  código 2.
- Lecturas fuera de límites al analizar líneas truncadas de `stat`.
- Seguridad (revisión de código):
  - Con `--proc-root` las señales y el renice desde la interfaz llegaban al
    PID real con ese número; ahora se rechazan con «permission denied».
  - Desbordamiento de pila al editar el filtro o una regla con bytes no
    UTF-8 sueltos (p. ej. `¿` desde una terminal Latin-1).
  - Emoji, marcas combinantes y controles bidi en nombres de proceso podían
    desbordar una fila sobre la siguiente: tabla de anchos de Unicode 16,
    controles de formato como `?` y sin autowrap en la pantalla alternativa.
  - `--csv` y `--json` ya no emiten ESC, BEL, DEL ni controles C1 en crudo.
  - Las señales usan `pidfd` cuando el kernel lo permite, sin ventana entre
    comprobar la identidad y enviar la señal.
  - `--guard-log` no sigue enlaces simbólicos y crea el fichero con modo 0600.
  - Guardar `mtoprc` se niega si el fichero es de otro usuario (`sudo`), y un
    error al guardar ya no intenta borrar una ruta sin inicializar.
- Vigilante:
  - La tabla de procesos vistos se poda: ya no crece sin límite en vigilantes
    de larga duración; `children-of:` deja de ser cuadrático.
  - `--guard-list` ya no borra el estado de vigilantes vivos que no puede
    verificar.
  - Los vigilantes en segundo plano ya no quedan como zombis.
- `-p` y la lista de vigilados identifican el proceso por (pid, starttime):
  tras reutilizar un PID ya no muestran el proceso nuevo.
- Interfaz:
  - Con texto tecleado o pegado por adelantado (`xy`, `F9 Enter`) el diálogo
    de confirmación siempre se dibuja antes de aceptar.
  - Las secuencias de escape partidas (SSH lento) ya no se convierten en
    teclas sueltas como `[` (renice) o `M`.
  - Cursor bien colocado en reglas de más de 63 bytes; cierre de la salida
    sincronizada al salir; `cv_resize` seguro si falta memoria.

### Cambiado

- README en inglés; el español pasa a README.es.md.

## 1.0 — 2026-12-10

### Añadido

- Instalación con `PREFIX`, `DESTDIR`, desinstalación y manual `mtop(1)`.
- Distribución estática para x86_64, aarch64 y ARMv7 con comprobaciones en QEMU.
- Tarball y checksums, paquetes Debian y recetas para Arch Linux y Alpine.
- CI con GCC, Clang y sanitizadores; publicación al crear una etiqueta.
- Licencia Apache-2.0 y sus metadatos de empaquetado.
- Filtro por cgroup: `Enter` en el panel `cgroups` (incluye los cgroups hijos).
- Aviso de `/proc` restringido (`hidepid`, contenedores sin `/proc/stat`) y
  recuento de procesos ilegibles.
- Mensaje «terminal too small» por debajo de 40×10.

### Cambiado

- El renderizador envía solo los tramos de pantalla que cambian: de ~7,5 KB a
  ~3,8 KB por frame en un sistema real a 120×40 (47 B con datos fijos).
- Modo hilos: la cabecera separa procesos e hilos, el árbol agrupa los hilos
  bajo su proceso y con `c` los hilos muestran su propio nombre.
- `TERM=linux` usa 16 colores aunque haya `COLORTERM`; `screen*` nunca usa 24 bits.
- Tema oscuro legible sobre fondo claro (cifras y títulos con el color del terminal).
- Por debajo de 80 columnas se ocultan antes `TIME+` y `USER` que recortar `COMMAND`.
- Las temperaturas se leen como mucho cada 2 s.
- `--json` omite `shr` cuando no se ha leído.

### Corregido

- Procesos que desaparecen a mitad de lectura, ficheros truncados o vacíos y
  `comm` con espacios o `)`: el proceso se descarta, nunca mezcla datos.
- Hash del panel guard en 32 bits (armv7).
- `ui_free()` guardaba una instantánea ya liberada.

## 0.9 — v0.9

### Añadido

- Pantalla de configuración con edición de paneles, columnas y opciones.
- Temas dark, light y high-contrast, y colores por papel en mtoprc.
- Guardado atómico de ajustes que conserva comentarios y claves ajenas.
- Salida JSON/CSV y registro JSON Lines del vigilante.

## 0.8 — v0.8

### Añadido

- Paneles de discos, red, PSI, temperaturas y cgroups.
- Historial y gráficas; distribuciones server y laptop; raíz sysfs configurable.
- Fixtures y mediciones del coste de los datos del sistema.

## 0.7 — v0.7

### Añadido

- Detalle de proceso: memoria, E/S, ficheros, hilos, cgroup y entorno.
- Vista de un hilo por fila (`H`), PSS, swap y columnas adicionales.
- Capturas de pantalla y generación reproducible de imágenes.

### Corregido

- Diferenciación entre PSS medido y estimado; topmem evita repetir hilos.

## 0.6 — v0.6

### Añadido

- Vigilante con selectores, umbrales, duración y acciones seguras sobre procesos.
- Modo de prueba, ejecución de comandos vigilados y resumen de consumo.
- Formulario de reglas, panel guard y vigilantes separados con vida limitada.

### Corregido

- Reconocimiento de vigilantes tras reemplazar el binario y descarte de zombis.

## 0.5 — v0.5

### Añadido

- Árbol de procesos con plegado y orden entre hermanos.
- Señales, nice, marcas múltiples y seguimiento de la identidad de un proceso.
- Panel de vigilados con historial, selección por PID o nombre y avisos.

## 0.4 — v0.4

### Añadido

- Filtros de texto y usuario, línea de comandos completa e hilos del kernel ocultables.
- Tabla única de teclas, ayuda, menús y soporte de ratón SGR.
- Caché de líneas de comandos por PID y tiempo de inicio.

### Corregido

- Bucle ocupado al pausar y recuperación de huecos de la caché.

## 0.3 — v0.3

### Añadido

- Motor de paneles y distribución configurable mediante divisiones.
- Columnas configurables, CPU por núcleo y configuración mtoprc validada.
- Lienzo de celdas con redibujado por diferencias, temas y glifos UTF-8/ASCII.
- Pruebas de configuración y hotplug de núcleos.

## 0.2 — v0.2

### Añadido

- Separación en módulos C11, lectura directa de procfs y fixtures de pruebas.
- Terminal robusta con señales, suspensión y redimensionado.
- Compilaciones de depuración y estática; medición de refrescos con `--bench`.

### Corregido

- Identidad por PID y tiempo de inicio, procesos desaparecidos y nombres con controles.
- Lecturas con openat y statm únicamente cuando se necesita memoria compartida.
