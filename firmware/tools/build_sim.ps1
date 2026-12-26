$ErrorActionPreference = "Stop"
Set-Location (Split-Path -Parent $PSScriptRoot)
New-Item -ItemType Directory -Force -Path "previews" | Out-Null

g++ -std=gnu++17 -O2 -Iinclude -Isrc -I../kindle/third_party `
    tools/sim_render.cpp src/ui/glass_gfx.cpp src/ui/ui_screens.cpp `
    -o previews/sim_render.exe -lm
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

.\previews\sim_render.exe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

python -c @"
import glob, os
try:
    from PIL import Image
except ImportError:
    print('PIL not installed, keeping PPM')
    raise SystemExit(0)
for p in sorted(glob.glob('previews/*.ppm')):
    img = Image.open(p)
    out = os.path.splitext(p)[0] + '.png'
    img.save(out)
    os.remove(p)
print('Converted all previews to PNG')
"@
