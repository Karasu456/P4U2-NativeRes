@echo off
cd /d "%~dp0"
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath`) do set VSDIR=%%i
if not defined VSDIR set VSDIR=C:\Program Files\Microsoft Visual Studio\2022\Community
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
python -I gen_shaders.py || exit /b 1
if not exist obj mkdir obj
set OPT=/nologo /c /O2 /W3 /sdl /MT /guard:cf /Foobj\
cl %OPT% nativeres.c || exit /b 1
cl %OPT% /GR- /Iimgui /DIMGUI_USER_CONFIG=\"../menu_config.h\" menu.cpp imgui\imgui.cpp imgui\imgui_draw.cpp imgui\imgui_tables.cpp imgui\imgui_widgets.cpp || exit /b 1
link /nologo /DLL /OUT:d3d9.dll /guard:cf /DEPENDENTLOADFLAG:0x800 /DEF:d3d9.def /IMPLIB:obj\d3d9.lib obj\*.obj user32.lib kernel32.lib dxguid.lib || exit /b 1
python -I check_dll.py d3d9.dll || (del d3d9.dll & exit /b 1)
