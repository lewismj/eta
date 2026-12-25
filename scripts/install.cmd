@echo off
rem ── Eta Windows Installer ──────────────────────────────────────────
rem Thin wrapper that launches install.ps1 with -ExecutionPolicy Bypass
rem so users don't have to change their system execution policy.
rem
rem Usage:
rem   install.cmd                        (use bundle dir)
rem   install.cmd "C:\Program Files\Eta" (install to prefix)
rem   install.cmd -Cuda                  (also download the CUDA libtorch the driver supports)
rem   install.cmd -CudaBuild cu128       (that CUDA build: cu126, cu128 or cu130)
rem   install.cmd -NoCuda                (do not offer it)
rem   install.cmd -CudaOnly              (only the CUDA libtorch step, nothing else)
rem ────────────────────────────────────────────────────────────────────

setlocal
set "SCRIPT_DIR=%~dp0"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT_DIR%install.ps1" %*

