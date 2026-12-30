# Agent Instructions

## Propósito

AnimeHub Desktop es una aplicación nativa C++26 con Qt Quick para Windows y Linux: biblioteca local, catálogo vía AnimeHub API, descargas nativas, reproducción externa, bandeja y avisos. La documentación se escribe en español; código, nombres de archivos, identificadores y commits, en inglés.

## Límites del producto

- No replica AnimeHub Web. Consume `animehub-api` bajo `/api/v1`, con caché local de respuestas para uso sin conexión.
- Sin scraping en C++: AnimeAV1 se procesa solo en el servidor.
- La biblioteca es local, privada y reconstruible (SQLite). Visto y favorito son datos, no carpetas.
- Descargas nativas solo de MEGA y transfer.it (API pública de MEGA, descifrado AES-CTR y verificación del MAC) y Pixeldrain, siempre con aria2 por JSON-RPC. Otros servidores, solo a través de JDownloader (API local o MyJDownloader), como tareas seguidas de la misma cola: nada se envía sin seguimiento.
- La cola nunca guarda URLs firmadas, claves de enlace ni credenciales; una tarea reanudada vuelve a resolver su origen.
- Motores: en Windows, aria2 y mpv van incluidos; en Linux, los del sistema (el .deb los declara como dependencias; si faltan, la app dice qué paquete instalar).
- Reproducción externa: mpv por defecto, otro de los reproductores que AnimeHub sabe seguir (cuáles, cómo y con qué límites: tabla «Reproductores» de `README.md`) o la aplicación predeterminada del sistema, seguida igual si es uno de ellos; si no, abrir marca visto. Nada de reproductor embebido sin una nueva decisión. Cerrar AnimeHub no detiene un vídeo.
- Avisos de episodios nuevos activados por defecto; la descarga automática se activa por anime y con consentimiento explícito (destino y forma de desactivarla).
- Credenciales de servicios opcionales solo en el almacén del sistema (Administrador de credenciales en Windows, Secret Service por libsecret en Linux); de MyJDownloader, solo las claves derivadas. Un perfil de prueba (`--data-dir`) guarda la del PC vinculado en su propia carpeta.

## Interfaz

- Referencia: la biblioteca de Steam. Pestañas arriba (Biblioteca · Catálogo · Horario · Descargas) y Ajustes en un diálogo; en Biblioteca, lista a la izquierda (Inicio · Animes · Historial) y a la derecha el inicio, la cuadrícula, la ficha o la lista de reproducción, que se abre desde el inicio. Barra de descarga abajo mientras quede algo sin terminar, también en pausa o con error, y un momento más para decir lo que acaba de terminar.
- Estilo propio: el módulo `AnimeHub.Controls` (`qml/controls`, sobre QtQuick.Templates y sin API privada de Qt) da todos los controles, también los que abre Qt. Una página importa `QtQuick`, `AnimeHub` y `AnimeHub.Controls`, nunca `QtQuick.Controls`. Colores, medidas y duraciones, de `Tokens`, que sigue el tema (Ajustes › Apariencia), el alto contraste y el movimiento reducido: un color literal solo sobre una imagen. `Theme` guarda los iconos y las medidas de portada.
- Los controles son una familia, «Barra»: 44 px de alto, esquina de 12 y el mismo cuerpo sobre el lienzo y sobre un arte. Lo que va junto va en un `Bar`, que une lo que contiene (botones, `SegmentedControl`, desplegable, búsqueda, `SpinBox`, `Switch`, una `Label` con su margen): la página escribe la lista de piezas y nunca un marco ni una línea. Lo activo va subrayado y la acción principal es la pieza azul. Acciones de distinta naturaleza no comparten barra y un botón solo no es una barra; en las filas de una lista, los discretos (`flat`) no tienen cuerpo hasta que llega el puntero.
- Donde no cabe, una barra no salta de línea: sus piezas ceden en el orden de `yields`, y cada una pasa a «⋯» (`folded`) o se queda en su icono (`keepsIcon`). Lo último que se corta es el texto de la principal, que entonces lo dice en su ayuda. Cuándo aplica una pieza lo dice `wanted`, nunca `visible`. Qué puede ser pieza y qué se espera de ella está al principio de `qml/controls/Bar.qml`: leerlo antes de escribir una barra; lo que se le pide y no puede hacer lo dice en el registro. Un control nuevo dibuja su fondo con `Face`, y así sabe unirse, y lleva `wanted` y `folded` como los demás.
- Acento de marca `#2f81f7`: acción principal, selección, foco y progreso, nada más. Iconos Segoe Fluent Icons, y en Linux Uno Fluent Icons con los mismos códigos (`image://glyph/<código>` para `icon.source`; un código nuevo se comprueba en ambas fuentes; los iconos geométricos de reproducción y el marcador de biblioteca se dibujan en `GlyphProvider`).
- Piezas de `qml/components`, antes de escribir otra: `PosterCard`, `FranchiseStack` (los animes de una franquicia tras su portada, de lado o como tomos), `EpisodeCard`, `WideTile` y `Shelf` (fila con flechas); `Backdrop` (arte que se disuelve en el lienzo); `ActionMenu` con `MenuEntry` (en el puntero con el clic derecho, sin iconos); `ModalDialog`, con su pie en `DialogFoot` (la acción principal, las demás y la salida, siempre en ese orden, y con `apart`, sola a la izquierda, la que da un paso atrás o la que no se deshace si el diálogo ofrece otra cosa), `ConfirmDialog` (con `lasting` si no se puede deshacer: el foco nace en la salida) y `Toast`; `ChosenBar`, la barra de lo elegido en una página, sobre su pie con `RisingBar`; `EmptyState`, `CardBones`, `Notice` y `OfflineNotice`; `PageHeading`, `StateChip`, `ViewSwitch`, `MenuField`. Se ven todas con `scripts/smoke.py capture --only pieces` (`tests/qml/Pieces.qml`), en los tres aspectos.
- La ventana crea cada página al abrirla y la conserva (`LazyPage`): nada de fuera supone que existe. Una página con `underTabs` empieza bajo las pestañas, para que su arte llegue arriba, y pone `TabsScrim` sobre lo que desplaza.
- Piezas aprobadas por Duardo (se conservan; solo él las cambia): `SelectionMark` (la esquina de la propia miniatura, que se dobla al acercar el puntero y, elegida, queda doblada con el reverso azul y la marca; `Picture` la dibuja en la misma hoja, nunca una pieza encima), el marcador superior derecho en Catálogo y el disco de reproducción centrado en *Para ver*.
- Teclado, foco visible, nombres accesibles y la acción "pulsar" de accesibilidad en todo control; la ventana debe funcionar desde su ancho mínimo.
- `FocusPath` (C++) hace en toda la ventana lo que pide el tabulador: recorre las filas de cada lista en el orden en que se ven y desplaza la página hasta lo enfocado. Una página no lo repite; si algo fijo tapa sus bordes, su vista declara `property real pinnedTop` o `pinnedBottom`, y si sus filas van de camino a otro sitio, `property bool settling`.
- Los títulos se buscan con `TitleSearch` y se comparan con `foldedTitle` (`src/app/title_search.h`): sin acentos, mayúsculas ni signos.
- Una vista se mueve o elige fila con `rowsChanged` del modelo o `Qt.callLater`, nunca dentro de `rowsInserted`/`rowsRemoved`: ahí la vista puede no saber aún del cambio.
- Las acciones destructivas o automáticas comunican destino, alcance y recuperación (los archivos van a la papelera).

## Arquitectura y C++

- `CMAKE_CXX_STANDARD 26`, `CMAKE_CXX_STANDARD_REQUIRED ON`, `CMAKE_CXX_EXTENSIONS OFF`.
- `src/core` no depende de la interfaz; lo específico de cada sistema (cifrado, procesos auxiliares, credenciales, papelera, inicio con la sesión, avisos) va tras interfaces pequeñas en `src/core/platform`, con `*_win.cpp` y `*_linux.cpp`. En `src/app`, lo poco que difiere («Mostrar en carpeta», textos de Ajustes) se separa por plataforma en el sitio.
- QML solo presenta; reglas, persistencia y red en C++. QML ve modelos e interfaces mínimas (`src/app`), nunca objetos del núcleo.
- Una biblioteca la tiene un solo AnimeHub: `takeLibrary` (`src/app/library_turn.h`) toma su cerrojo antes de que nada lea, restaure o migre el perfil; quien no lo consigue se lo dice al que la tiene y termina. Lo que se añada al arranque y toque el perfil va detrás. Las versiones anteriores a la 1.0 no conocen el cerrojo: se las busca por lo que escuchan y por quién tiene abierta la biblioteca.
- RAII, tipos de valor, ownership explícito, `std::expected` para errores. Sin singletons globales.
- Dependencias nuevas: licencia compatible con GPL-3.0-or-later y razón concreta. Lo que se descarga al compilar (motores de Windows, la fuente de iconos de Linux, linuxdeploy) se fija por URL y SHA-256 (`cmake/Pinned.cmake`; linuxdeploy, en `scripts/package-linux.sh`).

## Toolchain y calidad

- MSVC 2022 x64 y Qt 6.12 MSVC con Qt Image Formats; `scripts/build.ps1` prepara el entorno solo para su proceso (`-Fresh`, `-Configuration Release`, `-SkipTests`).
- Linux: Ubuntu 24.04, GCC 14, Qt 6.12 `linux_gcc_64`, presets `linux-debug` y `linux-release` (el ejecutable se llama `animehub`). Desde Windows, en el contenedor de `scripts/linux-build.Dockerfile`; la prueba de credenciales necesita el llavero desechable que monta el CI.
- La carpeta Release es la instalación: `cmake/Deploy.cmake` despliega Qt y el runtime de MSVC y quita lo que la app no carga (comprobado con los módulos cargados en un recorrido completo). `scripts/package.ps1` la empaqueta (zip portable e instalador por usuario de Inno Setup, `installer/AnimeHub.iss`); `scripts/package-linux.sh`, el AppImage (con Qt y lo que un escritorio puede no tener) y el .deb (Qt en `/opt/animehub`, el resto de paquetes del sistema). Un tag anotado `vX.Y.Z` igual a la versión de `CMakeLists.txt` publica los cuatro con un único `SHA256SUMS.txt` desde `.github/workflows/release.yml`. Las notas de cada versión se escriben en `docs/novedades/X.Y.Z.md`, con la plantilla de su `README.md`: las enseña la app y son el mensaje del tag.
- Formato con `.clang-format` (`clang-format` de Qt Creator); pruebas con Qt Test. Las de descargas y reproducción usan aria2 y mpv reales contra un servidor local: no requieren red.
- Antes de entregar cambios transversales: formato, `.\scripts\build.ps1` (Debug con `ctest`) y la Release arrancada sin Qt en el `PATH`.
- Nada de lo que se prueba abre un cuadro en la pantalla de Duardo: pruebas solo con `scripts\build.ps1`, y todo ejecutable compilado (la app o una prueba suelta) con `scripts\run.ps1 <exe> <args>`, que pone el `bin` de Qt en el `PATH` de ese proceso, dibuja las pruebas fuera de pantalla y pone el modo de error que convierte una DLL ausente o un fallo en código de salida. Nunca `ctest` ni un `.exe` de `out` lanzados a pelo. Tampoco abre aplicaciones reales de su equipo (PotPlayer, JDownloader, el reproductor o la carpeta del sistema): el código las resuelve por una dependencia inyectable y las pruebas la sustituyen.
- Capturas y recorridos sin tocar la pantalla: `scripts/smoke.py`, con la Debug y la biblioteca sintética de `tests/smoke` (sin red, sin datos reales, reloj fijo; ventana oculta en Windows y Xvfb en Linux; el modo de error de `run.ps1` lo pone él).
  - `python scripts/smoke.py capture --out out/antes` fotografía cada página, diálogo, menú y estado en tres tamaños. Tras el cambio, `capture --out out/despues --before out/antes` deja en `sheet.html` el antes, el después y la diferencia. Con `--only catalog downloads-none` y `--sizes 820x700`, solo una parte.
  - `--theme dark|light|contrast`, antes de la orden, elige el aspecto (`contrast`: alto contraste y movimiento reducido). Un cambio visual se mira en los tres.
  - `python scripts/smoke.py flows` usa cada página como una persona y deja una captura donde falla; corre en los dos CI. Con `--repeat 10` y `--only downloads`, para lo intermitente.
  - Una escena o un recorrido encuentra las cosas por lo que se lee, por nombre accesible con `role`, o por la lista en la que están (`rows_of`); por `id` solo lo que no tiene texto.
  - Lo nuevo entra en el mismo cambio: el contenido en `library.json`, lo que se ve en `scenes.py`, lo que se hace en `flows.py`. `Without a capture`, al final de `capture`, dice qué menú o diálogo se quedó sin foto.
  - El conductor (`src/app/smoke_driver.h`), el reloj y los servidores de prueba solo existen en Debug.
  - Una captura suelta de un perfil propio: `--data-dir <perfil> --smoke-screenshot <png> --smoke-hidden-native`, con `--smoke-page`, `--smoke-settings-page`, `--smoke-anime`, `--smoke-franchise`, `--smoke-library-view` o `--smoke-archive`.

## Git

- Conventional Commits en inglés, cambios pequeños y enfocados. Ramas: `dev` para trabajar, `main` para lo publicado.
- No confirmes `out`, binarios, bases SQLite ni rutas o datos personales.
