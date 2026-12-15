@echo off
setlocal enabledelayedexpansion

:: upload-release.cmd <tag> [--prerelease]
::
:: Tags, then uploads the release bundles built locally by build-release to
:: the GitHub release for <tag>:
::
::   1. If <tag> does not exist locally, tags the current HEAD (annotated;
::      the working tree must be clean, so the tag is what was built).
::   2. Pushes the tag to origin if it is not there yet.
::   3. Uploads to the existing release, replacing assets of the same name,
::      or creates the release on that tag with notes generated from the
::      commits.
::
:: Whichever bundles exist are uploaded:
::
::   dist\eta-<tag>-win-x64.zip            scripts\build-release.cmd -Version <tag>
::   dist\eta-<tag>-linux-x86_64.tar.gz    scripts/build-release.sh --version <tag>  (Linux / WSL)
::   dist\eta-sdk-<tag>-*                  the Eta SDK, built by the same scripts
::
:: Re-running replaces assets of the same name (--clobber).
::
:: Requires: gh CLI authenticated with write access to lewismj/eta
:: (gh auth login).  Ported from zeta's upload_windows_release.cmd.

if "%~1"=="" (
    echo Usage: scripts\upload-release.cmd ^<tag^> [--prerelease]
    echo Example: scripts\upload-release.cmd v0.1.6
    echo Example: scripts\upload-release.cmd v0.2.0-beta --prerelease
    exit /b 1
)

set "TAG=%~1"
set "PRERELEASE_FLAG="
if /i "%~2"=="--prerelease" set "PRERELEASE_FLAG=--prerelease"

set "REPO=lewismj/eta"
for %%i in ("%~dp0..") do set "REPO_ROOT=%%~fi"
set "WIN_ZIP=%REPO_ROOT%\dist\eta-%TAG%-win-x64.zip"
set "LINUX_TGZ=%REPO_ROOT%\dist\eta-%TAG%-linux-x86_64.tar.gz"
set "WIN_SDK_ZIP=%REPO_ROOT%\dist\eta-sdk-%TAG%-win-x64.zip"
set "LINUX_SDK_TGZ=%REPO_ROOT%\dist\eta-sdk-%TAG%-linux-x86_64.tar.gz"

:: -- Collect the bundles that exist -------------------------------------------
set "ASSETS="
set "COUNT=0"
if exist "%WIN_ZIP%" (
    set "ASSETS=!ASSETS! "%WIN_ZIP%""
    set /a COUNT+=1
    echo Found: %WIN_ZIP%
)
if exist "%LINUX_TGZ%" (
    set "ASSETS=!ASSETS! "%LINUX_TGZ%""
    set /a COUNT+=1
    echo Found: %LINUX_TGZ%
)
for %%f in ("%WIN_SDK_ZIP%" "%LINUX_SDK_TGZ%") do (
    if exist "%%~f" (
        set "ASSETS=!ASSETS! "%%~f""
        echo Found: %%~f
    )
)
if "%COUNT%"=="0" (
    echo ERROR: No release bundle found for %TAG% in %REPO_ROOT%\dist
    echo Run scripts\build-release.cmd -Version %TAG% first.
    exit /b 1
)

:: -- Verify gh is available and authenticated ----------------------------------
where gh >nul 2>&1
if errorlevel 1 (
    echo ERROR: gh CLI not found. Install from https://cli.github.com
    exit /b 1
)
gh auth status >nul 2>&1
if errorlevel 1 (
    echo ERROR: gh is not authenticated. Run: gh auth login
    exit /b 1
)

:: -- Tag HEAD and push the tag (if needed) --------------------------------------
cd /d "%REPO_ROOT%"
git rev-parse -q --verify "refs/tags/%TAG%" >nul 2>&1
if errorlevel 1 (
    git diff --quiet HEAD
    if errorlevel 1 (
        echo ERROR: Uncommitted changes. Commit first, so the tag matches what was built.
        exit /b 1
    )
    for /f %%h in ('git rev-parse --short HEAD') do set "HEAD_SHA=%%h"
    echo Tagging HEAD !HEAD_SHA! as %TAG%...
    git tag -a "%TAG%" -m "%TAG%"
    if errorlevel 1 (
        echo ERROR: Failed to create tag %TAG%.
        exit /b 1
    )
) else (
    echo Tag %TAG% exists locally.
)
git ls-remote --exit-code --tags origin "refs/tags/%TAG%" >nul 2>&1
if errorlevel 1 (
    echo Pushing tag %TAG% to origin...
    git push origin "%TAG%"
    if errorlevel 1 (
        echo ERROR: Failed to push tag %TAG%.
        exit /b 1
    )
) else (
    echo Tag %TAG% is already on origin.
)

:: -- Upload, or create the release ---------------------------------------------
echo Checking for existing GitHub release: %TAG%
gh release view "%TAG%" --repo %REPO% >nul 2>&1
if not errorlevel 1 (
    echo Release exists - uploading %COUNT% asset^(s^)...
    gh release upload "%TAG%" !ASSETS! --repo %REPO% --clobber
    if errorlevel 1 (
        echo ERROR: Failed to upload release assets.
        exit /b 1
    )
) else (
    echo Release does not exist - creating with %COUNT% asset^(s^)...
    gh release create "%TAG%" !ASSETS! ^
        --repo %REPO% ^
        --verify-tag ^
        --title "%TAG%" ^
        --generate-notes ^
        %PRERELEASE_FLAG%
    if errorlevel 1 (
        echo ERROR: Failed to create GitHub release.
        exit /b 1
    )
)

echo.
echo --- Upload complete ---
echo   Tag   : %TAG%
echo   Assets: %COUNT%
echo   URL   : https://github.com/%REPO%/releases/tag/%TAG%
echo.

endlocal
