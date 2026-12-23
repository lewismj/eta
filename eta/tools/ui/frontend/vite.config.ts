import { defineConfig } from 'vite';
import solid from 'vite-plugin-solid';
import { fileURLToPath } from 'node:url';
import { resolve } from 'node:path';
import { readFileSync } from 'node:fs';
import type { Plugin } from 'vite';

const here = fileURLToPath(new URL('.', import.meta.url));

// The bundle is written into the eta-ui sidecar package so it ships with the
// runtime (stdlib/native/ui/web). Override with ETA_UI_OUT_DIR.
const outDir = process.env.ETA_UI_OUT_DIR
  ?? resolve(here, '../../../../stdlib/native/ui/web');

// Third-party licences that must travel with the bundle, written beside it
// as licenses/<name>.txt. The minifier drops the banners inside the code.
function shipLicences(files: Record<string, string>): Plugin {
  return {
    name: 'ship-licences',
    generateBundle() {
      for (const [name, path] of Object.entries(files)) {
        this.emitFile({ type: 'asset', fileName: `licenses/${name}.txt`, source: readFileSync(resolve(here, path), 'utf8') });
      }
    },
  };
}

export default defineConfig({
  plugins: [solid(), shipLicences({ lucide: 'node_modules/lucide-solid/LICENSE' })],
  base: './',
  build: {
    outDir,
    emptyOutDir: true,
    target: 'es2022',
    sourcemap: true,
    chunkSizeWarningLimit: 2000,
  },
  // Unit tests cover pure logic (framing, scales, transitions): no DOM needed.
  test: {
    environment: 'node',
    // color.test.ts reads the stylesheets; without this they come out empty.
    css: true,
    include: ['src/**/*.test.{ts,tsx}'],
  },
} as import('vite').UserConfig);
