const vscode = require('vscode');
const { LanguageClient, TransportKind } = require('vscode-languageclient/node');

const { formatPatterns } = require('./pattern_format');

let client;

async function activate(context) {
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
        })
    );
    const command = vscode.workspace.getConfiguration('sona').get('serverPath');
    client = new LanguageClient('sona', 'Sonasphere',
        { command, transport: TransportKind.stdio },
        { documentSelector: selector });
    await client.start();
}

async function deactivate() {
    if (client) await client.stop();
}

module.exports = { activate, deactivate };
