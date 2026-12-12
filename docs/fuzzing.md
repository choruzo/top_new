# Fuzzing y regresiones de los analizadores

mtop acepta texto del usuario (reglas del vigilante, distribuciones de
paneles y `mtoprc`) y lee texto del kernel (`/proc/<pid>/stat`, `statm`,
`cmdline`, `mountinfo`). Los harnesses de `tests/fuzz/` cubren esos
analizadores con libFuzzer y ASan/UBSan.

## `make fuzz`

```sh
make fuzz                       # 60 s por harness (FUZZ_TIME)
make fuzz FUZZ_TIME=600         # 10 min por harness
FUZZ_HARNESSES="guard" make fuzz
```

El host no necesita clang: el objetivo arranca un contenedor desechable
`ubuntu:24.04` con `apt-get install clang-18`, compila los harnesses con
`-fsanitize=fuzzer,address,undefined`, monta el árbol de trabajo y ejecuta
cada harness. Solo se usa `docker run --rm`; no se instala nada en el host ni
se tocan otras imágenes o contenedores. `PARALLEL=1` los lanza a la vez.

Variables:

| Variable | Efecto |
|---|---|
| `FUZZ_TIME` | segundos por harness (60 por defecto) |
| `FUZZ_HARNESSES` / `HARNESSES` | lista separada por espacios; por defecto `guard layout config proc` |
| `PARALLEL=1` | ejecuta los harnesses en paralelo |

Los binarios, registros y artefactos quedan en `build/fuzz/` (ignorado por
Git). Un fallo deja el input en `build/fuzz/artifacts/<harness>/`; cópialo a
`tests/fuzz/regressions/<harness>/` para que la regresión se ejecute siempre.

## Harnesses

| Harness | Qué analiza y qué propiedades comprueba |
|---|---|
| `guard` | `guard_check()`/`guard_add()` y el texto normalizado. Una regla que `guard_check()` acepta también la acepta `guard_add()` y su texto normalizado vuelve a analizarse. |
| `layout` | `layout_parse()` y `layout_to_string()`. Si la expresión es válida, la serialización vuelve a analizarse y da exactamente el mismo texto (mismo árbol). |
| `config` | `config_load()` sobre un fichero entero (comillas, escapes, `color.<papel>`, CRLF) y `config_set()` con claves y valores arbitrarios. |
| `proc` | El analizador de una línea de `stat` (con `comm` arbitrario), `statm`, `cmdline_sanitize()` y la detección de `hidepid` en `mountinfo`/`mounts`. |

La semilla está en `tests/fuzz/corpus/<harness>/` y sale de ejemplos reales:
reglas del README y de las pruebas, distribuciones predefinidas y de los
ejemplos, `mtoprc` del README y de `tests/cases/*.rc`, y líneas `stat`,
`statm`, `status`, `cmdline` y `mountinfo` de las fixtures y del kernel.

`config` escribe el input en un fichero temporal porque `config_load()` lee
de una ruta; los demás trabajan en memoria.

## Regresión portable (sin clang)

`tests/fuzz/replay.c` llama a las mismas funciones que los harnesses y pasa
por todos los ficheros de `tests/fuzz/corpus/` y
`tests/fuzz/regressions/`. Se compila con el `CC` normal y forma parte de
`make test`:

```sh
make test
make debug && make test BIN=./mtop-debug   # también con ASan/UBSan
```

Tarda unos milisegundos. No necesita Docker ni libFuzzer.

## `/proc` con hidepid real

`tests/container/hidepid.sh` comprueba el caso real, sin montar nada en el
host: arranca `docker run --rm` con `SYS_ADMIN`, entra en un namespace de PID
y de montaje propio, monta un `/proc` privado con `hidepid=2`, crea dos
procesos de root y uno del usuario sin privilegios, y ejecuta mtop como ese
usuario. Verifica:

- `mtop -b -n 1` solo muestra los procesos de ese usuario;
- la salida batch lleva `Note: /proc hidepid: only your processes are visible`;
- `--json` sigue siendo JSON válido y tampoco incluye los procesos ocultos;
- con `hidepid=1`, `mtop -p <pid de root>` sale con código 2 y dice
  `cannot read process N: permission denied (is /proc mounted with hidepid?)`.

Necesita Docker y red para instalar el compilador dentro de
`ubuntu:24.04`. Si no hay Docker, daemon o la capacidad necesaria, termina
con un mensaje de `skip` y código 0. **No forma parte de `make test`**.

Ejemplo de salida (Ubuntu 24.04, kernel con `hidepid=invisible`, que es el
alias de `hidepid=2`):

```
== hidepid=2 as uid 1234 ==
  header note present: Note: /proc hidepid: only your processes are visible
  root processes 2 and 3 are hidden
  own process 4 is visible
  batch rows: 2
== --json as uid 1234 ==
  valid JSON with 2 processes
  hidden root processes are absent from --json
== -p on a hidepid=1 process as uid 1234 ==
  accurate message and exit 2: mtop: -p: cannot read process 2: permission denied (is /proc mounted with hidepid?)
...
hidepid: PASS
```
