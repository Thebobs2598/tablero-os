@echo off
rem Doble clic para abrir el puente TOS. Para que arranque solo con Windows: Win+R, shell:startup, y pon ahi un acceso directo a este archivo.
cd /d "%~dp0"
title Puente TOS
node tos-puente.mjs
pause
