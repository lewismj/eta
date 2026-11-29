import { defineConfig } from '@playwright/test';

/**
 * Visual regression tests for the std.ui front end.
 *
 * Scenes are rendered from fixtures (no Eta process) with the WebGL2 backend
 * on SwiftShader, so GPU output is deterministic, and with reduced motion,
 * so nothing is caught mid-animation. Uses the installed Microsoft Edge
 * (no browser download). Run: npm run test:visual
 * Update baselines after an intended change: npm run test:visual -- --update-snapshots
 */
export default defineConfig({
  testDir: './visual',
  outputDir: './visual/.results',
  snapshotPathTemplate: '{testDir}/__screenshots__/{testFilePath}/{arg}-{platform}{ext}',
  timeout: 60_000,
  fullyParallel: false,
  workers: 1,
  reporter: [['list']],
  expect: {
    toHaveScreenshot: { maxDiffPixelRatio: 0.0001, animations: 'disabled', caret: 'hide' },
  },
  use: {
    channel: 'msedge',
    headless: true,
    viewport: { width: 1280, height: 800 },
    deviceScaleFactor: 1,
    reducedMotion: 'reduce',
    colorScheme: 'dark',
    baseURL: 'http://127.0.0.1:4179',
    launchOptions: {
      args: ['--use-angle=swiftshader', '--enable-unsafe-swiftshader', '--force-color-profile=srgb', '--font-render-hinting=none'],
    },
  },
  webServer: {
    command: 'npx vite preview --port 4179 --strictPort --host 127.0.0.1',
    url: 'http://127.0.0.1:4179',
    reuseExistingServer: false,
    timeout: 60_000,
  },
});
