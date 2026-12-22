# Distribución

La versión sale de `src/main.c`; `sh scripts/version.sh` permite consultarla.
`make dist` usa los ficheros seguidos por Git del árbol de trabajo (incluidos
sus cambios locales). Añade los ficheros nuevos a Git antes de generar la
publicación. El resultado queda en `build/dist/`: tres ejecutables estáticos,
`mtop-<versión>.tar.gz` y `SHA256SUMS`.

## Compilación y comprobación

```sh
make CFLAGS="-O2 -Wall -Wextra -Werror -std=c11" test
make debug && make test BIN=./mtop-debug
make dist
(cd build/dist && sha256sum -c SHA256SUMS)
```

Para cambiar de compilador o de opciones de compilación hay que reconstruir
los objetos (`make clean` o `make -B`); make no detecta cambios de CFLAGS.
La compilación normal solo necesita herramientas C11 y make. La distribución
necesita Docker, Git, tar y sha256sum. Cada build cruzado usa Zig de
Alpine 3.20 en un contenedor de arquitectura nativa. Las verificaciones usan
`qemu-x86_64`, `qemu-aarch64` o `qemu-arm` explícitamente, dentro del contenedor;
no se registra binfmt ni se cambia el kernel del host. El x86_64 también se
prueba directamente sobre Debian 12 cuando el host es x86_64.

`ARCH` elige x86_64, aarch64 o armv7 en `make static`. El script también
acepta un argumento posicional; `OUT` cambia el directorio de resultados,
`VERIFY=0` omite las comprobaciones y `IMAGE` cambia la imagen Alpine.
Las verificaciones fallidas hacen fallar el build; no se omiten las de ARM.

## Paquete Debian

```sh
DEB_ARCH=amd64 BINARY=build/dist/mtop-linux-x86_64 make deb
DEB_ARCH=arm64 BINARY=build/dist/mtop-linux-aarch64 make deb
BINARY=./mtop OUT=build/deb-native make deb
```

Se necesitan dpkg-deb, readelf y gzip; los binarios dinámicos necesitan
además dpkg-shlibdeps y las bibliotecas de su arquitectura. El script
comprueba que el ELF coincide con DEB_ARCH. Los estáticos no llevan campo
Depends; los nativos usan las dependencias calculadas por dpkg-shlibdeps.
La versión de desarrollo `1.0-dev` se empaqueta como `1.0~dev` para ordenar
antes que la versión final. Los paquetes usan propietario root sin exigir
que el proceso de construcción sea root.

Comprobación de instalación en un contenedor desechable:

```sh
docker run --rm -v "$PWD/build/dist:/packages:ro" debian:12-slim sh -ec '
  rm -f /etc/dpkg/dpkg.cfg.d/docker
  dpkg -i /packages/mtop_*_amd64.deb
  mtop -b -n 1 >/dev/null
  test -s /usr/share/man/man1/mtop.1.gz
'
```

Debian slim excluye los manuales mediante la configuración de dpkg; por
eso se retira esa exclusión dentro del contenedor de prueba.

## Paquete RPM

```sh
RPM_ARCH=x86_64 BINARY=build/dist/mtop-linux-x86_64 make rpm
RPM_ARCH=aarch64 BINARY=build/dist/mtop-linux-aarch64 make rpm
BINARY=./mtop OUT=build/rpm-native make rpm
```

Se necesitan rpmbuild, readelf y gzip. El script comprueba que el ELF
coincide con `RPM_ARCH`, trabaja en un `_topdir` temporal que borra al salir
y deja `mtop-<versión>-1.<arch>.rpm` en `build/dist/`. El paquete instala
`/usr/bin/mtop`, el manual comprimido en `/usr/share/man/man1/mtop.1.gz`,
LICENSE como `%license` y README.md como `%doc`. La versión de desarrollo
`1.0-dev` se empaqueta como `1.0~dev`, que ordena antes que la final.

Un binario estático no tiene entradas NEEDED; en ese caso el spec desactiva
la generación automática de dependencias y el paquete solo declara
`rpmlib(...)`. Por eso el paquete aarch64 se puede construir en un host
x86_64 con `rpmbuild --target aarch64`: el spec desactiva debuginfo, strip y
los scripts `brp_*` de la arquitectura del host. Un binario dinámico
(`BINARY=./mtop`) conserva las dependencias que calcula rpm.

Comprobación e instalación en contenedores desechables:

```sh
rpm -qpi build/dist/mtop-1.3-1.x86_64.rpm
rpm -qpl build/dist/mtop-1.3-1.x86_64.rpm
rpm -qpR build/dist/mtop-1.3-1.x86_64.rpm
docker run --rm -v "$PWD/build/dist:/packages:ro" fedora:41 sh -ec '
  dnf install -y /packages/mtop-*.x86_64.rpm
  mtop -V
  mtop -b -n 1 >/dev/null
  man -w mtop
  dnf remove -y mtop
'
docker run --rm -v "$PWD/build/dist:/packages:ro" opensuse/leap:15.6 sh -ec '
  zypper --no-gpg-checks install -y /packages/mtop-*.x86_64.rpm
  mtop -b -n 1 >/dev/null
  zypper --no-gpg-checks remove -y mtop
'
```

## Arch Linux y Alpine

Las recetas apuntan a la etiqueta `v$pkgver` del archivo de GitHub, que se
extrae en `top_new-<versión>/`. El tarball de `make dist` se extrae en
`mtop-<versión>/`. Para verificar las recetas con fuentes locales antes de
publicar una versión, prepara un archivo con el nombre y la raíz que espera el archivo de GitHub:

```sh
version=$(sh scripts/version.sh)
mkdir -p build/package-check
git ls-files -z | tar --null -T - --transform "s,^,top_new-$version/," \
  -czf "build/package-check/mtop-$version.tar.gz"
```

En una copia temporal de la receta, cambia **solo** source a
`("mtop-$pkgver.tar.gz")` para PKGBUILD o `"mtop-$pkgver.tar.gz"` para
APKBUILD. Coloca el archivo junto a ella. Ejecuta `makepkg --noconfirm` como
usuario sin privilegios en archlinux, con base-devel instalado. Ejecuta
`abuild checksum && abuild -r` como usuario del grupo abuild en Alpine 3.20,
con alpine-sdk y una clave de `abuild-keygen -an`. Para verificar el índice
y la instalación, copia su clave pública a `/etc/apk/keys/` **dentro del
contenedor de prueba** antes de construir. Las funciones check ejecutan
`make test` y ambas recetas usan `make PREFIX=/usr DESTDIR=... install`. La
imagen archlinux excluye manuales mediante NoExtract en pacman.conf; para
comprobar el manual instalado, retira esas líneas solo dentro del contenedor
desechable antes de instalar.

La licencia es Apache-2.0, copyright 2026 Javi_1. LICENSE se incluye en el
tarball y se instala junto al paquete; el copyright Debian referencia
`/usr/share/common-licenses/Apache-2.0`. Antes de publicar las recetas,
sustituye SKIP en Arch y genera/fija los checksums de Alpine.

## Automatización

CI ejecuta GCC y Clang con avisos como errores y ASan/UBSan, además del
manual con groff. Las pruebas que usan procfs real solo señalan procesos
creados por ellas mismas; no requieren systemd, sensores ni acceso root.
La publicación comprueba la coincidencia entre etiqueta y versión, genera
los tres estáticos y paquetes Debian amd64/arm64 y RPM x86_64/aarch64,
actualiza SHA256SUMS y crea la versión con GitHub CLI. Validar YAML localmente no ejecuta GitHub
Actions ni publica nada.
