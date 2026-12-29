# Phone & TV Web 3D — YouTube, TikTok & Twitch for GTA VI

Turn Jason/Lucia's **3D in-game phone** and **any in-game TV** into a real Smart TV running live **YouTube**, **TikTok**, and **Twitch** rendered directly onto the 3D surfaces inside GTA VI (no floating windows over the game).

---

## English

### Features (v1.1.0)
- **Background TV Mode ("Leave TV On")**: Short-tap `B` while watching TV apps to release controls (hiding the HUD & cursor) and walk around the house freely while YouTube, Twitch, or TikTok keeps playing live on the TV screen! Hold `B` (~0.55s) or press `F8`/`Esc` to turn the TV off completely. Focus the TV with `LT` and press `B` (`CONTROL TV`) to resume control instantly without reloading, or `X` to turn it off.
- **Indoor Distance Volume & Auto-Off**: Audio attenuates smoothly as you walk further from the TV inside the house, and automatically shuts down the TV & WebView2 if you walk >22 m away (leaving the house) for 0% idle RAM/CPU.
- **Native 3D Phone Integration (`512×1024`)**: Adds YouTube, TikTok, and Twitch icons directly to the GTA VI phone home screen. Renders the real web apps on the 3D phone glass and returns cleanly to the phone icons on `B` without stowing the phone or flashing native apps.
- **In-Game Smart TV (`1280×722` 16:9)**: Walk up to any TV (safehouse, hotels, etc.), focus it with `LT`, and press `B` (`APPS`) to stream YouTube, TikTok, or Twitch directly onto the TV screen inside the game world.
- **In-TV Fullscreen (YouTube)**: Expand YouTube videos to fill the entire in-game TV screen with `X` / `F` (includes an **Auto-Fullscreen** toggle in the VISE menu).
- **GTA VI Native-Style HUD Prompts**: Uses VISE `ui_kit` bottom-right prompts (Select, Pause/Resume, Fullscreen, Volume, Next Channel `RB`, Back `B`), plus a dynamic `APPS [B]` prompt on `LT` focus that positions cleanly above `VER [R]` (TV ON) or `INSPECCIONAR [R]` (TV OFF).
- **Smart TV Volume OSD (`0–100`)**: Smooth perceptual audio curve with hold-repeat `D-Pad Left / Right` control and a clean mute indicator icon.
- **Fast Channel Switching**: Press `RB` (`R1`) while watching TV apps to cycle channels (`YouTube → Twitch → TikTok → YouTube`).
- **Real Accounts & Persistent Sessions**: Includes a native Windows login popup from the VISE menu (`F4`) to sign into YouTube, TikTok, or Twitch without browser blocks. Uses trusted Chromium CDP mouse events (so TikTok likes save to your real account) and persists cookies/logins on disk.
- **On-Demand WebView2 (0% Idle Overhead)**: Spawns **zero** Chromium processes at game boot (safe for 16 GB RAM PCs and Tequila Native), creates only the active WebView2 on demand when opening an app or TV, and closes it completely when exiting.
- **Bilingual (English / Español)**: Switch languages live from the VISE menu (`F4`).

### Requirements
- **VISE `v1.1.0+`** (tested on **`v1.2.0`**).
- **Microsoft Edge WebView2 Runtime** (pre-installed on Windows 11).

### Installation
1. Download and extract **`PhoneTV-Web3D-v1.1.0.zip`**.
2. Copy the **`plugins`** and **`scripts`** folders into your VISE folder:
   - **LarpMoreBetter:** `LarpMoreBetter\bin\`
     - `bin\plugins\phone_web.asi`
     - `bin\plugins\WebView2Loader.dll`
     - `bin\scripts\phone_web.luau`
     - `bin\scripts\phone_web\youtube.png`, `tiktok.png`, `twitch.png`
   - **Tequila:** `Tequila\mods\`
     - `mods\plugins\phone_web.asi`
     - `mods\plugins\WebView2Loader.dll`
     - `mods\scripts\phone_web.luau`
     - `mods\scripts\phone_web\youtube.png`, `tiktok.png`, `twitch.png`
3. Launch the game normally.

### Controls
- **Focus TV (`LT` near a TV):** `B` = Open Apps / Resume Control (`CONTROL TV`), `X` = Turn Off TV (when apps are playing).
- **TV Mode (Gamepad):**
  - `Left Stick` = Cursor
  - `A` = Click / Double-tap (Like)
  - `Y` = Pause / Resume
  - `X` = Fullscreen (YouTube in-TV)
  - `RB` (`R1`) = Next Channel (`YouTube → Twitch → TikTok`)
  - `D-Pad Left / Right` = Volume Down / Up (`0–100`)
  - `B` (short tap) = Leave TV playing in background (walk around the house!)
  - `B` (hold ~0.55s) = Turn TV off completely
- **TV Mode (Keyboard):** `F` = Fullscreen (YouTube), `F6` / `F7` = Next Channel, `F5` / `F8` = TV Off, `Esc` = Close.
- **Typing Mode (Keyboard):** Press `T` while any Phone or TV app is open to type in search bars without triggering game controls (press `Esc` to exit Typing Mode).
- **3D Phone:** Select YouTube / TikTok / Twitch on the phone grid (`F10` / `F11` / `F12` shortcuts) → `B` returns to the phone icon grid without stowing the phone.
- **VISE Menu (`F4`):** Language toggle (EN/ES), Windows Login Popups (YouTube/TikTok/Twitch), Spawn Smart TV in front of you, Auto-Fullscreen, and Volume controls.

### Logging In (Optional)
Open the VISE Menu (`F4`) → **Phone & TV Web 3D** → choose **Login: YouTube / TikTok / Twitch (Windows Window)**. Sign in inside the popup window, close it, and your session persists automatically in `%LOCALAPPDATA%\GTA6PhoneWeb\WebView2`.

### Building from Source
Requires **LLVM-MinGW** (`x86_64-w64-mingw32-clang++`), the **VISE SDK** headers, and the **Microsoft.Web.WebView2** native headers:

```powershell
x86_64-w64-mingw32-clang++.exe -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter -shared `
  -static-libgcc -static-libstdc++ "-Wl,-Bstatic" -lwinpthread "-Wl,-Bdynamic" `
  -I"<VISE_SDK>/include" -I"<WEBVIEW2_SDK>/build/native/include" `
  src/phone_web.cpp -o plugins/phone_web.asi `
  -lole32 -lshell32 -luser32 -lgdi32 -luuid -lwindowscodecs
```

---

## Español

¡Convierte el **teléfono 3D** de Jason/Lucía y **cualquier televisión dentro de GTA VI** en una Smart TV real con **YouTube, TikTok y Twitch en vivo**!

### Características principales (v1.1.0)
- **TV en Segundo Plano (dejarla prendida)**: un toque corto a `B` suelta los controles (oculta el HUD y el cursor) para caminar libre por la casa mientras YouTube, Twitch o TikTok sigue reproduciéndose en la TV. Mantén `B` (~0.55 s) o presiona `F8`/`Esc` para apagarla por completo. Al enfocarla con `LT`, presiona `B` (`CONTROLAR TV`) para retomar el control al instante sin recargar el video (o `X` para apagarla).
- **Volumen por distancia y auto-apagado**: el audio baja suavemente al alejarte a otra habitación y la TV (junto con WebView2) se apaga sola si sales de la casa (>22 m) para mantener 0% consumo en reposo.
- **Teléfono 3D nativo (`512×1024`)**: añade los íconos de YouTube, TikTok y Twitch directamente a la pantalla de inicio del teléfono del juego. Al salir con `B` regresas directo a los íconos sin guardar el celular ni mostrar apps nativas.
- **Smart TV dentro del juego (`1280×722` 16:9)**: acércate a cualquier televisor (casa segura, hoteles, etc.), enfócalo con `LT` y presiona `B` (`APPS`) para ver YouTube, TikTok o Twitch directamente en la pantalla de la TV.
- **Pantalla completa en TV (YouTube)**: expande el video para llenar la pantalla del televisor del juego con `X` / `F` (con opción de **Auto-Fullscreen** en el menú VISE).
- **Botones HUD estilo nativo de GTA VI**: prompts abajo a la derecha mediante `ui_kit` y botón dinámico `APPS [B]` al enfocar con `LT` (se acomoda arriba de `VER [R]` cuando la TV está encendida o arriba de `INSPECCIONAR [R]` cuando está apagada).
- **Barra de volumen Smart TV (`0–100`)**: control gradual con `D-Pad Izq / Der` e indicador de silencio (mute).
- **Cambio rápido de canal**: presiona `RB` (`R1`) para cambiar entre `YouTube → Twitch → TikTok`.
- **Modo Escritura (Teclado)**: presiona `T` mientras tienes una app abierta en el teléfono o la TV para escribir en el buscador sin activar los controles del juego (presiona `Esc` para salir del modo escritura).
- **Inicia sesión con tu cuenta real**: ventana de login nativa en Windows desde el menú VISE (`F4`), clics confiables vía Chromium CDP (likes reales en TikTok) y sesiones persistentes en disco.
- **WebView2 bajo demanda (0% consumo en reposo)**: no abre ningún proceso de Chromium al arrancar el juego; se abre solo al entrar a una app o a la TV y se cierra por completo al salir (ideal para 16 GB de RAM y compatible con Tequila Native y LarpMoreBetter).
- **Bilingüe (Español / English)**: cambiable en vivo desde el menú VISE (`F4`).

### Requisitos e instalación
- **VISE `v1.1.0+`** (probado en **`v1.2.0`**) y **Microsoft Edge WebView2 Runtime** (incluido en Windows 11).
- Extrae **`PhoneTV-Web3D-v1.1.0.zip`** y copia las carpetas `plugins` y `scripts` dentro de:
  - **LarpMoreBetter:** `LarpMoreBetter\bin\`
  - **Tequila:** `Tequila\mods\`
- Para iniciar sesión en tus cuentas: abre **VISE (`F4`) → Phone & TV Web 3D → Login: YouTube / TikTok / Twitch (Ventana de Windows)**.

---

## Author, Credits & AI Disclosure

- **Author:** yisusmango
- **Discord:** yisusmango
- **GTA6-Mods:** zMngo

### Credits
- **[VISE](https://github.com/letilav0/VISE)** — Plugin host ABI, Luau scripting runtime, `ui_kit` HUD framework, and native game/phone/event hooks.
- **Microsoft Edge WebView2** — Embedded Chromium browser runtime, native SDK (`WebView2Loader.dll`), and Chromium DevTools Protocol (CDP) input integration.

### AI Disclosure
AI tools were used to assist in the development, debugging, and documentation of this mod.

### License
Released under the **MIT License** — see [LICENSE](LICENSE).

---

## Autor, Créditos y Uso de IA

- **Autor:** yisusmango
- **Discord:** yisusmango
- **GTA6-Mods:** zMngo

### Créditos
- **[VISE](https://github.com/letilav0/VISE)** — ABI de host de plugins, entorno Luau, framework HUD `ui_kit` y hooks nativos del juego, teléfono y eventos.
- **Microsoft Edge WebView2** — Motor Chromium embebido, SDK nativo (`WebView2Loader.dll`) e integración de entrada mediante Chromium DevTools Protocol (CDP).

### Uso de IA
Se utilizaron herramientas de inteligencia artificial como asistencia para el desarrollo, depuración y documentación de este mod.

### Licencia
Publicado bajo la **Licencia MIT** — ver [LICENSE](LICENSE).
