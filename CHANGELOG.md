# Historial de cambios

Los cambios destacados siguen el formato de Keep a Changelog.
Las versiones corresponden a las etiquetas del repositorio.

## 1.0 (sin publicar)

### Añadido

- Instalación con `PREFIX`, `DESTDIR`, desinstalación y manual `mtop(1)`.
- Distribución estática para x86_64, aarch64 y ARMv7 con comprobaciones en QEMU.
- Tarball y checksums, paquetes Debian y recetas para Arch Linux y Alpine.
- CI con GCC, Clang y sanitizadores; publicación al crear una etiqueta.
- Licencia Apache-2.0 y sus metadatos de empaquetado.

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
