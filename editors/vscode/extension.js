const vscode = require('vscode');
const { formatPatterns } = require('./pattern_format');

let client;

async function startLanguageServer(selector) {
    try {
        const { LanguageClient, TransportKind } = require('vscode-languageclient/node');
        const command = vscode.workspace.getConfiguration('sona').get('serverPath');
        client = new LanguageClient('sona', 'Sonasphere',
            { command, transport: TransportKind.stdio }, { documentSelector: selector });
        await client.start();
    } catch (error) {
        console.error('Sonasphere: failed to start sona-lsp', error);
    }
}

function activate(context) {
    const selector = [{ scheme: 'file', language: 'sona' }, { scheme: 'untitled', language: 'sona' }];
    function edits(doc, options, range) {
        const lastLine = range && range.end.line - (range.end.character === 0 ? 1 : 0);
        return formatPatterns(doc.getText(), options.tabSize, range?.start.line, lastLine)
            .map(edit => vscode.TextEdit.replace(doc.lineAt(edit.line).range, edit.text));
    }
    context.subscriptions.push(
        vscode.languages.registerDocumentFormattingEditProvider(selector, {
            provideDocumentFormattingEdits: (doc, options) => edits(doc, options)
        }),
        vscode.languages.registerDocumentRangeFormattingEditProvider(selector, {
            provideDocumentRangeFormattingEdits: (doc, range, options) => edits(doc, options, range)
        }),
        vscode.commands.registerTextEditorCommand('sona.alignTracks', (editor, builder) => {
            if (editor.document.languageId !== 'sona') return;
            const changes = edits(editor.document, editor.options);
            for (const change of changes) builder.replace(change.range, change.newText);
            if (!changes.length) {
                const message = vscode.l10n.t('Sona found no adjacent tracks of equal length that need alignment.');
                vscode.window.setStatusBarMessage(message, 4000);
            }
        })
    );

    if (vscode.workspace.isTrusted) {
        void startLanguageServer(selector);
    } else {
        context.subscriptions.push(vscode.workspace.onDidGrantWorkspaceTrust(() => startLanguageServer(selector)));
    }
}

async function deactivate() {
    if (client?.isRunning()) await client.stop();
}

module.exports = { activate, deactivate };
