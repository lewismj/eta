import { expect, test } from '@playwright/test';
import { histogramScene, render } from './scenes';

// A histogram whose bins grow as results arrive: the same area node is
// re-sent with more points after it has been drawn. The WebGPU renderer
// kept the GPU buffers made for the first size, drew past their end,
// failed validation and left the plot blank.
//
// The other visual tests run on SwiftShader for deterministic pixels, and
// SwiftShader has no WebGPU. This file runs on the machine's own GPU,
// checks that WebGPU really drew (and skips if the browser has none), and
// fails on any GPU validation warning.
test.use({ launchOptions: { args: [] } });

test('an area that grows after it is drawn keeps drawing', async ({ page }) => {
  const gpuWarnings: string[] = [];
  page.on('console', (m) => {
    if (/vertex|buffer|RenderPassEncoder|CommandEncoder|Invalid/i.test(m.text())) gpuWarnings.push(m.text());
  });
  await page.addInitScript((messages) => {
    (window as unknown as { __ETA_FIXTURE__: unknown }).__ETA_FIXTURE__ = messages;
  }, render(histogramScene(6)));
  await page.goto('/?theme=dark');
  const plot = page.locator('[data-testid="plot"]');
  await expect(plot).toHaveAttribute('data-ready', 'true');
  test.skip((await plot.getAttribute('data-renderer')) !== 'WebGPU', 'this browser has no WebGPU');
  await page.waitForTimeout(300);
  for (const [rev, bins] of [[2, 12], [3, 30], [4, 9], [5, 40]]) {
    await page.evaluate(
      (m) => (window as unknown as { __ETA_SEND__: (x: unknown) => void }).__ETA_SEND__(m),
      { ...render(histogramScene(bins))[0], rev },
    );
    await page.waitForTimeout(700);
  }
  expect(gpuWarnings).toEqual([]);
});
