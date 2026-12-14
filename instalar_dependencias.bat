@echo off
setlocal
title F4MP - Instalar herramientas de desarrollo
cd /d "%~dp0"

REM =====================================================================
REM  Instala (UNA sola vez por PC) lo necesario para compilar F4MP:
REM    - Git                      -> descargar/actualizar el codigo
REM    - xmake                    -> compila el cliente (client-ng)
REM    - Visual Studio Build Tools 2022 con C++ (+ CMake, Ninja y el SDK de
REM      Windows)                 -> el compilador que usan cliente y servidor
REM  Usa "winget", el instalador de programas que trae Windows 10/11.
REM  Lo que ya este instalado se salta.
REM
REM  NO instala los mods del juego (F4SE, Address Library, Menu Framework):
REM  esos se descargan a mano, ver README.md.
REM =====================================================================

echo ==================================================
echo   F4MP - Instalar herramientas de desarrollo
echo ==================================================
echo.
echo   Puede tardar un rato (Visual Studio Build Tools
echo   pesa varios GB). Si Windows pide permiso de
echo   administrador, acepta.
echo ==================================================
echo.

where winget >nul 2>&1
if errorlevel 1 goto :no_winget

set "FALLOS="

REM --- 1. Git ---
where git >nul 2>&1
if errorlevel 1 (
    echo [1/3] Instalando Git...
    winget install --id Git.Git -e --source winget --accept-package-agreements --accept-source-agreements
    if errorlevel 1 set "FALLOS=%FALLOS% Git"
) else (
    echo [1/3] Git ya esta instalado.
)
echo.

REM --- 2. xmake ---
where xmake >nul 2>&1
if errorlevel 1 (
    echo [2/3] Instalando xmake...
    winget install --id Xmake-io.Xmake -e --source winget --accept-package-agreements --accept-source-agreements
    if errorlevel 1 set "FALLOS=%FALLOS% xmake"
) else (
    echo [2/3] xmake ya esta instalado.
)
echo.

REM --- 3. Compilador de C++ (Visual Studio) ---
REM vswhere es la herramienta oficial para preguntar "hay algun Visual Studio con C++?".
REM Es la misma comprobacion que hacen build_client.bat y build_server.bat.
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSPATH="
if exist "%VSWHERE%" (
    for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
)
REM (la ruta se muestra FUERA del bloque: si contiene "(x86)", su ")" cerraria el bloque)
if defined VSPATH echo [3/3] Visual Studio con C++ ya esta instalado: "%VSPATH%"
if not defined VSPATH (
    echo [3/3] Instalando Visual Studio Build Tools 2022 con C++...
    echo       ^(es solo el compilador, sin el editor; tarda bastante^)
    REM --override pasa opciones al instalador de Visual Studio:
    REM   VCTools + includeRecommended = compilador C++, SDK de Windows, CMake y Ninja.
    REM   --passive = muestra el progreso pero no hace preguntas.
    winget install --id Microsoft.VisualStudio.2022.BuildTools -e --source winget --accept-package-agreements --accept-source-agreements --override "--passive --wait --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
    if errorlevel 1 set "FALLOS=%FALLOS% VisualStudio"
)
echo.

if defined FALLOS goto :fallos

echo ==================================================
echo   [OK] Herramientas listas.
echo.
echo   IMPORTANTE: cierra esta ventana y abre una nueva
echo   (los programas recien instalados no se ven en
echo   ventanas que ya estaban abiertas).
echo.
echo   Despues:
echo     1. git submodule update --init --recursive
echo     2. build_client.bat   (o actualizar.bat)
echo ==================================================
goto :end

:no_winget
echo [ERROR] No encuentro winget. Instala "Instalador de aplicacion" (App Installer)
echo         desde la Microsoft Store y vuelve a ejecutar este .bat
goto :end
:fallos
echo [ERROR] No se pudo instalar:%FALLOS%
echo         Revisa los mensajes de arriba. Si Windows pidio permiso y dijiste
echo         que no, vuelve a ejecutar este .bat y acepta.
goto :end

:end
echo.
pause
endlocal
