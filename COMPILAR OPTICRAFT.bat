@echo off
setlocal EnableExtensions
REM ============================================================================
REM  OptiCraft - compilar las ROMs de Nintendo DSi y de Nintendo DS con un clic.
REM
REM  Doble clic: compila las DOS ROMs:
REM     bin\OptiCraftDsi.nds   (DSi / 3DS en modo DSi, TWiLight Menu++)
REM     bin\OptiCraftDs.nds    (DS original / modo NTR, 4 MB, sin red: mas RAM libre)
REM     bin\OptiCraftDsNet.nds (DS original / modo NTR con Wi-Fi: LAN y Multijugador)
REM
REM  Desde una ventana de comandos, dentro de esta carpeta:
REM     "COMPILAR OPTICRAFT.bat" dsi     solo la ROM de DSi
REM     "COMPILAR OPTICRAFT.bat" ds      solo las 2 ROMs de DS (NTR: sin red y con red)
REM     "COMPILAR OPTICRAFT.bat" clean   borra la compilacion anterior
REM
REM  Lo unico que necesita el PC es Docker Desktop. Si no esta instalado, este
REM  archivo intenta instalarlo con winget (el instalador de Windows 10/11).
REM  Dentro de Docker se usa la imagen oficial de BlocksDS (compilador ARM,
REM  libnds, DSWiFi, ndstool), asi que no hay que instalar devkitARM ni nada mas.
REM
REM  La ROM de DS lleva sus texturas y sonidos DENTRO de la ROM. Para eso pon
REM  tu archivo assets.pak en esta misma carpeta (junto a este .bat) antes de
REM  compilar. Si no esta, se genera la ROM de DS sin datos
REM  (bin\OptiCraftDs_sin_datos.nds) y se explica como agregarlos.
REM  La ROM de DSi no lleva los datos dentro: lee sd:\OptiCraft\assets.pak
REM  (o la carpeta sd:\OptiCraft\data).
REM ============================================================================

cd /d "%~dp0"
set "IMAGE=skylyrac/blocksds:slim-latest"
set "MIRROR=mirror.gcr.io/skylyrac/blocksds:slim-latest"
set "NTR_ARGS=VARIANT_NAME=OptiCraftDs NTR_COMPAT=1 OPT=-Os EXTRA_DEFINES='-DDSI_NTR_BUILD=1 -DNO_NETWORK -DDSI_SAMPLE_PROFILER=0'"
set "NTR_NET_ARGS=VARIANT_NAME=OptiCraftDsNet NTR_COMPAT=1 NTR_NET=1 OPT=-Os EXTRA_DEFINES='-DDSI_NTR_BUILD=1 -DDSI_SAMPLE_PROFILER=0'"
set "BUILD_DSI=1"
set "BUILD_DS=1"
set "FAILED="

if /i "%~1"=="clean" goto :clean
if /i "%~1"=="dsi" set "BUILD_DS="
if /i "%~1"=="ds" set "BUILD_DSI="

echo.
echo ============================================================
echo   OptiCraft - compilador de ROMs (DSi y DS)
echo ============================================================
echo.

call :ensure_docker
if errorlevel 1 goto :fail
call :ensure_image
if errorlevel 1 goto :fail
call :check_sources
if errorlevel 1 goto :fail

if not exist "bin" mkdir "bin"
echo Usando %NUMBER_OF_PROCESSORS% nucleos del procesador.

if defined BUILD_DSI call :build_dsi
if defined BUILD_DS call :build_ds

echo.
echo ============================================================
if defined FAILED (
    echo  Hubo errores. Busca arriba las lineas que digan "error:".
    echo ============================================================
    goto :fail
)
echo  Listo. Las ROMs estan en: %CD%\bin
echo ============================================================
pause
exit /b 0

REM ---------------------------------------------------------------------------
:build_dsi
echo.
echo === Compilando la ROM de DSi (OptiCraftDsi.nds) ===
if exist "src\dsi\OptiCraftDsi.nds" del /q "src\dsi\OptiCraftDsi.nds"
docker run --rm -v "%CD%:/repo" -w /repo/src/dsi %IMAGE% bash -lc "make -j%NUMBER_OF_PROCESSORS% -f Makefile.game"
if not exist "src\dsi\OptiCraftDsi.nds" (
    echo [ERROR] No se genero OptiCraftDsi.nds.
    set "FAILED=1"
    exit /b 1
)
copy /y "src\dsi\OptiCraftDsi.nds" "bin\OptiCraftDsi.nds" >nul
echo [OK] bin\OptiCraftDsi.nds
exit /b 0

REM ---------------------------------------------------------------------------
:build_ds
echo.
echo === Compilando la ROM de DS original SIN red (OptiCraftDs.nds, modo NTR) ===
call :build_one_ds OptiCraftDs "%NTR_ARGS%"
echo.
echo === Compilando la ROM de DS original CON red (OptiCraftDsNet.nds: LAN / Multijugador) ===
call :build_one_ds OptiCraftDsNet "%NTR_NET_ARGS%"
exit /b 0

:build_one_ds
set "DSNAME=%~1"
if exist "src\dsi\%DSNAME%.nds" del /q "src\dsi\%DSNAME%.nds"
docker run --rm -v "%CD%:/repo" -w /repo/src/dsi %IMAGE% bash -lc "make -j%NUMBER_OF_PROCESSORS% -f Makefile.game %~2"
if not exist "src\dsi\%DSNAME%.nds" (
    echo [ERROR] No se genero %DSNAME%.nds.
    set "FAILED=1"
    exit /b 1
)
if exist "assets.pak" goto :pack_ds
copy /y "src\dsi\%DSNAME%.nds" "bin\%DSNAME%_sin_datos.nds" >nul
echo [AVISO] No hay assets.pak junto a este .bat: la ROM de DS se genero SIN
echo         texturas ni sonidos (bin\%DSNAME%_sin_datos.nds) y en la consola
echo         mostrara un mensaje de error. Copia tu assets.pak a esta carpeta y
echo         ejecuta otra vez: "COMPILAR OPTICRAFT.bat" ds
exit /b 0
:pack_ds
echo Metiendo assets.pak dentro de %DSNAME%.nds...
docker run --rm -v "%CD%:/repo" -w /repo %IMAGE% perl scripts/pack_ds_rom.pl src/dsi/%DSNAME%.nds assets.pak bin/%DSNAME%.nds
if not exist "bin\%DSNAME%.nds" (
    echo [ERROR] No se pudo meter assets.pak en %DSNAME%.nds.
    set "FAILED=1"
    exit /b 1
)
echo [OK] bin\%DSNAME%.nds (con texturas y sonidos)
exit /b 0

REM ---------------------------------------------------------------------------
:ensure_docker
where docker >nul 2>&1
if not errorlevel 1 goto :docker_running
echo Docker no esta instalado. Intentando instalar Docker Desktop con winget...
where winget >nul 2>&1
if errorlevel 1 goto :docker_manual
winget install -e --id Docker.DockerDesktop --accept-package-agreements --accept-source-agreements
echo.
echo Docker Desktop se instalo (o se intento instalar).
echo  1. Reinicia el PC si el instalador lo pide.
echo  2. Abre Docker Desktop y acepta sus terminos (la primera vez puede pedir WSL).
echo  3. Cuando diga "Engine running", vuelve a ejecutar este archivo.
exit /b 1
:docker_manual
echo [ERROR] No se encontro winget. Instala Docker Desktop a mano:
echo         https://www.docker.com/products/docker-desktop/
echo         y vuelve a ejecutar este archivo.
exit /b 1

:docker_running
docker info >nul 2>&1
if not errorlevel 1 exit /b 0
echo Docker no esta encendido. Intentando abrir Docker Desktop...
if exist "%ProgramFiles%\Docker\Docker\Docker Desktop.exe" start "" "%ProgramFiles%\Docker\Docker\Docker Desktop.exe"
set /a WAITED=0
:docker_wait
timeout /t 5 /nobreak >nul
docker info >nul 2>&1
if not errorlevel 1 (
    echo Docker esta listo.
    exit /b 0
)
set /a WAITED+=5
if %WAITED% LSS 180 goto :docker_wait
echo [ERROR] Docker no arranco. Abre Docker Desktop, espera a "Engine running"
echo         y vuelve a ejecutar este archivo.
exit /b 1

REM ---------------------------------------------------------------------------
:ensure_image
docker image inspect %IMAGE% >nul 2>&1
if not errorlevel 1 exit /b 0
echo Descargando la imagen de compilacion (solo la primera vez, es grande)...
docker pull %IMAGE%
if not errorlevel 1 exit /b 0
echo Docker Hub no respondio (limite de descargas). Probando el espejo de Google...
docker pull %MIRROR%
if errorlevel 1 (
    echo [ERROR] No se pudo descargar la imagen de compilacion. Revisa tu conexion.
    exit /b 1
)
docker tag %MIRROR% %IMAGE%
exit /b 0

REM ---------------------------------------------------------------------------
:check_sources
if not exist "external\zlib\zlib.h" (
    echo [ERROR] Falta la carpeta external\zlib ^(libreria de compresion^).
    echo         Descomprime el proyecto completo o ejecuta:
    echo         git submodule update --init external/zlib external/stb
    exit /b 1
)
if not exist "external\stb\stb_image.h" (
    echo [ERROR] Falta la carpeta external\stb ^(lector de imagenes^).
    echo         Descomprime el proyecto completo o ejecuta:
    echo         git submodule update --init external/zlib external/stb
    exit /b 1
)
exit /b 0

REM ---------------------------------------------------------------------------
:clean
echo Borrando la compilacion anterior...
if exist "src\dsi\build" rmdir /s /q "src\dsi\build"
if exist "src\dsi\arm7\build" rmdir /s /q "src\dsi\arm7\build"
del /q "src\dsi\OptiCraft*.nds" 2>nul
echo Listo.
pause
exit /b 0

:fail
echo.
pause
exit /b 1
