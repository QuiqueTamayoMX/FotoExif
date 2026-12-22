# FotoExif

Explorador de fotografías y editor de metadatos **EXIF** nativo y ultra ligero para **Windows 10**, diseñado especialmente para computadoras con poca memoria RAM.

- **Un solo archivo portable (`FotoExif.exe`, ~1.2 MB)** — sin instalador, sin .NET, sin Python, sin navegador embebido.
- **Consumo mínimo de RAM (~10–20 MB)** — C++17 nativo (Win32 + GDI+).
- **Minimalista estilo Explorador de Windows 10** — con **Modo Claro y Modo Oscuro**, y opción de **Letra Grande** para lectura cómoda.
- **100% compatible con el Explorador de archivos de Windows** — escribe tanto etiquetas EXIF estándar como etiquetas UTF-16LE de Windows (`XPAuthor`, `XPTitle`, `XPKeywords`, `XPComment`, `Rating`) para conservar tildes y `ñ`.

## Funciones principales

1. **Explorador en vista Detalles (panel izquierdo):**
   - Barra de ruta editable, navegación *Atrás* / *Subir* / *Carpeta...* y filtro instantáneo por nombre o autor.
   - Columnas ordenables: **Nombre**, **Autor**, **Fecha de captura**, **Calificación (★)** y **Tamaño**.
   - Selección múltiple (`Ctrl+Clic`, `Shift+Clic`, `Ctrl+A`) y arrastrar y soltar carpetas o fotos.
2. **Vista previa gigante y dinámica (panel central):**
   - Orientación EXIF automática, **botones laterales flotantes Anterior (`◀`) y Siguiente (`▶`)** (y flechas `←` / `→`), **rotación 90°**, **volteo horizontal/vertical** y **zoom** (botones, rueda del ratón, doble clic y arrastrar).
3. **Panel derecho con 2 pestañas limpias:**
   - **Pestaña `Datos EXIF`:** edita **Autor**, **Título**, **Fecha de captura**, **Etiquetas**, **Comentarios**, **Copyright** y **Calificación (1–5 estrellas)** sin pérdida de calidad (individual o en lote), además de mostrar información de cámara. Atajo `Ctrl+S`.
   - **Pestaña `Editar foto`:** 8 ajustes en tiempo real (**Brillo**, **Exposición**, **Contraste**, **Luces**, **Sombras**, **Saturación**, **Temperatura** y **Nitidez**), **Recortar** interactivo (`Libre`, `4:3`, `16:9`, `1:1`), botón **Antes / Después** (*Mantener presionado: Ver original*) y guardado en copia o sobrescritura conservando EXIF.
4. **Marca de agua en bloque con vista previa en vivo:**
   - Vista previa instantánea sobre la foto actual antes de aplicar al bloque.
   - Posición (4 esquinas, centro o mosaico diagonal), tamaño, color y opacidad.
   - Guarda copias en la subcarpeta `con_marca\` por defecto para no alterar las originales.
5. **Optimizador de RAM para PCs con poca memoria (`⚡ RAM`):**
   - **1 clic en `⚡ RAM`:** libera memoria inactiva del sistema al instante sin cerrar ventanas y muestra cuántos MB quedaron disponibles.
   - **Menú `⚙ Opciones` → `Liberar RAM y cerrar apps pesadas...`** (o `Shift + Clic` en `⚡ RAM`): lista las apps abiertas ordenadas por consumo de RAM (excluyendo siempre procesos de Windows) para cerrarlas de forma segura respetando documentos abiertos.
6. **Integración opcional en Windows (`⚙ Opciones`):**
   - Agrega o quita **"Abrir con FotoExif"** del clic derecho de Windows en carpetas y fotos `.jpg`/`.jpeg` sin requerir permisos de administrador.
   - Recuerda automáticamente tu última carpeta, tema, tamaño de letra y configuración de marca de agua.

## Uso rápido en Windows 10

1. Descarga **`FotoExif.exe`** desde la sección **[Releases](../../releases/latest)**.
2. Cópialo al Escritorio o a cualquier carpeta y haz doble clic.
3. *(Si Windows SmartScreen muestra un aviso porque el ejecutable no tiene firma comercial, haz clic en **"Más información"** → **"Ejecutar de todas formas"**).*

## Compilación desde código fuente (Linux / MinGW-w64)

```bash
sudo apt-get install g++-mingw-w64-x86-64
make test      # Ejecuta las pruebas unitarias del motor EXIF e imagen
make windows   # Genera dist/FotoExif.exe (64-bit, totalmente estático)
```
