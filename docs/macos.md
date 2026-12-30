# Pontella en Mac

Esta versión de Pontella para **Apple Silicon** (`arm64`) requiere **macOS 14 o posterior**. Usa la versión 2 del [protocolo de Pontella](../app/PROTOCOLO.md). Conviene instalar la misma versión de Pontella en los dos equipos.

## Instalar

1. Abre `Pontella-0.3.1-macOS-arm64.dmg`. Arrastra **Pontella** a **Aplicaciones** y expulsa la imagen de disco. Si ya tienes `Pontella.app`, también puedes copiarla directamente.
2. Abre **Pontella** desde **Aplicaciones**. La aplicación incluye Qt, FFmpeg, x264 y OpenSSL. El DMG no instala controladores ni servicios.
3. En una red de confianza, permite el acceso a la **red local** y las conexiones entrantes para Pontella si macOS lo solicita. Pon los dos equipos en la misma red.

Pontella usa el idioma del sistema. En la pantalla de inicio puedes elegir otro en **Ajustes → Idioma**. El cambio se aplica de inmediato y se conserva al volver a abrir la aplicación.

La aplicación usa firma local. Si macOS bloquea la primera apertura de una copia descargada, compruébala antes de autorizarla en **Ajustes del Sistema → Privacidad y seguridad → Abrir igualmente**. No desactives Gatekeeper. Para actualizar, cierra Pontella y sustituye la aplicación. Puede que tengas que volver a autorizarla.

## Conectar

1. Abre Pontella en ambos equipos. Si no se ven en la lista, escribe la IP local del otro en **Emparejar por IP**. Se usa el puerto **47810**, UDP para los anuncios y TCP para las conexiones.
2. Pulsa **Emparejar**. Compara los seis dígitos en las dos pantallas y confirma en ambas solo si coinciden. El emparejado se conserva.
3. En **Mis equipos**, pulsa **Conectar** y elige qué quieres hacer **desde el Mac**:

   | Objetivo | Opción en el Mac | Permisos |
   |---|---|---|
   | Ver y manejar el otro equipo desde el Mac | **Prestarle los míos** | Red local. Cámara y micrófono se solicitan cuando se necesitan. |
   | Ver y manejar el Mac desde el otro equipo | **Usar sus monitores** | Red local, grabación de pantalla y accesibilidad. |

4. Empieza por **Replicar**. Pulsa **Conectar ahora** y acepta en el equipo que recibe la petición. Deja desmarcada la conexión automática si prefieres confirmar cada sesión.
5. Si el Mac presta sus monitores, pulsa **Control + Opción + Esc** para volver al Mac. También sirven los dos Ctrl si el teclado los tiene. **Pasar a…** retoma la vista remota. Al cambiar de aplicación se libera el control local. **Desconectar** o cerrar la ventana principal termina la sesión.

### Cuando el otro equipo controla el Mac

Abre **Permisos del Mac** en la ventana de inicio o en el menú **Ayuda**. Si falta un permiso, Pontella también abre este panel cuando pulsas **Conectar ahora** o **Aceptar** para compartir tu Mac. Autoriza **Grabación de pantalla y audio del sistema** y **Accesibilidad** para Pontella en **Ajustes del Sistema → Privacidad y seguridad**. Cierra la aplicación por completo, vuelve a abrirla y conecta de nuevo. Los nombres de los ajustes varían según la versión de macOS.

La réplica comparte el contenido visible de las pantallas seleccionadas, incluidas las notificaciones. El audio del sistema también se envía al otro equipo y sigue sonando en el Mac. En la ventana de sesión puedes desactivar ratón, teclado y portapapeles por separado. El teclado y el ratón locales tienen prioridad durante tres segundos después de usarlos. Algunos atajos del sistema y las pantallas protegidas pueden quedar fuera del control remoto.

**Extender** y **Replicar y extender** crean pantallas temporales con CoreGraphics. El protocolo admite hasta cuatro pantallas. Cada pantalla virtual del Mac admite un máximo de 16 777 216 píxeles. Si una pantalla no aparece, baja la resolución en el equipo que presta los monitores o elige **Replicar**.

### Cámara y portapapeles

- **Cámara del otro equipo:** pulsa **Ver cámara en una ventana**. Al cerrar el visor se deja de pedir vídeo. Puedes capturar esa ventana desde OBS.
- **Cámara y micrófono del Mac:** al prestar los monitores, el otro equipo puede solicitarlos. macOS pide permiso la primera vez. Si una petición falla, revisa Cámara y Micrófono en Privacidad y seguridad y vuelve a intentarlo. Usa auriculares si hay eco.
- **Portapapeles:** se comparte al conectar. Revisa antes qué has copiado en el equipo que presta. Pontella omite en el Mac los elementos marcados como confidenciales o transitorios. Los archivos recibidos se guardan temporalmente en `~/Library/Caches/pontella/portapapeles/`; pégalos en una carpeta permanente para conservarlos.

## Diagnóstico

```bash
/Applications/Pontella.app/Contents/MacOS/Pontella --idioma es --comprobar
```

Informa del cifrado, los dos papeles, los permisos y la disponibilidad de funciones del Mac. No establece una sesión. Terminal y Finder pueden tener autorizaciones distintas: para la aplicación instalada, comprueba siempre **Permisos del Mac** dentro de Pontella.

La identidad, los ajustes y los emparejamientos se guardan en `~/Library/Preferences/pontella/`. **No compartas `identidad.pem`**. Para desinstalar, cierra la sesión, retira los permisos y mueve la aplicación a la papelera. Conserva la carpeta de preferencias si quieres mantener tus emparejamientos.

## Compilar y probar

Necesitas las herramientas de línea de comandos de Xcode con un SDK reciente, Python 3 con `venv` y `pip` e internet para descargar las dependencias iniciales. Desde la raíz del repositorio:

```bash
./app/macos/setup.sh
./app/macos/build.sh
./app/macos/package.sh
```

- `setup.sh` descarga las herramientas y Qt, verifica los SHA-256 de los archivos fuente de pkgconf, OpenSSL, x264 y FFmpeg y los compila en `~/Library/Caches/pontella-build/`. Puedes indicar otra ruta absoluta con `PONTELLA_CACHE` para los tres pasos y ajustar el paralelismo con `JOBS` (4 por defecto). No necesita `sudo` ni Homebrew.
- `build.sh` compila en modo Release y ejecuta CTest. Las pruebas automáticas usan Qt sin interfaz, conexiones locales y datos de prueba. `tests macPermissions macReceiver` comprueba los avisos de permisos y la ventana de sesión con vídeo y audio simulados. `tests-mac` cubre Retina, teclado y ratón con eventos de AppKit en memoria, vídeo, sonido, portapapeles privado y visor.
- `package.sh` prepara los binarios `arm64`, firma y comprueba el paquete, verifica la carga de OpenSSL y crea el DMG con el enlace a Aplicaciones. Guarda la aplicación, el DMG y su suma SHA-256 en `dist/<versión>/`. Si ya existen, indica otra carpeta: `./app/macos/package.sh dist/otra-copia`. Para comprobar la integridad del DMG, ejecuta `shasum -a 256 -c *.dmg.sha256` desde la carpeta de salida.

**Pruebas optativas de pantalla:** requieren una sesión gráfica, permisos de pantalla y accesibilidad y la API de pantallas virtuales. Capturan solo las pantallas temporales que crean y las retiran al terminar. Comprueban el vídeo, la pausa, la réplica de colores y una sesión local con dos monitores. Los eventos de teclado y ratón se comprueban en memoria, sin enviarlos al escritorio. Estas pruebas no capturan sonido ni guardan imágenes. ScreenCaptureKit necesita el bucle de eventos de Cocoa.

```bash
QT_QPA_PLATFORM=cocoa PONTELLA_VIRTUAL_MAC=1 \
  "${PONTELLA_CACHE:-$HOME/Library/Caches/pontella-build}/build-macos/tests-mac" virtualScreen mirrorVirtualScreen
QT_QPA_PLATFORM=cocoa PONTELLA_VIRTUAL_MAC=1 \
  "${PONTELLA_CACHE:-$HOME/Library/Caches/pontella-build}/build-macos/tests" macVirtualSession
```

**Validación entre equipos:** comprueba el teclado y el ratón en ambos sentidos, la captura y reproducción de audio y la cámara. La detección de un dispositivo en el diagnóstico solo indica su disponibilidad.

[Dependencias y licencias](../app/macos/TERCEROS.txt) · [Código de la aplicación](../app/LEEME.md) · [English build notes](building.md#macos)
