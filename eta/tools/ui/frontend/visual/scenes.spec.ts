import { expect, test, type Page } from '@playwright/test';
import {
  barsAndHeatmapScene, controlsScene, profileScene, render, scatterScene, surfaceScene, type Node,
} from './scenes';

async function show(page: Page, tree: Node, theme = 'classic-dark') {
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

test.describe('Sumi, the default theme', () => {
  const scenes: [string, () => Node][] = [
    ['scatter', scatterScene], ['profile', profileScene], ['bars-heatmap', barsAndHeatmapScene],
    ['controls', controlsScene], ['surface', surfaceScene],
  ];
  for (const [name, scene] of scenes) {
    for (const mode of ['dark', 'light']) {
      test(`${name}, ${mode}`, async ({ page }) => {
        await show(page, scene(), mode);
        await expect(page.locator('html')).toHaveAttribute('data-look', 'sumi');
        await expect(page).toHaveScreenshot(`sumi-${name}-${mode}.png`);
      });
    }
  }

  test('the menu and the toggle each change their half, and both are remembered', async ({ page }) => {
    await show(page, scatterScene(), '');
    const root = page.locator('html');
    const plane = () => page.evaluate(() => getComputedStyle(document.body).backgroundColor);
    await expect(root).toHaveAttribute('data-theme', 'dark');
    expect(await plane()).toBe('rgb(25, 27, 25)');
    await page.getByRole('combobox', { name: 'Theme' }).selectOption('Classic');
    await expect(root).toHaveAttribute('data-look', 'classic');
    expect(await plane()).toBe('rgb(23, 27, 33)');
    await page.getByRole('button', { name: 'Switch to light' }).click();
    await page.reload();
    await expect(root).toHaveAttribute('data-look', 'classic');
    await expect(root).toHaveAttribute('data-theme', 'light');
    await expect(page.getByRole('combobox', { name: 'Theme' })).toHaveValue('classic');
  });
});

test.describe('std.ui visual regression, in Classic', () => {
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
    await show(page, profileScene(), 'classic-light');
    await expect(page.locator('html')).toHaveAttribute('data-theme', 'light');
    await expect(page).toHaveScreenshot('profile-light.png');
  });

  test('light theme controls', async ({ page }) => {
    await show(page, controlsScene(), 'classic-light');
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

  test('a package widget loads from its own folder', async ({ page }) => {
    await page.route('**/widgets/demo/board/**', (route) => {
      const js = { contentType: 'text/javascript' };
      return new URL(route.request().url()).pathname.endsWith('/pieces.js')
        ? route.fulfill({ ...js, body: "export const king = 'K';" })
        : route.fulfill({
            ...js,
            body: "import { king } from './pieces.js';\nexport default (el, p) => { el.textContent = king + p.square; };",
          });
    });
    await show(page, { t: 'window', id: 'r', p: { title: 'W' }, c: [{ t: 'demo/board', id: 'r/0', p: { square: 'e1' }, c: [] }] });
    await expect(page.locator('.widget-host')).toHaveText('Ke1');
  });

  test('theme toggle is hidden when the host sets the theme', async ({ page }) => {
    await show(page, scatterScene());
    await expect(page.locator('.theme-toggle')).toHaveCount(0);
    await expect(page.locator('.theme-select')).toHaveCount(0);
  });
});

test("a tile's grip is not over the buttons it starts with", async ({ page }) => {
  const button = (i: number): Node => ({ t: 'button', id: `r/0/0/0/${i}`, p: { label: `Button number ${i}` }, c: [] });
  const tile = (i: number, child: Node): Node => ({ t: 'tile', id: `r/0/${i}`, p: { key: `t${i}`, w: 6, h: 2, label: `T${i}` }, c: [child] });
  await show(page, {
    t: 'window', id: 'r', p: { title: 'W' },
    c: [{
      t: 'grid', id: 'r/0', p: { columns: 12, 'row-height': 60, 'on-layout': { $h: 'h' } },
      c: [
        tile(0, { t: 'row', id: 'r/0/0/0', p: {}, c: [0, 1, 2, 3, 4].map(button) }),
        tile(1, { t: 'panel', id: 'r/0/1/0', p: { title: 'P' }, c: [] }),
      ],
    }],
  });
  await expect(page.locator('.grid-grip')).toHaveCount(2);
  for (let i = 0; i < 5; i++) await page.getByRole('button', { name: `Button number ${i}` }).click({ timeout: 2000 });
});
