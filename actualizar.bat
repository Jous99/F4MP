@echo off
setlocal
title F4MP - Actualizar, compilar e instalar
cd /d "%~dp0"

REM =====================================================================
REM  Pensado para el SEGUNDO ordenador: deja el mod igual que el del PC
REM  principal en un solo doble clic.
REM    1. Comprueba que Fallout 4 esta cerrado (si no, el DLL esta bloqueado).
REM    2. Comprueba que no tienes cambios sin guardar (git pull los pisaria).
REM    3. git pull + submodulos (CommonLibF4).
REM    4. Compila el cliente con build_client.bat, que lo copia al juego.
REM    5. Avisa si el servidor ha cambiado (hay que recompilarlo tambien).
REM =====================================================================

echo ============================================
echo   F4MP - Actualizar + compilar + instalar
echo ============================================
echo.

where git >nul 2>&1
if errorlevel 1 goto :no_git

REM --- 1. Fallout 4 abierto? ---
tasklist /FI "IMAGENAME eq Fallout4.exe" 2>nul | find /I "Fallout4.exe" >nul
if not errorlevel 1 goto :game_running

REM --- 2. Cambios locales sin commit? ---
REM "git status --porcelain" imprime una linea por archivo cambiado; si sale algo, paramos.
set "DIRTY="
for /f "usebackq delims=" %%l in (`git status --porcelain --untracked-files=no`) do set "DIRTY=1"
if defined DIRTY goto :dirty

REM --- 3. Descargar lo nuevo ---
REM Guardamos el commit actual para luego saber que archivos han cambiado.
for /f "usebackq delims=" %%h in (`git rev-parse HEAD`) do set "OLD_HEAD=%%h"

echo [1/3] Descargando cambios (git pull)...
REM --ff-only: solo avanza si no hay conflictos. Si este PC tuviera commits propios
REM que el otro no tiene, para en vez de mezclar a ciegas.
git pull --ff-only
if errorlevel 1 goto :fail_pull

echo.
echo [2/3] Actualizando CommonLibF4 (submodulo)...
git submodule update --init --recursive client-ng/lib/commonlibf4
if errorlevel 1 goto :fail_sub

for /f "usebackq delims=" %%h in (`git rev-parse HEAD`) do set "NEW_HEAD=%%h"
if "%OLD_HEAD%"=="%NEW_HEAD%" (
    echo.
    echo   No habia cambios nuevos. Compilo igualmente por si acaso.
) else (
    echo.
    echo   Cambios nuevos:
    git log --oneline %OLD_HEAD%..%NEW_HEAD%
)

REM --- 4. Compilar e instalar el cliente ---
echo.
echo [3/3] Compilando e instalando el cliente...
echo.
call "%~dp0build_client.bat" nopause
if errorlevel 1 goto :fail_build

REM --- 5. Ha cambiado el servidor? ---
set "SERVER_CHANGED="
if not "%OLD_HEAD%"=="%NEW_HEAD%" (
    for /f "usebackq delims=" %%f in (`git diff --name-only %OLD_HEAD% %NEW_HEAD% -- server`) do set "SERVER_CHANGED=1"
)

echo.
echo ============================================
echo   [OK] Mod actualizado e instalado.
echo   Ya puedes abrir Fallout 4 (con F4SE).
if defined SERVER_CHANGED (
    echo.
    echo   OJO: tambien ha cambiado el SERVIDOR.
    echo   Si este PC hace de servidor, ejecuta build_server.bat
)
echo ============================================
goto :end


:no_git
echo [ERROR] No encuentro git. Instalalo con:  winget install Git.Git
goto :end
:game_running
echo [ERROR] Fallout 4 esta abierto. Cierralo y vuelve a ejecutar este .bat
echo         (con el juego abierto no se puede sustituir el DLL del mod).
goto :end
:dirty
echo [ERROR] Hay archivos modificados en este PC sin hacer commit:
git status --short --untracked-files=no
echo.
echo   Si no los necesitas, descartalos con:   git checkout -- .
echo   Si los quieres guardar:                 git stash
echo   y vuelve a ejecutar este .bat
goto :end
:fail_pull
echo [ERROR] Fallo el git pull (sin conexion, o este PC tiene commits que el otro no tiene).
goto :end
:fail_sub
echo [ERROR] Fallo la descarga de CommonLibF4 (submodulo).
goto :end
:fail_build
echo.
echo [ERROR] La compilacion fallo. El mod del juego NO se ha actualizado.
goto :end

:end
echo.
pause
endlocal
