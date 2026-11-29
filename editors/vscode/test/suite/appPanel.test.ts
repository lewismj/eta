/**
 * appPanel.test.ts — std.ui app panel helpers: URL detection in program
 * output, theme mapping and the theme URL parameter.
 */
import * as assert from 'assert';
import * as vscode from 'vscode';
import { editorTheme, findAppUrl, withTheme } from '../../src/appPanel';

describe('std.ui app panel', function () {
    it('finds the URL a program announces', () => {
        const out = 'loading...\neta-ui: http://127.0.0.1:46419/?t=c8ca780c257195225cb01fb1c489b33b\n';
        assert.strictEqual(findAppUrl(out), 'http://127.0.0.1:46419/?t=c8ca780c257195225cb01fb1c489b33b');
    });

    it('ignores non-local or malformed URLs', () => {
        assert.strictEqual(findAppUrl('eta-ui: http://example.com:80/?t=ab'), null);
        assert.strictEqual(findAppUrl('eta-ui: http://127.0.0.1:1234/'), null);
        assert.strictEqual(findAppUrl('no url here'), null);
    });

    it('maps VS Code theme kinds to light or dark', () => {
        assert.strictEqual(editorTheme(vscode.ColorThemeKind.Light), 'light');
        assert.strictEqual(editorTheme(vscode.ColorThemeKind.HighContrastLight), 'light');
        assert.strictEqual(editorTheme(vscode.ColorThemeKind.Dark), 'dark');
        assert.strictEqual(editorTheme(vscode.ColorThemeKind.HighContrast), 'dark');
    });

    it('adds or replaces the theme parameter, keeping the token', () => {
        const u = new URL(withTheme('http://127.0.0.1:1234/?t=ab12', 'light'));
        assert.strictEqual(u.searchParams.get('t'), 'ab12');
        assert.strictEqual(u.searchParams.get('theme'), 'light');
        const v = new URL(withTheme(u.toString(), 'dark'));
        assert.strictEqual(v.searchParams.getAll('theme').length, 1);
        assert.strictEqual(v.searchParams.get('theme'), 'dark');
    });

    it('registers the Open App command', async () => {
        await vscode.extensions.getExtension('eta-schema-lang.eta-scheme-lang')?.activate();
        const commands = await vscode.commands.getCommands(true);
        assert.ok(commands.includes('eta.openApp'));
    });
});
