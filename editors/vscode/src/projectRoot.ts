/**
 * @file projectRoot.ts
 * @brief The project folder for an Eta source file, as the Eta tools find it.
 */

import * as fs from 'fs';
import * as path from 'path';

/**
 * The project folder for a source directory: the nearest ancestor whose
 * eta.toml declares [workspace], else the nearest eta.toml's folder. This is
 * the folder `eta run` is run from. Undefined when no eta.toml encloses the
 * directory.
 */
export function findProjectRoot(startDir: string): string | undefined {
    let packageRoot: string | undefined;
    let dir = path.resolve(startDir);
    for (;;) {
        let text: string | undefined;
        try {
            text = fs.readFileSync(path.join(dir, 'eta.toml'), 'utf8');
        } catch {
            text = undefined;
        }
        if (text !== undefined) {
            if (/^\s*\[workspace\]\s*(#.*)?$/m.test(text)) return dir;
            packageRoot ??= dir;
        }
        const parent = path.dirname(dir);
        if (parent === dir) return packageRoot;
        dir = parent;
    }
}
