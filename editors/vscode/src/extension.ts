import {
    workspace,
    ExtensionContext,
    window,
    debug,
    commands,
    DebugAdapterExecutable,
    LogOutputChannel,
    WorkspaceFolder,
    CancellationToken,
    languages,
    Uri,
    ViewColumn,
    Position,
    Range,
    Selection,
    TextEditorRevealType,
    ConfigurationTarget,
    ProgressLocation,
} from 'vscode';
import type {
    DebugAdapterDescriptor,
    DebugAdapterDescriptorFactory,
    DebugAdapterTracker,
    DebugConfiguration,
    DebugConfigurationProvider,
    DebugSession,
} from 'vscode';
import {
    LanguageClient,
    LanguageClientOptions,
    ServerOptions,
    Executable,
} from 'vscode-languageclient/node';
import { HeapInspectorPanel } from './heapView';
import { EtaAppPanel, findAppUrl, openEtaApp } from './appPanel';
import { EnvironmentInspectorPanel } from './environmentView';
import {
    EnvironmentTreeProvider,
    buildEnvironmentRequestArgs,
    getEnvironmentSettings,
} from './gcRootsTreeView';
import {
    DisassemblyContentProvider,
    EtaDisassemblyDefinitionProvider,
    showDisassembly,
    autoShowDisassemblyOnStop,
    resolveDisassemblyRangeForSourceLine,
    resolveSourceLocationForDisassemblyLine,
    type DisassemblyResult,
} from './disassemblyView';
import { DisassemblyTreeProvider } from './disassemblyTreeView';
import { ChildProcessTreeProvider } from './childProcessTreeView';
import type { ChildProcessInfo, EnvironmentSnapshot, HeapSnapshot } from './dapTypes';
import { registerTestController, runTestsForUri } from './testController';
import { discoverBinaries } from './binaries';
import { EtaInlineValuesProvider } from './inlineValues';
import { EtaEvaluatableExpressionProvider } from './evaluatableExpression';
import { EtaCodeLensProvider } from './codeLens';
import { EtaDocumentLinkProvider } from './documentLink';

let client: LanguageClient | undefined;
let outputChannel: LogOutputChannel;
let programOutputChannel: LogOutputChannel;
let extensionCtx: ExtensionContext;

/** Structured summary returned by the `eta.lsp.lintFile` server command. */
interface LintFileResult {
    ok?: boolean;
    uri?: string;
    diagnosticsCount?: number;
    error?: string;
}

/** Structured summary returned by the `eta.lsp.lintWorkspace` server command. */
interface LintWorkspaceResult {
    ok?: boolean;
    filesVisited?: number;
    filesWithDiagnostics?: number;
    diagnosticsCount?: number;
    durationMs?: number;
    cancelled?: boolean;
    error?: string;
}

// Shared providers (accessible from tracker)
let environmentProvider: EnvironmentTreeProvider;
let disasmProvider: DisassemblyContentProvider;
let disasmTreeProvider: DisassemblyTreeProvider;
let childProcProvider: ChildProcessTreeProvider;
let environmentViewVisible = false;
let disasmViewVisible = false;
let childProcViewVisible = false;

function log(msg: string): void {
    outputChannel?.info(msg);
}


/** Resolve the .eta program path for a Run/Debug command, falling back to the active editor. */
function resolveEtaTarget(uri?: Uri): string | undefined {
    if (uri && uri.scheme === 'file') return uri.fsPath;
    const editor = window.activeTextEditor;
    if (!editor || editor.document.languageId !== 'eta') {
        window.showWarningMessage('Open an .eta file first.');
        return undefined;
    }
    return editor.document.fileName;
}

/** Resolve ETA_MODULE_PATH from the shared setting or env. */
function resolveModulePath(): string {
    return workspace.getConfiguration('eta').get<string>('modulePath', '')
        || workspace.getConfiguration('eta.lsp').get<string>('modulePath', '')
        || process.env['ETA_MODULE_PATH']
        || '';
}

function hasExplicitSetting(section: string, key: string): boolean {
    const inspect = workspace.getConfiguration(section).inspect<string>(key);
    return inspect?.globalValue !== undefined
        || inspect?.workspaceValue !== undefined
        || inspect?.workspaceFolderValue !== undefined;
}

function seedModulePathFromEnvIfUnset(): void {
    const envModulePath = process.env['ETA_MODULE_PATH'];
    if (!envModulePath || envModulePath.trim().length === 0) {
        return;
    }
    if (hasExplicitSetting('eta', 'modulePath')) {
        return;
    }
    if (hasExplicitSetting('eta.lsp', 'modulePath')) {
        return;
    }
    void workspace.getConfiguration('eta')
        .update('modulePath', envModulePath, ConfigurationTarget.Global)
        .then(
            () => log(`Seeded eta.modulePath from ETA_MODULE_PATH: ${envModulePath}`),
            err => log(`Failed to seed eta.modulePath from ETA_MODULE_PATH: ${String(err)}`),
        );
}

export function activate(context: ExtensionContext) {
    extensionCtx = context;
    outputChannel = window.createOutputChannel('Eta Language', { log: true });
    programOutputChannel = window.createOutputChannel('Eta Output', { log: true });
    context.subscriptions.push(outputChannel, programOutputChannel);
    log('Eta extension activating...');
    log(`Eta extension version: ${context.extension.packageJSON.version}`);
    seedModulePathFromEnvIfUnset();

    // -- std.ui apps (independent of the debugger) --------------------------
    context.subscriptions.push(
        commands.registerCommand('eta.openApp', () => openEtaApp()),
        window.onDidChangeActiveColorTheme(() => void EtaAppPanel.refreshThemes()),
    );

    // -- Environment tree view -------------------------------------------
    environmentProvider = new EnvironmentTreeProvider();
    const environmentView = window.createTreeView('etaEnvironment', {
        treeDataProvider: environmentProvider,
        showCollapseAll: true,
    });
    environmentViewVisible = environmentView.visible;
    context.subscriptions.push(
        environmentView,
        environmentView.onDidChangeVisibility(e => {
            environmentViewVisible = e.visible;
            if (e.visible) {
                environmentProvider.refresh();
            }
        }),
        debug.onDidChangeActiveStackItem(() => {
            const session = debug.activeDebugSession;
            if (!session || session.type !== 'eta') {
                return;
            }
            const envPanel = EnvironmentInspectorPanel.current();
            const envPanelVisible = envPanel?.isVisible() ?? false;
            if (!environmentViewVisible && !envPanelVisible) {
                return;
            }
            const settings = getEnvironmentSettings();
            if (!settings.followActiveFrame) {
                return;
            }
            if (environmentViewVisible) {
                environmentProvider.refresh();
            }
            if (envPanelVisible) {
                void envPanel?.refresh();
            }
        }),
    );

    // -- Disassembly virtual document provider -----------------------
    disasmProvider = new DisassemblyContentProvider();
    context.subscriptions.push(
        workspace.registerTextDocumentContentProvider('eta-disasm', disasmProvider),
    );

    // -- Disassembly tree view (debug sidebar) ----------------------------
    disasmTreeProvider = new DisassemblyTreeProvider(disasmProvider);
    const disasmView = window.createTreeView('etaDisassembly', {
        treeDataProvider: disasmTreeProvider,
        showCollapseAll: false,
    });
    disasmViewVisible = disasmView.visible;
    context.subscriptions.push(
        disasmView,
        disasmView.onDidChangeVisibility(e => {
            disasmViewVisible = e.visible;
        }),
    );

    // -- Child process tree view (debug sidebar) --------------------------
    childProcProvider = new ChildProcessTreeProvider();
    const childProcView = window.createTreeView('etaChildProcesses', {
        treeDataProvider: childProcProvider,
        showCollapseAll: false,
    });
    childProcViewVisible = childProcView.visible;
    context.subscriptions.push(
        childProcView,
        childProcView.onDidChangeVisibility(e => {
            childProcViewVisible = e.visible;
        }),
    );

    // -- Always register the debug adapter --------------------------
    const binaries = discoverBinaries(context);
    const serverPath = binaries.lsp;
    const dapPath = binaries.dap ?? (process.platform === 'win32' ? 'eta_dap.exe' : 'eta_dap');

    log(`[Summary]`);
    log(`  LSP binary  : ${serverPath ?? '(none)'}`);
    log(`  DAP binary  : ${dapPath}`);
    log(`  TEST binary : ${binaries.test ?? '(none)'}`);

    const factory = new EtaDebugAdapterFactory(dapPath, outputChannel);
    context.subscriptions.push(
        debug.registerDebugAdapterDescriptorFactory('eta', factory),
        debug.registerDebugAdapterTrackerFactory('eta', {
            createDebugAdapterTracker(_session: DebugSession): DebugAdapterTracker {
                return new EtaDebugAdapterTracker(outputChannel, programOutputChannel);
            },
        }),
        debug.registerDebugConfigurationProvider('eta', new EtaDebugConfigurationProvider()),
        commands.registerCommand('eta.runFile', (uri?: Uri) => {
            const target = resolveEtaTarget(uri);
            if (!target) return;
            debug.startDebugging(undefined, {
                type: 'eta',
                request: 'launch',
                name: 'Run Eta file',
                program: target,
                profile: 'debug',
            });
        }),
        commands.registerCommand('eta.debugFile', (uri?: Uri, stopOnEntry?: boolean) => {
            const target = resolveEtaTarget(uri);
            if (!target) return;
            debug.startDebugging(undefined, {
                type: 'eta',
                request: 'launch',
                name: 'Debug Eta file',
                program: target,
                stopOnEntry: stopOnEntry === true,
                profile: 'debug',
            });
        }),
        commands.registerCommand('eta.runTestFile', async (uri?: Uri) => {
            const target = uri ?? window.activeTextEditor?.document.uri;
            if (!target) {
                window.showWarningMessage('Open a *.test.eta file first.');
                return;
            }
            await runTestsForUri(target);
        }),
        commands.registerCommand('eta.formatDocument', async () => {
            const editor = window.activeTextEditor;
            if (!editor || editor.document.languageId !== 'eta') {
                window.showWarningMessage('Open an .eta file to format it.');
                return;
            }
            // Route through VS Code's standard formatting pipeline so the
            // language server remains the single formatting implementation.
            await commands.executeCommand('editor.action.formatDocument');
        }),
        commands.registerCommand('eta.lintFile', async () => {
            const editor = window.activeTextEditor;
            if (!editor || editor.document.languageId !== 'eta') {
                window.showWarningMessage('Open an .eta file to lint it.');
                return;
            }
            if (!client) {
                window.showErrorMessage('Eta language server is not running.');
                return;
            }
            try {
                const result = await client.sendRequest('workspace/executeCommand', {
                    command: 'eta.lsp.lintFile',
                    arguments: [editor.document.uri.toString()],
                }) as LintFileResult | null;
                if (!result || result.ok === false) {
                    window.showErrorMessage(
                        `Eta: lint file failed: ${result?.error ?? 'unknown error'}`,
                    );
                    return;
                }
                const count = result.diagnosticsCount ?? 0;
                window.setStatusBarMessage(
                    count > 0
                        ? `Eta: linted file — ${count} issue(s)`
                        : 'Eta: linted file — no issues',
                    4000,
                );
            } catch (err: any) {
                window.showErrorMessage(`Eta: lint file failed: ${err?.message ?? String(err)}`);
            }
        }),
        commands.registerCommand('eta.lintWorkspace', async () => {
            if (!client) {
                window.showErrorMessage('Eta language server is not running.');
                return;
            }
            const folders = workspace.workspaceFolders;
            if (!folders || folders.length === 0) {
                window.showWarningMessage('Open a workspace folder to lint.');
                return;
            }
            await window.withProgress(
                {
                    location: ProgressLocation.Notification,
                    title: 'Eta: linting workspace',
                    cancellable: false,
                },
                async () => {
                    try {
                        const result = await client!.sendRequest('workspace/executeCommand', {
                            command: 'eta.lsp.lintWorkspace',
                            arguments: folders.map(f => f.uri.toString()),
                        }) as LintWorkspaceResult | null;
                        if (!result || result.ok === false) {
                            window.showErrorMessage(
                                `Eta: lint workspace failed: ${result?.error ?? 'unknown error'}`,
                            );
                            return;
                        }
                        window.showInformationMessage(
                            `Eta: linted ${result.filesVisited ?? 0} file(s), `
                            + `${result.filesWithDiagnostics ?? 0} with issues `
                            + `(${result.diagnosticsCount ?? 0} total).`,
                        );
                    } catch (err: any) {
                        window.showErrorMessage(
                            `Eta: lint workspace failed: ${err?.message ?? String(err)}`,
                        );
                    }
                },
            );
        }),
        commands.registerCommand('eta.showHeapInspector', () => {
            HeapInspectorPanel.createOrShow(extensionCtx).refresh();
        }),
        commands.registerCommand('eta.showEnvironmentInspector', () => {
            EnvironmentInspectorPanel.createOrShow(extensionCtx).refresh();
        }),
        commands.registerCommand('eta.showDisassembly', () => {
            showDisassembly(disasmProvider, 'current');
        }),
        commands.registerCommand('eta.showDisassemblyAll', () => {
            showDisassembly(disasmProvider, 'all');
        }),
        commands.registerCommand('eta.refreshEnvironment', () => {
            environmentProvider.refresh();
            EnvironmentInspectorPanel.current()?.refresh();
        }),
        commands.registerCommand('eta.configureEnvironmentFilters', async () => {
            type FilterOption = {
                key: keyof ReturnType<typeof getEnvironmentSettings>;
                label: string;
                description: string;
            };
            const options: FilterOption[] = [
                { key: 'showLocals', label: 'Locals', description: 'Show local variables' },
                { key: 'showClosures', label: 'Closures', description: 'Show captured closure/upvalue bindings' },
                { key: 'showGlobals', label: 'Globals', description: 'Show module globals' },
                { key: 'showBuiltins', label: 'Builtins', description: 'Show builtin/global runtime functions' },
                { key: 'showInternal', label: 'Internal', description: 'Show internal names (e.g. %foo)' },
                { key: 'showNil', label: 'Nil Values', description: 'Show bindings with nil values' },
                { key: 'showChangedOnly', label: 'Changed Only', description: 'Show only bindings changed since previous stop' },
            ];
            const settings = getEnvironmentSettings();
            const picks = options.map(option => ({
                key: option.key,
                label: option.label,
                description: option.description,
                picked: settings[option.key] === true,
            }));
            const selected = await window.showQuickPick(picks, {
                canPickMany: true,
                title: 'Eta Environment Filters',
                placeHolder: 'Select which scopes/entries to show in the Environment view',
            });
            if (!selected) {
                return;
            }
            const selectedKeys = new Set(selected.map(item => item.key));
            const config = workspace.getConfiguration('eta.debug.environment');
            const target = workspace.workspaceFolders && workspace.workspaceFolders.length > 0
                ? ConfigurationTarget.Workspace
                : ConfigurationTarget.Global;
            for (const option of options) {
                await config.update(option.key, selectedKeys.has(option.key), target);
            }
            environmentProvider.refresh();
        }),
        commands.registerCommand('eta.refreshDisassembly', () => {
            disasmTreeProvider.refresh();
        }),
        commands.registerCommand('eta.refreshChildProcesses', () => {
            childProcProvider.refresh();
        }),
        commands.registerCommand('eta.inspectObjectFromTree', (objectId: number) => {
            HeapInspectorPanel.createOrShow(extensionCtx).inspectObject(objectId);
        }),
        commands.registerCommand('eta.disassembly.gotoCallee', async (funcIndex: number) => {
            if (!Number.isInteger(funcIndex) || funcIndex < 0) {
                return;
            }
            const target = disasmTreeProvider.findCalleeHeaderLine(funcIndex);
            if (!target) {
                window.showInformationMessage(`Callee function #${funcIndex} not found in current disassembly.`);
                return;
            }
            const uri = Uri.parse(target.uri);
            const doc = await workspace.openTextDocument(uri);
            const ed = await window.showTextDocument(doc, {
                preview: true,
                preserveFocus: false,
                viewColumn: ViewColumn.Beside,
            });
            const line = Math.max(0, Math.min(target.line, Math.max(0, doc.lineCount - 1)));
            const range = new Range(line, 0, line, doc.lineAt(line).text.length);
            ed.selection = new Selection(range.start, range.start);
            ed.revealRange(range, TextEditorRevealType.InCenterIfOutsideViewport);
        }),
        commands.registerCommand('eta.disassembly.gotoSource', async () => {
            const editor = window.activeTextEditor;
            if (!editor || editor.document.uri.scheme !== 'eta-disasm') {
                window.showInformationMessage('Open an Eta disassembly document first.');
                return;
            }
            try {
                const sourceLoc = await resolveSourceLocationForDisassemblyLine(
                    disasmProvider,
                    editor.document,
                    editor.selection.active.line,
                );
                if (!sourceLoc) {
                    window.showInformationMessage('No source location mapped for this disassembly line.');
                    return;
                }
                const sourceUri = Uri.file(sourceLoc.path);
                const doc = await workspace.openTextDocument(sourceUri);
                const ed = await window.showTextDocument(doc, {
                    preview: true,
                    preserveFocus: false,
                    viewColumn: ViewColumn.Active,
                });
                const sourceLine = Math.max(0, Math.min(sourceLoc.line - 1, Math.max(0, doc.lineCount - 1)));
                const range = new Range(sourceLine, 0, sourceLine, doc.lineAt(sourceLine).text.length);
                ed.selection = new Selection(range.start, range.start);
                ed.revealRange(range, TextEditorRevealType.InCenterIfOutsideViewport);
            } catch (err: any) {
                window.showErrorMessage(`Eta disassembly source lookup failed: ${err?.message ?? String(err)}`);
            }
        }),
        commands.registerCommand('eta.disassembly.revealForSourceLine', async () => {
            const editor = window.activeTextEditor;
            if (!editor || editor.document.languageId !== 'eta' || editor.document.uri.scheme !== 'file') {
                window.showInformationMessage('Open an Eta source file first.');
                return;
            }
            try {
                await showDisassembly(disasmProvider, 'current', { revealPc: false, preserveFocus: false });
                const range = await resolveDisassemblyRangeForSourceLine(
                    disasmProvider,
                    editor.document.uri,
                    editor.selection.active.line + 1,
                );
                if (!range) {
                    window.showInformationMessage('No bytecode range mapped for this source line.');
                    return;
                }
                const disUri = DisassemblyContentProvider.uri('current');
                const disDoc = await workspace.openTextDocument(disUri);
                const disEd = await window.showTextDocument(disDoc, {
                    preview: true,
                    preserveFocus: false,
                    viewColumn: ViewColumn.Beside,
                });
                const startLine = Math.max(0, Math.min(range.startLine, Math.max(0, disDoc.lineCount - 1)));
                const endLine = Math.max(startLine, Math.min(range.endLine, Math.max(0, disDoc.lineCount - 1)));
                const start = new Position(startLine, 0);
                const end = new Position(endLine, disDoc.lineAt(endLine).text.length);
                const revealRange = new Range(start, end);
                disEd.selection = new Selection(start, end);
                disEd.revealRange(revealRange, TextEditorRevealType.InCenterIfOutsideViewport);
            } catch (err: any) {
                window.showErrorMessage(`Eta source->disassembly lookup failed: ${err?.message ?? String(err)}`);
            }
        }),
    );

    // -- Test Explorer -------------------------------------------
    registerTestController(context);

    // -- Editor providers (inline values, hover-eval, code lens, links) --
    const etaSelector = { scheme: 'file', language: 'eta' } as const;
    const inlineValuesEnabled = workspace.getConfiguration('eta.debug')
        .get<boolean>('inlineValuesEnabled', false);
    log(`Eta inline values enabled: ${inlineValuesEnabled}`);
    const editorRegistrations = [
        languages.registerDefinitionProvider(
            { scheme: 'eta-disasm', language: 'eta-bytecode' },
            new EtaDisassemblyDefinitionProvider(disasmProvider),
        ),
        languages.registerEvaluatableExpressionProvider(etaSelector, new EtaEvaluatableExpressionProvider()),
        languages.registerCodeLensProvider(etaSelector, new EtaCodeLensProvider()),
        languages.registerDocumentLinkProvider(etaSelector, new EtaDocumentLinkProvider()),
    ];
    if (inlineValuesEnabled) {
        editorRegistrations.unshift(
            languages.registerInlineValuesProvider(etaSelector, new EtaInlineValuesProvider()),
        );
    }
    context.subscriptions.push(...editorRegistrations);

    // -- Watch for configuration changes -------------------------------------------
    context.subscriptions.push(
        workspace.onDidChangeConfiguration(e => {
            if (
                e.affectsConfiguration('eta.lsp.serverPath')
                || e.affectsConfiguration('eta.dap.executablePath')
                || e.affectsConfiguration('eta.test.runnerPath')
                || e.affectsConfiguration('eta.binaries.searchPaths')
            ) {
                const refreshed = discoverBinaries(context);
                outputChannel.info(`LSP binary resolved to: ${refreshed.lsp ?? '(none)'}`);
                outputChannel.info(`DAP binary resolved to: ${refreshed.dap ?? '(none)'}`);
                outputChannel.info(`TEST binary resolved to: ${refreshed.test ?? '(none)'}`);
            }
            if (e.affectsConfiguration('eta.debug.environment')) {
                environmentProvider.refresh();
                EnvironmentInspectorPanel.current()?.refresh();
            }
            if (
                e.affectsConfiguration('eta.lint.enabled')
                || e.affectsConfiguration('eta.format.maxWidth')
                || e.affectsConfiguration('eta.format.indent')
            ) {
                window.showInformationMessage(
                    'Eta: formatter/linter settings changed. Reload the window to apply them to the language server.',
                    'Reload Window',
                ).then(choice => {
                    if (choice === 'Reload Window') {
                        commands.executeCommand('workbench.action.reloadWindow');
                    }
                });
            }
        })
    );

    // -- LSP setup --------------------------------------------------
    const enabled = workspace.getConfiguration('eta.lsp').get<boolean>('enabled', true);
    if (!enabled) {
        log('LSP is disabled via eta.lsp.enabled = false. Skipping LSP startup.');
        return;
    }

    if (!serverPath) {
        const msg = 'Eta LSP server not found. Set eta.lsp.serverPath in settings or build the eta_lsp target.';
        log(`WARNING: ${msg}`);
        window.showWarningMessage(msg);
        return;
    }

    const modulePath = resolveModulePath();
    const serverEnv: NodeJS.ProcessEnv = { ...process.env };
    if (modulePath) {
        serverEnv['ETA_MODULE_PATH'] = modulePath;
        log(`  ETA_MODULE_PATH : ${modulePath}`);
    }

    log(`[Starting LSP]`);
    log(`  Command: ${serverPath}`);

    const exec: Executable = {
        command: serverPath,
        options: { env: serverEnv, cwd: workspace.workspaceFolders?.[0]?.uri.fsPath },
    };
    const serverOptions: ServerOptions = { run: exec, debug: exec };

    // Formatter/linter defaults are handed to the server through
    // initializationOptions. Per-request document formatting options (tabSize)
    // still take precedence for a given format request (§8.2/§8.3).
    const lintConfig = workspace.getConfiguration('eta.lint');
    const formatConfig = workspace.getConfiguration('eta.format');
    const clientOptions: LanguageClientOptions = {
        documentSelector: [{ scheme: 'file', language: 'eta' }],
        synchronize: {
            fileEvents: workspace.createFileSystemWatcher('**/*.eta'),
        },
        initializationOptions: {
            lintEnabled: lintConfig.get<boolean>('enabled', true),
            maxWidth: formatConfig.get<number>('maxWidth', 100),
            indent: formatConfig.get<number>('indent', 2),
        },
        outputChannel,
    };

    client = new LanguageClient(
        'etaLsp',
        'Eta Language Server',
        serverOptions,
        clientOptions
    );

    client.start();
}

export function deactivate(): Thenable<void> | undefined {
    if (!client) {
        return undefined;
    }
    return client.stop();
}

// -- Debug configuration provider -------------------------------------------------

class EtaDebugConfigurationProvider implements DebugConfigurationProvider {
    resolveDebugConfiguration(
        _folder: WorkspaceFolder | undefined,
        config: DebugConfiguration,
        _token?: CancellationToken,
    ): DebugConfiguration | undefined {
        if (!config.type && !config.request && !config.name) {
            const editor = window.activeTextEditor;
            if (!editor || editor.document.languageId !== 'eta') {
                window.showWarningMessage('Open an .eta file to run it.');
                return undefined;
            }
            return {
                type: 'eta',
                request: 'launch',
                name: 'Run Eta file',
                program: editor.document.fileName,
                profile: 'debug',
            };
        }

        if (!config.program) {
            window.showWarningMessage(
                'Set "program" in your launch.json to the .eta file you want to run (e.g. "${file}").'
            );
            return undefined;
        }

        if (!Array.isArray(config.args)) {
            config.args = [];
        }
        if (!config.cwd || typeof config.cwd !== 'string') {
            config.cwd = '${workspaceFolder}';
        }
        if (!config.env || typeof config.env !== 'object' || Array.isArray(config.env)) {
            config.env = {};
        }
        if (typeof config.stopOnEntry !== 'boolean') {
            config.stopOnEntry = false;
        }
        if (typeof config.profile !== 'string') {
            config.profile = 'debug';
        }
        if (config.profile !== 'debug' && config.profile !== 'release') {
            window.showWarningMessage(
                'Eta debug: "profile" must be "debug" or "release".'
            );
            return undefined;
        }
        if (typeof config.etac !== 'boolean') {
            config.etac = false;
        }
        if (typeof config.trace !== 'boolean') {
            config.trace = false;
        }
        if (typeof config.console !== 'string') {
            config.console = 'debugConsole';
        }
        if (config.console !== 'debugConsole'
            && config.console !== 'integratedTerminal'
            && config.console !== 'externalTerminal') {
            window.showWarningMessage(
                'Eta debug: "console" must be one of debugConsole, integratedTerminal, or externalTerminal.'
            );
            return undefined;
        }

        if (!config.modulePath || typeof config.modulePath !== 'string') {
            config.modulePath = resolveModulePath();
        }

        return config;
    }
}

// -- Debug adapter tracker -----------------------------------------------------

class EtaDebugAdapterTracker implements DebugAdapterTracker {
    private stoppedRefreshRunning = false;
    private stoppedRefreshQueued = false;
    private programOutputBuffer = '';
    private programOutputFlushTimer: NodeJS.Timeout | undefined;
    private static readonly PROGRAM_OUTPUT_FLUSH_MS = 30;
    private static readonly PROGRAM_OUTPUT_MAX_BUFFER = 8192;
    private static readonly DISASM_INSTR_RE = /^\s*\d+\s*:\s+\S+/m;

    constructor(
        private readonly channel: LogOutputChannel,
        private readonly programChannel: LogOutputChannel,
    ) {}

    private flushProgramOutput(): void {
        if (!this.programOutputBuffer) {
            return;
        }
        this.programChannel.append(this.programOutputBuffer);
        this.programOutputBuffer = '';
    }

    private scheduleProgramFlush(): void {
        if (this.programOutputFlushTimer) {
            return;
        }
        this.programOutputFlushTimer = setTimeout(() => {
            this.programOutputFlushTimer = undefined;
            this.flushProgramOutput();
        }, EtaDebugAdapterTracker.PROGRAM_OUTPUT_FLUSH_MS);
    }

    private queueProgramOutput(text: string): void {
        if (!text) {
            return;
        }
        this.programOutputBuffer += text;
        if (this.programOutputBuffer.length >= EtaDebugAdapterTracker.PROGRAM_OUTPUT_MAX_BUFFER) {
            if (this.programOutputFlushTimer) {
                clearTimeout(this.programOutputFlushTimer);
                this.programOutputFlushTimer = undefined;
            }
            this.flushProgramOutput();
            return;
        }
        this.scheduleProgramFlush();
    }

    private appOutputTail = '';

    /** Open the std.ui app panel when a program announces its URL. */
    private maybeOpenApp(text: string): void {
        if (!workspace.getConfiguration('eta.ui').get<boolean>('openInEditor', true)) return;
        // Output can arrive split across events; keep a short tail.
        this.appOutputTail = (this.appOutputTail + text).slice(-512);
        const url = findAppUrl(this.appOutputTail);
        if (!url) return;
        this.appOutputTail = '';
        void EtaAppPanel.showUrl(url);
    }

    onWillStartSession(): void {
        this.channel.appendLine('[DAP] Debug session starting...');
        this.programChannel.clear();
        this.programChannel.show(true);
        if (this.programOutputFlushTimer) {
            clearTimeout(this.programOutputFlushTimer);
            this.programOutputFlushTimer = undefined;
        }
        this.programOutputBuffer = '';
    }

    onWillStopSession(): void {
        this.channel.appendLine('[DAP] Debug session stopping...');
        if (this.programOutputFlushTimer) {
            clearTimeout(this.programOutputFlushTimer);
            this.programOutputFlushTimer = undefined;
        }
        this.flushProgramOutput();
        HeapInspectorPanel.disposeCurrent();
        EnvironmentInspectorPanel.disposeCurrent();
        environmentProvider?.applyEnvironment(undefined);
        childProcProvider?.notifySessionEnded();
    }

    onWillReceiveMessage(message: any): void {
        const cmd: string = message?.command ?? '';
        const args = message?.arguments;
        if (cmd) {
            const reqSeq = typeof message?.seq === 'number' ? message.seq : -1;
            if (cmd === 'evaluate') {
                const expr = typeof args?.expression === 'string' ? args.expression : '';
            }
        }
        switch (cmd) {
            case 'initialize':
                this.channel.appendLine('[DAP->] initialize');
                break;
            case 'launch':
                this.channel.appendLine(
                    `[DAP->] launch: program="${args?.program ?? '?'}" profile="${args?.profile ?? 'debug'}"`
                );
                break;
            case 'setBreakpoints': {
                const srcPath: string = args?.source?.path ?? '?';
                const lines: number[] = (args?.breakpoints ?? []).map((b: any) => b.line as number);
                this.channel.appendLine(
                    `[DAP->] setBreakpoints: ${lines.length} bp(s) in "${srcPath}" lines=[${lines.join(',')}]`
                );
                break;
            }
            case 'configurationDone':
                this.channel.appendLine('[DAP->] configurationDone');
                break;
            case 'continue':
            case 'next':
            case 'stepIn':
            case 'stepOut':
            case 'pause':
            case 'disconnect':
                this.channel.appendLine(`[DAP->] ${cmd}`);
                break;
            default:
                if (cmd) { this.channel.appendLine(`[DAP->] ${cmd}`); }
        }
    }

    onDidSendMessage(message: any): void {
        const type: string  = message?.type  ?? '';
        const event: string = message?.event ?? '';

        if (type === 'event') {
            if (event === 'eta-output') {
                const text: string = message?.body?.text ?? '';
                this.queueProgramOutput(text);
                this.maybeOpenApp(text);
            } else if (event === 'output') {
                const output: string = message?.body?.output ?? '';
                if (output) { this.channel.append(output); }
            } else if (event === 'initialized') {
                this.channel.appendLine('[DAP<-] initialized (adapter ready; VS Code will now send setBreakpoints)');
            } else if (event === 'stopped') {
                const reason: string = message?.body?.reason ?? '?';
                const tid: number    = message?.body?.threadId ?? 0;
                this.channel.appendLine(`[DAP<-] stopped: reason="${reason}" threadId=${tid}`);
                const debugCfg = workspace.getConfiguration('eta.debug');
                const autoRefreshViewsOnStop = debugCfg.get<boolean>('autoRefreshViewsOnStop', false);
                const autoRefreshHeapOnStop = debugCfg.get<boolean>('autoRefreshHeapOnStop', false);
                const autoRefreshDisassemblyOnStop = debugCfg.get<boolean>('autoRefreshDisassemblyOnStop', true);
                const autoShowEnvironment = debugCfg.get<boolean>('autoShowEnvironment', false);
                const environmentPanelVisible = EnvironmentInspectorPanel.current()?.isVisible() ?? false;
                const shouldQueueRefresh = autoRefreshViewsOnStop
                    || autoRefreshHeapOnStop
                    || autoRefreshDisassemblyOnStop
                    || environmentViewVisible
                    || environmentPanelVisible
                    || autoShowEnvironment;
                if (shouldQueueRefresh) {
                    this.queueStoppedRefresh();
                }
            } else if (event === 'continued') {
                this.channel.appendLine('[DAP<-] continued');
            } else if (event === 'breakpoint') {
                const bp  = message?.body?.breakpoint ?? {};
                const why = message?.body?.reason ?? '?';
                this.channel.appendLine(
                    `[DAP<-] breakpoint ${why}: id=${bp.id} verified=${bp.verified} line=${bp.line}`
                );
            } else if (event === 'terminated') {
                this.channel.appendLine('[DAP<-] terminated');
            } else if (event === 'exited') {
                this.channel.appendLine(`[DAP<-] exited: code=${message?.body?.exitCode ?? '?'}`);
            }
        } else if (type === 'response') {
            const cmd     = message?.command ?? '';
            const success = message?.success ?? false;
            if (cmd) {
                if (cmd === 'evaluate' && success) {
                    const result = typeof message?.body?.result === 'string' ? message.body.result : '';
                }
            }
            if (!success) {
                this.channel.appendLine(
                    `[DAP<-] ERROR response to "${cmd}": ${JSON.stringify(message?.body ?? {})}`
                );
            } else if (cmd === 'initialize') {
                const caps = message?.body ?? {};
                this.channel.appendLine(
                    `[DAP<-] initialize OK - supportsConfigurationDone=${caps.supportsConfigurationDoneRequest}`
                );
            }
        }
    }

    private queueStoppedRefresh(): void {
        this.stoppedRefreshQueued = true;
        if (this.stoppedRefreshRunning) {
            return;
        }
        this.stoppedRefreshRunning = true;
        void (async () => {
            try {
                // Defer custom requests until after the stopped event callback unwinds.
                await new Promise<void>(resolve => setTimeout(resolve, 0));
                while (this.stoppedRefreshQueued) {
                    this.stoppedRefreshQueued = false;
                    await this.refreshStoppedViews();
                }
            } finally {
                this.stoppedRefreshRunning = false;
            }
        })();
    }

    private async refreshStoppedViews(): Promise<void> {
        const session = debug.activeDebugSession;
        if (!session || session.type !== 'eta') {
            return;
        }

        const autoRefreshHeap = workspace.getConfiguration('eta.debug')
            .get<boolean>('autoRefreshHeapOnStop', false);
        const autoShowHeap = workspace.getConfiguration('eta.debug')
            .get<boolean>('autoShowHeap', false);
        if (autoShowHeap && autoRefreshHeap && extensionCtx && !HeapInspectorPanel.current()) {
            HeapInspectorPanel.createOrShow(extensionCtx);
        }
        const heapPanel = HeapInspectorPanel.current();
        const heapPanelVisible = heapPanel?.isVisible() ?? false;
        const shouldFetchHeapPanel = autoRefreshHeap && heapPanelVisible;
        const shouldFetchHeapSnapshot = shouldFetchHeapPanel;

        const autoShowDisasm = workspace.getConfiguration('eta.debug')
            .get<boolean>('autoShowDisassembly', false);
        const autoRefreshDisasmOnStop = workspace.getConfiguration('eta.debug')
            .get<boolean>('autoRefreshDisassemblyOnStop', true);
        const autoRefreshViewsOnStop = workspace.getConfiguration('eta.debug')
            .get<boolean>('autoRefreshViewsOnStop', false);
        const autoShowEnvironment = workspace.getConfiguration('eta.debug')
            .get<boolean>('autoShowEnvironment', false);
        if (autoShowEnvironment && extensionCtx && !EnvironmentInspectorPanel.current()) {
            EnvironmentInspectorPanel.createOrShow(extensionCtx);
        }
        const environmentPanel = EnvironmentInspectorPanel.current();
        const environmentPanelVisible = environmentPanel?.isVisible() ?? false;
        const providerScope = disasmProvider ? disasmProvider.currentScope() : 'current';
        // When disassembly auto-refresh is enabled, refresh on every stop so
        // the first breakpoint has data even before the UI view becomes visible.
        const shouldRefreshDisasmCurrent = autoRefreshDisasmOnStop;
        const shouldFetchChildren = autoRefreshViewsOnStop && childProcViewVisible;
        const shouldFetchEnvironment =
            environmentViewVisible || environmentPanelVisible || autoRefreshViewsOnStop;

        const heapPromise = shouldFetchHeapSnapshot
            ? session.customRequest('eta/heapSnapshot', {
                includeKinds: shouldFetchHeapPanel,
                includeRoots: true,
                maxObjectsScanned: shouldFetchHeapPanel ? 120000 : 0,
                maxKindRows: shouldFetchHeapPanel ? 200 : 0,
                maxRootsPerCategory: 600,
            }) as Promise<HeapSnapshot>
            : Promise.resolve(undefined);

        const disasmPromise = shouldRefreshDisasmCurrent
            ? session.customRequest('eta/disassemble', { scope: 'current' }) as Promise<DisassemblyResult>
            : Promise.resolve(undefined);

        const childrenPromise = shouldFetchChildren
            ? session.customRequest('eta/childProcesses') as Promise<{ children: ChildProcessInfo[] }>
            : Promise.resolve(undefined);

        const environmentPromise = shouldFetchEnvironment
            ? session.customRequest(
                'eta/environment',
                buildEnvironmentRequestArgs(session),
            ) as Promise<EnvironmentSnapshot>
            : Promise.resolve(undefined);

        const [heapResult, currentDisasmResult, childrenResult, environmentResult] = await Promise.allSettled([
            heapPromise,
            disasmPromise,
            childrenPromise,
            environmentPromise,
        ]);

        if (shouldFetchHeapSnapshot) {
            if (heapResult.status === 'fulfilled') {
                const snap = heapResult.value as HeapSnapshot;
                if (shouldFetchHeapPanel && heapPanel) {
                    heapPanel.applySnapshot(snap);
                }
            } else {
                const msg = heapResult.reason instanceof Error
                    ? heapResult.reason.message
                    : String(heapResult.reason);
                if (shouldFetchHeapPanel && heapPanel) {
                    if (/must be paused/i.test(msg)) {
                        heapPanel.showIdle('Pause the VM (breakpoint or step) to inspect the heap.');
                    } else {
                        heapPanel.showError(msg);
                    }
                }
                this.channel.appendLine(`[DAP] eta/heapSnapshot refresh failed: ${msg}`);
            }
        }

        if (shouldFetchEnvironment) {
            if (environmentResult.status === 'fulfilled') {
                const env = environmentResult.value as EnvironmentSnapshot;
                environmentProvider?.applyEnvironment(env);
                environmentPanel?.applyEnvironment(env);
            } else {
                environmentProvider?.applyEnvironment(undefined);
                const msg = environmentResult.reason instanceof Error
                    ? environmentResult.reason.message
                    : String(environmentResult.reason);
                if (environmentPanel) {
                    if (/must be paused/i.test(msg)) {
                        environmentPanel.showIdle(
                            'Pause the VM (breakpoint or step) to inspect lexical environments.',
                        );
                    } else {
                        environmentPanel.showError(msg);
                    }
                }
                this.channel.appendLine(`[DAP] eta/environment refresh failed: ${msg}`);
            }
        }

        if (shouldRefreshDisasmCurrent) {
            if (currentDisasmResult.status === 'fulfilled') {
                let disasmResult = currentDisasmResult.value as DisassemblyResult;
                // First-stop race hardening: if the first response carries no
                // instruction rows, retry once shortly after stop handling settles.
                if (!EtaDebugAdapterTracker.DISASM_INSTR_RE.test(disasmResult?.text ?? '')) {
                    try {
                        await new Promise<void>(resolve => setTimeout(resolve, 20));
                        const retry = await session.customRequest(
                            'eta/disassemble',
                            { scope: 'current' },
                        ) as DisassemblyResult;
                        if (EtaDebugAdapterTracker.DISASM_INSTR_RE.test(retry?.text ?? '')) {
                            disasmResult = retry;
                        }
                    } catch (err: any) {
                    }
                }
                disasmTreeProvider?.applyResult(disasmResult);
                if (disasmProvider && providerScope === 'current') {
                    disasmProvider.applyResult(disasmResult, 'current');
                }
            } else {
                const msg = currentDisasmResult.reason instanceof Error
                    ? currentDisasmResult.reason.message
                    : String(currentDisasmResult.reason);
                disasmTreeProvider?.applyResult(undefined);
                if (disasmProvider && providerScope === 'current') {
                    disasmProvider.applyResult(undefined, 'current');
                }
                this.channel.appendLine(`[DAP] eta/disassemble(current) refresh failed: ${msg}`);
            }
        }

        if (disasmProvider && autoShowDisasm && autoRefreshDisasmOnStop) {
            await autoShowDisassemblyOnStop(disasmProvider, true);
        }

        if (shouldFetchChildren) {
            if (childrenResult.status === 'fulfilled') {
                const payload = childrenResult.value as { children: ChildProcessInfo[] } | undefined;
                childProcProvider?.updateChildren(payload?.children ?? []);
            } else {
                childProcProvider?.updateChildren([]);
                const msg = childrenResult.reason instanceof Error
                    ? childrenResult.reason.message
                    : String(childrenResult.reason);
                this.channel.appendLine(`[DAP] eta/childProcesses refresh failed: ${msg}`);
            }
        }
    }

    onError(error: Error): void {
        if (this.programOutputFlushTimer) {
            clearTimeout(this.programOutputFlushTimer);
            this.programOutputFlushTimer = undefined;
        }
        this.flushProgramOutput();
        this.channel.appendLine(`[DAP] Adapter error: ${error.message}`);
    }

    onExit(code: number | undefined, signal: string | undefined): void {
        if (this.programOutputFlushTimer) {
            clearTimeout(this.programOutputFlushTimer);
            this.programOutputFlushTimer = undefined;
        }
        this.flushProgramOutput();
        this.channel.appendLine(
            `[DAP] Adapter exited (code=${code ?? 'null'}, signal=${signal ?? 'null'}).`
        );
    }
}

class EtaDebugAdapterFactory implements DebugAdapterDescriptorFactory {
    constructor(
        private readonly dapPath: string,
        private readonly channel: LogOutputChannel,
    ) {}

    createDebugAdapterDescriptor(session: DebugSession): DebugAdapterDescriptor {
        const launchConfig = session.configuration ?? {};
        const modulePath = typeof launchConfig.modulePath === 'string' && launchConfig.modulePath.length > 0
            ? launchConfig.modulePath
            : resolveModulePath();
        const env: { [key: string]: string } = {};
        for (const [k, v] of Object.entries(process.env)) {
            if (v !== undefined) { env[k] = v; }
        }
        const configEnv = launchConfig.env;
        if (configEnv && typeof configEnv === 'object' && !Array.isArray(configEnv)) {
            for (const [k, v] of Object.entries(configEnv)) {
                if (typeof v === 'string') env[k] = v;
            }
        }
        if (modulePath) {
            env['ETA_MODULE_PATH'] = modulePath;
        }
        // std.ui apps show in an editor panel instead of an external browser.
        if (workspace.getConfiguration('eta.ui').get<boolean>('openInEditor', true) && !('ETA_UI' in (configEnv ?? {}))) {
            env['ETA_UI'] = 'none';
        }

        const dapArgs: string[] = [];
        if (launchConfig.trace === true) {
            dapArgs.push('--trace-protocol');
        }

        const options: { env: { [key: string]: string }; cwd?: string } = { env };
        if (typeof launchConfig.cwd === 'string' && launchConfig.cwd.length > 0) {
            options.cwd = launchConfig.cwd;
        }

        this.channel.info(`[DAP] Launching: ${this.dapPath}`);
        this.channel.info(`[DAP] ETA_MODULE_PATH: ${modulePath || '(not set)'}`);

        return new DebugAdapterExecutable(this.dapPath, dapArgs, options);
    }
}
