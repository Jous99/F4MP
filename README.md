<!-- Language: English (top) · Español (below) -->

<div align="center">

<img src="docs/logo/f4mp_256.png" alt="F4MP" width="160">

# F4MP — Fallout 4 Multiplayer

**A multiplayer mod for Fallout 4 Next-Gen & Anniversary Edition, built as an F4SE plugin on CommonLibF4.**

![Status](https://img.shields.io/badge/status-pre--alpha-orange)
![Game](https://img.shields.io/badge/Fallout%204-1.10.980%2B%20%7C%201.11.x-2b5d34)
![Client](https://img.shields.io/badge/client-F4SE%20%2B%20CommonLibF4-blue)
![Server](https://img.shields.io/badge/server-Windows%20%7C%20Linux%20%7C%20Docker-informational)
![License](https://img.shields.io/badge/license-GPL--3.0--or--later-blue)

[English](#english) · [Español](#español)

</div>

---

<a name="english"></a>

## Overview

F4MP brings multiplayer to Fallout 4. It is a ground-up revival of the original F4MP project (abandoned in 2021),
rewritten for the current game versions.

The long-term goal is two modes on one foundation:

- **Co-op** — a small group sharing one world and one story.
- **Free-roam** — a persistent world on a dedicated host, in the spirit of NV:MP.

> [!WARNING]
> F4MP is in **early development**. It is playable for testing, but it is not yet a complete multiplayer experience.
> Expect bugs, and keep backups of your saves.

## Features

| Area | Status |
|------|--------|
| Loads as an F4SE plugin (CommonLibF4, version-independent) | ✅ |
| In-game menu (F4SE Menu Framework, key `]`) | ✅ |
| Dedicated relay server (Windows, Linux, Docker) with admin console and master-server heartbeat | ✅ |
| Remote players rendered as in-world bodies with smooth interpolation | ✅ |
| Player animation sync: walk, run, sprint, sneak, jump, weapon drawn | ✅ |
| Clean disconnect handling | ✅ |
| NPC sync, host-authoritative: position and animation | ✅ |
| NPC death sync | 🟡 Testing |
| NPC health and damage | ⬜ |
| Per-player appearance | ⬜ |
| Equipment, weapons and combat | ⬜ |
| Quest sync and dedicated host | ⬜ |

The full plan lives in [`docs/ROADMAP.md`](docs/ROADMAP.md).

## Installation (players)

**Requirements:** Fallout 4 **Next-Gen (1.10.980+)** or **Anniversary (1.11.x)** on Steam.
Game Pass / Microsoft Store versions are not supported, because F4SE does not run on them.

Install these mods in order:

| Mod | Purpose | Link |
|-----|---------|------|
| F4SE | Loads the plugin. Start the game with `f4se_loader.exe`. | [f4se.silverlock.org](https://f4se.silverlock.org) |
| Address Library for F4SE | Game addresses for your exact version. | [Nexus Mods](https://www.nexusmods.com/fallout4/mods/47327) |
| F4SE Menu Framework | Draws the in-game menu. | [Nexus Mods](https://www.nexusmods.com/fallout4/mods/105090) |
| **F4MP** | `F4MPClient.dll` → `Data\F4SE\Plugins\`; runtime DLLs next to `Fallout4.exe`. | Releases |

> [!IMPORTANT]
> Every player must run the **same game version**, the **same F4MP build** and the **same load order**.
> NPCs are matched between machines by FormID, and different mods change those IDs.

**Playing:** start the server, launch the game with `f4se_loader.exe`, load a save, press `]` and connect.

## Building from source

### Client (`client-ng/`)

Requirements: **Visual Studio 2022** ("Desktop development with C++"), **xmake** and **Git**.
On a new PC, run `instalar_dependencias.bat` once: it installs all three with `winget`.

```bat
git clone --recursive <repo-url>
build_client.bat
```

`build_client.bat` finds Visual Studio and your Fallout 4 install automatically, compiles the plugin and deploys it
to `Data\F4SE\Plugins\`. It reports a failure if the compiler output contains errors, and tells you whether the
deployed DLL is actually new. Full guide: [`client-ng/SETUP.md`](client-ng/SETUP.md).

**Keeping a second PC in sync:** double-click `actualizar.bat`. It checks the game is closed, runs `git pull`,
updates the submodules, then builds and installs the client.

### Server (`server/`)

| Platform | Steps |
|----------|-------|
| Windows | Visual Studio 2022 with C++ and CMake. Dependencies are vendored in `third_party/win-x64/`. Run `build_server.bat`. |
| Linux | CMake, a C++17 compiler and `libgamenetworkingsockets-dev libspdlog-dev libcurl4-openssl-dev`. Run `./build_server_linux.sh`. |
| Docker | `docker compose up -d` (exposes `7779/udp`). |

On first run the server creates `config.json` (IP, port, `player-limit`, `server-name`, `master-server`, `tick-rate`).
See [`server/README.md`](server/README.md).

> [!NOTE]
> Network structs are duplicated in `client-ng/src/network/NetworkClient.h` and the server. If you change one,
> change both and rebuild **client and server**.

## Architecture

```
  Player A (Fallout 4 + F4MP plugin)            Player B (Fallout 4 + F4MP plugin)
            │                                              │
            │        UDP 7779 · GameNetworkingSockets      │
            └──────────────►  F4MP Server  ◄───────────────┘
                         (relay, no game engine)
```

- **Client** — an F4SE plugin inside each player's game. It reads and drives the game through CommonLibF4 and
  talks to the network. Remote players are spawned bodies moved with interpolated `SetPosition`. Their animation is
  driven by setting `bIsSynced` on the animation graph, so the graph honors the speed and state we give it.
- **Server** — a lightweight relay. It tracks connections and forwards messages; it does not simulate anything.
- **Host-authoritative world** — because the server has no game engine, one client (the host) is the source of
  truth for NPCs. Other clients find the **same NPC in their own world by FormID** and drive it to the host's
  state. This avoids duplicate NPCs.
- **Protocol** — binary messages: `[type(2) | size(4) | timestamp(8)][payload]`.

## Repository layout

| Path | Contents |
|------|----------|
| `client-ng/` | Active client (F4SE plugin, xmake). CommonLibF4 is a submodule in `client-ng/lib/`. |
| `server/` | Dedicated relay server (CMake + Ninja). |
| `tools/simulator/` | Bot simulator for testing without the game. |
| `docs/` | Roadmap, checklist and notes. |
| `client/` | Legacy client (deprecated, kept for reference). |

## Known limitations

- Every remote player currently uses your own character's appearance.
- No inventory, equipment, combat or quest sync yet.
- No anti-cheat.

## License

F4MP is licensed under [GPL-3.0-or-later](LICENSE) with the [Modding Exception and GPL-3.0 Linking Exception](EXCEPTIONS),
the same terms as [CommonLibF4](https://github.com/libxse/commonlibf4), which the client links against.

In short: you can use, modify and share F4MP freely, but if you distribute a modified version you must publish its
source code under the same license. The exceptions allow F4MP to work with Fallout 4 and with mods or libraries under
other licenses.

The original F4MP code was released into the public domain (Unlicense), which allows this relicensing.

## Credits

Original F4MP team (Alin Octavian, Benjamin Kyd) · [CommonLibF4](https://github.com/libxse/commonlibf4) (libxse) ·
F4SE Menu Framework (DCCStudios) · [GameNetworkingSockets](https://github.com/ValveSoftware/GameNetworkingSockets) (Valve) ·
[spdlog](https://github.com/gabime/spdlog) · [nlohmann/json](https://github.com/nlohmann/json).

---

<a name="español"></a>

<div align="center">

# F4MP — Fallout 4 Multijugador

**Un mod multijugador para Fallout 4 Next-Gen y Anniversary Edition, hecho como plugin de F4SE sobre CommonLibF4.**

[English](#english) · [Español](#español)

</div>

## Descripción

F4MP añade multijugador a Fallout 4. Es una reconstrucción desde cero del F4MP original (abandonado en 2021),
reescrita para las versiones actuales del juego.

El objetivo a largo plazo son dos modos sobre la misma base:

- **Co-op**: un grupo pequeño que comparte mundo e historia.
- **Mundo libre**: un mundo persistente en un host dedicado, al estilo de NV:MP.

> [!WARNING]
> F4MP está en **desarrollo temprano**. Se puede jugar para probar, pero todavía no es una experiencia
> multijugador completa. Habrá fallos: haz copia de tus partidas.

## Funcionalidades

| Área | Estado |
|------|--------|
| Carga como plugin de F4SE (CommonLibF4, independiente de la versión) | ✅ |
| Menú in-game (F4SE Menu Framework, tecla `]`) | ✅ |
| Servidor relay dedicado (Windows, Linux, Docker) con consola de administración y heartbeat al master server | ✅ |
| Jugadores remotos como cuerpos en el mundo, con interpolación suave | ✅ |
| Animaciones de jugador: andar, correr, sprint, sigilo, saltar, arma en mano | ✅ |
| Desconexión limpia | ✅ |
| Sync de NPCs, host autoritativo: posición y animación | ✅ |
| Sync de muerte de NPCs | 🟡 En pruebas |
| Vida y daño de NPCs | ⬜ |
| Apariencia de cada jugador | ⬜ |
| Equipo, armas y combate | ⬜ |
| Sync de misiones y host dedicado | ⬜ |

El plan completo está en [`docs/ROADMAP.md`](docs/ROADMAP.md).

## Instalación (jugadores)

**Requisitos:** Fallout 4 **Next-Gen (1.10.980+)** o **Anniversary (1.11.x)** en Steam.
Las versiones de Game Pass / Microsoft Store no sirven, porque F4SE no funciona en ellas.

Instala estos mods en este orden:

| Mod | Para qué | Enlace |
|-----|----------|--------|
| F4SE | Carga el plugin. Arranca el juego con `f4se_loader.exe`. | [f4se.silverlock.org](https://f4se.silverlock.org) |
| Address Library for F4SE | Direcciones del juego para tu versión exacta. | [Nexus Mods](https://www.nexusmods.com/fallout4/mods/47327) |
| F4SE Menu Framework | Dibuja el menú in-game. | [Nexus Mods](https://www.nexusmods.com/fallout4/mods/105090) |
| **F4MP** | `F4MPClient.dll` → `Data\F4SE\Plugins\`; DLLs de runtime junto a `Fallout4.exe`. | Releases |

> [!IMPORTANT]
> Todos los jugadores deben tener la **misma versión del juego**, el **mismo build de F4MP** y los **mismos mods**.
> Los NPCs se emparejan entre máquinas por FormID, y otros mods cambian esos IDs.

**Para jugar:** arranca el servidor, abre el juego con `f4se_loader.exe`, carga una partida, pulsa `]` y conéctate.

## Compilar desde el código

### Cliente (`client-ng/`)

Requisitos: **Visual Studio 2022** ("Desarrollo para el escritorio con C++"), **xmake** y **Git**.
En un PC nuevo, ejecuta una vez `instalar_dependencias.bat`: instala los tres con `winget`.

```bat
git clone --recursive <url-del-repo>
build_client.bat
```

`build_client.bat` encuentra solo Visual Studio y tu Fallout 4, compila el plugin y lo copia a `Data\F4SE\Plugins\`.
Marca la compilación como fallida si hay errores del compilador, y te dice si el DLL instalado es realmente nuevo.
Guía completa: [`client-ng/SETUP.md`](client-ng/SETUP.md).

**Mantener al día un segundo PC:** doble clic en `actualizar.bat`. Comprueba que el juego esté cerrado, hace
`git pull`, actualiza los submódulos y compila e instala el cliente.

### Servidor (`server/`)

| Plataforma | Pasos |
|------------|-------|
| Windows | Visual Studio 2022 con C++ y CMake. Las dependencias ya vienen en `third_party/win-x64/`. Ejecuta `build_server.bat`. |
| Linux | CMake, un compilador C++17 y `libgamenetworkingsockets-dev libspdlog-dev libcurl4-openssl-dev`. Ejecuta `./build_server_linux.sh`. |
| Docker | `docker compose up -d` (abre `7779/udp`). |

La primera vez el servidor crea `config.json` (IP, puerto, `player-limit`, `server-name`, `master-server`, `tick-rate`).
Ver [`server/README.md`](server/README.md).

> [!NOTE]
> Los structs de red están duplicados en `client-ng/src/network/NetworkClient.h` y en el servidor. Si cambias uno,
> cambia el otro y recompila **cliente y servidor**.

## Arquitectura

```
  Jugador A (Fallout 4 + plugin F4MP)           Jugador B (Fallout 4 + plugin F4MP)
            │                                              │
            │        UDP 7779 · GameNetworkingSockets      │
            └──────────────►  Servidor F4MP  ◄─────────────┘
                         (relay, sin motor de juego)
```

- **Cliente**: un plugin de F4SE dentro del juego de cada jugador. Lee y controla el juego con CommonLibF4 y habla
  con la red. Los jugadores remotos son cuerpos que se mueven con `SetPosition` interpolado. Su animación se controla
  activando `bIsSynced` en el grafo de animación, para que respete la velocidad y el estado que le damos.
- **Servidor**: un relay ligero. Gestiona las conexiones y reenvía mensajes; no simula nada.
- **Mundo con host autoritativo**: como el servidor no tiene motor de juego, un cliente (el host) es la "verdad"
  para los NPCs. Los demás clientes buscan **el mismo NPC en su propio mundo por FormID** y lo llevan al estado del
  host. Así no hay NPCs duplicados.
- **Protocolo**: mensajes binarios `[tipo(2) | tamaño(4) | timestamp(8)][datos]`.

## Estructura del repositorio

| Ruta | Contenido |
|------|-----------|
| `client-ng/` | Cliente activo (plugin F4SE, xmake). CommonLibF4 es un submódulo en `client-ng/lib/`. |
| `server/` | Servidor relay dedicado (CMake + Ninja). |
| `tools/simulator/` | Simulador de bots para probar sin el juego. |
| `docs/` | Hoja de ruta, checklist y notas. |
| `client/` | Cliente antiguo (en desuso, se conserva como referencia). |

## Limitaciones conocidas

- Todos los jugadores remotos usan de momento la apariencia de tu propio personaje.
- Aún no hay sync de inventario, equipo, combate ni misiones.
- Sin anti-cheat.

## Licencia

F4MP se distribuye bajo [GPL-3.0-or-later](LICENSE) con la [Modding Exception y la GPL-3.0 Linking Exception](EXCEPTIONS),
los mismos términos que [CommonLibF4](https://github.com/libxse/commonlibf4), con la que se enlaza el cliente.

En resumen: puedes usar, modificar y compartir F4MP libremente, pero si distribuyes una versión modificada debes
publicar su código fuente con la misma licencia. Las excepciones permiten que F4MP funcione con Fallout 4 y con mods
o librerías que usen otras licencias.

El código original de F4MP era de dominio público (Unlicense), lo que permite este cambio de licencia.

## Créditos

Equipo original de F4MP (Alin Octavian, Benjamin Kyd) · [CommonLibF4](https://github.com/libxse/commonlibf4) (libxse) ·
F4SE Menu Framework (DCCStudios) · [GameNetworkingSockets](https://github.com/ValveSoftware/GameNetworkingSockets) (Valve) ·
[spdlog](https://github.com/gabime/spdlog) · [nlohmann/json](https://github.com/nlohmann/json).
