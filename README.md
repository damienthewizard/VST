# Cuatro Pulsos (VST3)

## Compilar sin instalar nada (GitHub)
1. Crea una cuenta y un repositorio en github.com.
2. Sube el contenido de esta carpeta. Comprueba que se haya subido
   `.github/workflows/build.yml` (es una carpeta oculta). Si falta, créalo con
   "Add file > Create new file" usando esa ruta y pega su contenido.
3. En la pestaña Actions, espera a que termine "build" y descarga el archivo
   de tu sistema (Windows o macOS).

## Instalar
Copia la carpeta `Cuatro Pulsos.vst3` en:
- Windows: `C:\Program Files\Common Files\VST3`
- macOS: `/Library/Audio/Plug-Ins/VST3`

En macOS, si Ableton lo bloquea, ejecuta en Terminal:
`sudo xattr -dr com.apple.quarantine "/Library/Audio/Plug-Ins/VST3/Cuatro Pulsos.vst3"`

En Ableton: Settings > Plug-Ins > activa VST3 y pulsa Rescan.

## Compilar en tu ordenador
Necesitas CMake, Git y Visual Studio (Windows) o Xcode (macOS):

    cmake -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build --config Release

## Uso
Carga el plugin en una pista MIDI y pulsa Play en Ableton (sigue su tempo,
no necesita notas MIDI). Arrastra en las barras de cada paso para fijar su
fuerza; a cero, el paso calla. "Azar" genera un patrón nuevo.
