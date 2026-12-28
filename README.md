# AnimeHub Desktop

Aplicación nativa de Windows y Linux para seguir anime: una biblioteca personal, el catálogo de AnimeHub, descargas que se gestionan solas y reproducción con el minuto exacto donde te quedaste. Comparte la API pública de AnimeHub con la web, pero no la replica: la biblioteca y el progreso viven solo en tu equipo.

## Qué hace

- **Biblioteca**, al estilo de la de Steam: la lista a la izquierda (buscar, filtrar por estado o solo lo que está en disco, agrupar por franquicia y expandir o contraer todo) y, a la derecha, un inicio por tareas: *Para ver* (el siguiente episodio ya está en disco), *Para descargar* (lo que falta de lo que sigues, en un clic) y los episodios de *Hoy* con acceso directo al horario. La lista entera, en portadas, a un botón; la ficha de cada anime o franquicia con tu progreso, sinopsis y detalles, relacionados y los episodios en páginas de 50.
- **Catálogo**: episodios recientes, añadidos recientemente y todo el catálogo con búsqueda, formato, estado, género, año y orden.
- **Horario**: parrilla completa de emisión de lunes a domingo, vista *Por día* o *Semana*, filtro *Solo los que sigo* y estados sincronizados con la web (*Emitido*, *Final*, *Próximo*, *Retrasado*).
- **Descargas nativas** de MEGA, transfer.it y Pixeldrain: la serie entera, lo que falta, los no vistos, un tramo o los episodios que elijas. La página Descargas las agrupa por serie, como Steam, con varias descargas en paralelo, gráfica y límite de velocidad del motor nativo, vista con miniaturas o tabla compacta y cola reordenable. Lo que añades empieza en su turno o espera en *Más tarde* hasta que lo descargues o llegue la hora que le pongas (*Ajustes → Descargas → Al añadir descargas*). Cola persistente, pausa y reanudación (también tras cerrar la app), reintentos y espera automática cuando se agota la cuota de MEGA. Los archivos de MEGA y transfer.it se descifran y se verifica su integridad antes de aparecer en la carpeta.
- **Reproducción** en mpv (incluido en Windows; en Linux, el del sistema) o en el reproductor que ya usas: PotPlayer, VLC, MPC-HC y MPC-BE en Windows; VLC, Celluloid, Haruna, SMPlayer, Clapper y Showtime en Linux, también los de Flatpak. AnimeHub le pasa los siguientes episodios descargados, sabe en qué minuto te quedaste y marca cada uno como visto al terminarlo, sin cambiar los ajustes del reproductor. Con otra aplicación predeterminada, abrir un episodio lo marca como visto. Cualquier episodio se puede marcar a mano como visto, no visto o en curso desde un minuto concreto. La **lista de reproducción** pone en el orden que quieras episodios de distintos animes, se reproduce de seguido y cada uno sale de ella al verlo. [Cómo sigue a cada reproductor](#reproductores).
- **Episodios nuevos**: AnimeHub comprueba la biblioteca mientras está abierto (también en la bandeja), avisa y, si lo activas en un anime, los descarga solo.
- **JDownloader** (opcional): descarga lo que solo está en MP4Upload o 1Fichier, o todo si lo eliges como motor, en la carpeta de AnimeHub y con su progreso en Descargas. El de este equipo por su API local o cualquiera de tus equipos por MyJDownloader. De la cuenta solo se guardan las claves derivadas, en el almacén del sistema: el Administrador de credenciales en Windows, el llavero (Secret Service) en Linux.
- **Dispositivos vinculados y actualizaciones internas**: vincula navegadores desde la web para enviar descargas directas a tu equipo y recibe actualizaciones delta verificadas con Ed25519 (`.ahpack` en Windows y `.zsync` en Linux AppImage) con respaldo previo de la biblioteca y reversión automática.

## Compilar

Requisitos: Visual Studio 2022 (o Build Tools) con *Desktop development with C++*, Qt 6.12 LTS para MSVC 2022 64-bit con el módulo **Qt Image Formats** (las portadas son WebP) y CMake 4.0 o posterior.

```powershell
.\scripts\build.ps1                         # Debug y pruebas
.\scripts\build.ps1 -Configuration Release  # carpeta lista para usar
```

El script prepara MSVC, Qt y CMake solo para su proceso; no toca el `PATH` global. `-Fresh` reconfigura desde cero. Si Qt está en otra ruta, define `QT_ROOT`.

La primera configuración descarga **aria2 1.37.0** y **mpv 0.42.0** (compilación oficial MSVC) desde sus versiones oficiales y comprueba su SHA-256 (fijado en [`cmake/Engines.cmake`](cmake/Engines.cmake)); quedan en `out/engine-cache` para las siguientes.

En Linux (Ubuntu 24.04 o equivalente): GCC 14, CMake 4.0 o posterior, Qt 6.12 LTS `linux_gcc_64` con **Qt Image Formats**, `libssl-dev`, `libsecret-1-dev`, y `mpv` y `aria2` para usarla y para las pruebas. Con `QT_ROOT` apuntando al kit:

```bash
cmake --preset linux-debug && cmake --build --preset linux-debug && ctest --preset linux-debug
cmake --preset linux-release && cmake --build --preset linux-release && ./scripts/package-linux.sh
```

La primera configuración descarga la fuente de iconos (Uno Fluent Icons) y comprueba su SHA-256. Desde Windows, [`scripts/linux-build.Dockerfile`](scripts/linux-build.Dockerfile) prepara el mismo entorno en un contenedor.

## Instalación

Cada versión está en [Releases](https://github.com/duardor968/animehub-desktop/releases), con `SHA256SUMS.txt` para comprobar cada archivo.

**Windows** 10 (1903) o posterior, sin Qt ni Visual C++ instalados:

- `AnimeHub-<versión>-setup.exe`: instalador para tu usuario, sin permisos de administrador, en `%LOCALAPPDATA%\Programs\AnimeHub`. Añade AnimeHub al menú Inicio y se desinstala desde Configuración → Aplicaciones; desinstalar pregunta antes de borrar la biblioteca y nunca toca los vídeos descargados.
- `AnimeHub-<versión>-win64.zip`: la misma carpeta para usar desde cualquier sitio, sin instalar.

Para llevarla en un USB, crea un archivo llamado `portable` junto a `AnimeHub.exe` (o junto al AppImage): la biblioteca, los ajustes, las cachés y las descargas por defecto quedan en `data`, en esa misma carpeta, y siguen funcionando si cambia de letra o de sitio. Las cuentas y contraseñas se quedan en el almacén de cada sistema, y ni sus avisos ni su inicio con el sistema cambian los de un AnimeHub instalado. Los vídeos, en cambio, son archivos del equipo: si las dos bibliotecas apuntan a los mismos, los que muevas a la Papelera desde una dejan de estar en la otra, y con las descargas activadas en las dos, cada una descarga por su cuenta.

Al no estar firmadas, Windows avisa la primera vez que se abren.

**Linux** x86-64:

- `animehub_<versión>_amd64.deb`, para Ubuntu 24.04 o posterior y sus derivadas: `sudo apt install ./animehub_<versión>_amd64.deb` instala también mpv y aria2.
- `AnimeHub-<versión>-x86_64.AppImage`, para cualquier distribución con glibc 2.39 o posterior: `chmod +x` y ábrelo. Usa el mpv y el aria2 del sistema; si falta alguno, AnimeHub dice qué paquete instalar.

Los datos (biblioteca, ajustes y cachés) van en `%LOCALAPPDATA%\AnimeHub` en Windows y en `~/.local/share/AnimeHub` en Linux; las descargas, por defecto, en `Descargas/AnimeHub`. Con *Ajustes → General → Abrir en la bandeja al iniciar Windows* (*sesión* en Linux), AnimeHub se abre al iniciar sesión, en la bandeja si el escritorio tiene una.

AnimeHub guarda una copia de la biblioteca al día como mucho, cuando algo ha cambiado, en `backups` dentro de esa carpeta (las siete últimas y una por semana de las cuatro anteriores). Una copia (`.ahbackup`) lleva la biblioteca, los episodios vistos, los ajustes y la ruta de cada vídeo descargado, nunca los vídeos, credenciales ni la cola de descargas; al restaurarla se guarda antes la biblioteca que había. Si estaba dañada queda aparte, en la misma lista, y de ella se recupera lo que se pueda leer. Si un día la biblioteca no se abre, AnimeHub ofrece restaurar la copia más reciente o, sin copias, la que guardó al actualizarse o lo que aún se pueda leer.

Compilada aquí, la carpeta `out/build/windows-release` es la aplicación y `.\scripts\package.ps1` la empaqueta como una release. Para probar sin tocar tu biblioteca:

```powershell
.\out\build\windows-release\AnimeHub.exe --data-dir "$env:TEMP\animehub-prueba"
```

## Reproductores

| Reproductor | Cómo lo sigue | Límites |
| :-- | :-- | :-- |
| mpv | Su IPC | En Linux, Anime4K usa la tarjeta gráfica que asigna el sistema, aunque haya otra más rápida |
| Celluloid | El IPC de mpv; con una ventana suya ya abierta, MPRIS2 | |
| VLC | Su interfaz HTTP, solo en `127.0.0.1`, con un puerto libre y una contraseña de un solo uso | El minuto se guarda en segundos enteros. Si no responde: en Linux, MPRIS2; en Windows, AnimeHub avisa y no lo sigue. En Linux, otro usuario del equipo puede leer la contraseña mientras VLC está abierto |
| PotPlayer | Lo que muestra su ventana | Solo dice el nombre del archivo: si dos episodios de sus carpetas se llaman igual, no cuenta para ninguno, y otro archivo con ese nombre que abras tú cuenta como el episodio |
| MPC-HC, MPC-BE | La API que ofrecen a quien los abre con `/slave` | MPC-BE solo dice el nombre del archivo, como PotPlayer |
| Haruna, SMPlayer, Clapper | MPRIS2 | Salta al minuto guardado al abrirse: el principio puede verse un instante. SMPlayer y Clapper usan la ventana que ya tuvieran abierta; Haruna no se sigue si había otra suya |
| Showtime | MPRIS2 | Un solo episodio cada vez, sin lista |

Con la lista de reproducción, cada episodio empieza en su minuto y lo visto va a su anime. El primero se abre ya ahí, y en mpv y VLC también los demás; en el resto, el reproductor salta al minuto al llegar a cada uno. Al volver a uno que dejaste a medias, sigue donde lo dejaste. Un reproductor que solo dice el nombre del archivo no distingue dos episodios de la lista con el mismo nombre en carpetas distintas: no cuentan para ninguno.

Al reproducir otro episodio se cierra el reproductor que abrió AnimeHub, con su minuto guardado (Clapper no se deja cerrar: queda en pausa y el siguiente se abre ahí). Al cerrar AnimeHub, el vídeo sigue, y al volver a abrirlo ya no lo sigue.

## Pruebas

`build.ps1` en Debug ejecuta `ctest`: lectura estricta del contrato de la API, caché sin conexión, base de datos, cifrado de MEGA contra vectores calculados con OpenSSL, protocolo de MyJDownloader contra la librería de la web, la cola completa con aria2 real contra un servidor local (pausa, cancelación, cuota, reanudación tras reiniciar, archivos dañados) y el reproductor con mpv real sin ventana. Los demás se prueban contra imitaciones de su protocolo; `real-players-test` usa los de verdad cuando `ANIMEHUB_TEST_PLAYERS` los nombra (`vlc=/usr/bin/vlc;haruna=flatpak:org.kde.haruna`), en una pantalla que nadie mire, porque abren ventanas.

## Estructura

- `src/core`: dominio sin interfaz (API, biblioteca SQLite, descargas, reproducción y lo específico de Windows tras interfaces pequeñas).
- `src/app`: modelos que ve QML, bandeja, avisos y arranque.
- `qml`: la interfaz (Qt Quick con el estilo propio de `qml/controls`).
- `tests`: Qt Test, con fixtures reales de la API.

## Relación con el resto de AnimeHub

- [AnimeHub API](https://github.com/duardor968/animehub-api): contrato REST/OpenAPI y procesamiento de AnimeAV1 (el escritorio no hace scraping).
- [AnimeHub Frontend](https://github.com/duardor968/animehub-frontend): la web pública.

## Licencia

[GNU GPL v3 o posterior](LICENSE). aria2 (GPL-2.0-or-later), mpv (GPL-2.0-or-later) y, para mpv, ModernZ (LGPL-2.1), thumbfast (MPL-2.0) y Anime4K (MIT) se descargan en la compilación y se incluyen con sus licencias en `engines/`; en Linux, solo los tres últimos.
