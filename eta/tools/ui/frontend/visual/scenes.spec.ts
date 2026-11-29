import { expect, test, type Page } from '@playwright/test';
import {
  barsAndHeatmapScene, controlsScene, profileScene, render, scatterScene, surfaceScene, type Node,
} from './scenes';

async function show(page: Page, tree: Node, theme: 'dark' | 'light' = 'dark') {
  await page.addInitScript((messages) => {
    (window as unknown as { __ETA_FIXTURE__: unknown }).__ETA_FIXTURE__ = messages;
  }, render(tree));
  await page.goto(`/?renderer=webgl&theme=${theme}`);
  await page.evaluate(() => document.fonts.ready);
  // Every GPU view must have drawn, then let layout settle.
  const gpu = page.locator('[data-testid="plot"], [data-testid="surface"]');
  const count = await gpu.count();
  for (let i = 0; i < count; i++) {
    await expect(gpu.nth(i)).toHaveAttribute('data-ready', 'true');
  }
  await page.waitForTimeout(400);
}

test.describe('std.ui visual regression', () => {
  test('scatter with a selected point', async ({ page }) => {
    await show(page, scatterScene());
    await expect(page).toHaveScreenshot('scatter.png');
  });

  test('exposure profile: band, gradient fill, three lines and legend', async ({ page }) => {
    await show(page, profileScene());
    await expect(page.locator('.legend-item')).toHaveCount(3);
    await expect(page).toHaveScreenshot('profile.png');
  });

  test('bars and heatmap with linked selection', async ({ page }) => {
    await show(page, barsAndHeatmapScene());
    await expect(page.getByRole('gridcell')).toHaveCount(36);
    await expect(page).toHaveScreenshot('bars-heatmap.png');
  });

  test('controls, stats and table', async ({ page }) => {
    await show(page, controlsScene());
    await expect(page.locator('tbody tr')).toHaveCount(8);
    await expect(page).toHaveScreenshot('controls.png');
  });

  test('3D surface', async ({ page }) => {
    await show(page, surfaceScene());
    await expect(page).toHaveScreenshot('surface.png');
  });

  test('light theme', async ({ page }) => {
    await show(page, profileScene(), 'light');
    await expect(page.locator('html')).toHaveAttribute('data-theme', 'light');
    await expect(page).toHaveScreenshot('profile-light.png');
  });

  test('light theme controls', async ({ page }) => {
    await show(page, controlsScene(), 'light');
    await expect(page).toHaveScreenshot('controls-light.png');
  });

  test('crosshair tooltip on hover', async ({ page }) => {
    await show(page, profileScene());
    const area = page.locator('.plot-area').first();
    const box = (await area.boundingBox())!;
    await page.mouse.move(box.x + box.width * 0.55, box.y + box.height * 0.5);
    await expect(page.getByRole('tooltip')).toBeVisible();
    await expect(page.getByRole('tooltip')).toContainText('Expected exposure');
    await expect(page).toHaveScreenshot('crosshair.png');
  });

  test('theme toggle is hidden when the host sets the theme', async ({ page }) => {
    await show(page, scatterScene());
    await expect(page.locator('.theme-toggle')).toHaveCount(0);
  });
});
