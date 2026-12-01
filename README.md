# VOCAL LIVE

Un «DAW para cantar» en directo en Windows: micro → plugins VST3 en un patcher de nodos → cascos y Discord.

- Motor en JUCE 8 (C++), audio por ASIO con poca latencia (~14-16 ms a 48 kHz / 128 muestras con una Focusrite Solo).
- Interfaz en HTML/CSS dentro de la app (WebView2).
- Para Discord: la salida va a VB-Cable y en Discord el micro es `CABLE Output`, con supresión de ruido, eco y ganancia automática apagados.

## Compilar

Requisitos: Visual Studio 2022 (carga «Desarrollo para escritorio con C++»), CMake ≥ 3.22 y Git.

Las dependencias no van en el repo. Ponlas en `third_party/`:

| Carpeta | Qué es | De dónde |
|---|---|---|
| `third_party/JUCE` | JUCE 8.0.4 | `git clone --branch 8.0.4 https://github.com/juce-framework/JUCE third_party/JUCE` |
| `third_party/asiosdk` | Steinberg ASIO SDK 2.3.4 | descarga oficial de Steinberg (developer.steinberg.help) |
| `third_party/webview2pkg` | paquete NuGet `Microsoft.Web.WebView2` | nuget.org, descomprimido en esa carpeta |

Después:

```
build_windows.bat
```

El ejecutable queda en `build\VocalLive_artefacts\Release\VOCAL LIVE.exe`; la carpeta `ui` va a su lado.

## Licencia

AGPL-3.0, porque usa JUCE 8 (AGPLv3) y el SDK de ASIO (licencia dual GPLv3 / propietaria).
