@echo off
cd /d "%~dp0.."
python store_cart.py && python -u handheld/ram.py && python handheld/keyboard.py
if errorlevel 1 pause
