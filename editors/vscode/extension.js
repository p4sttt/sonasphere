const vscode = require('vscode');
const { LanguageClient, TransportKind } = require('vscode-languageclient/node');

let client;

async function activate() {
    const command = vscode.workspace.getConfiguration('sona').get('serverPath');
    client = new LanguageClient('sona', 'Sonasphere',
        { command, transport: TransportKind.stdio },
        { documentSelector: [{ scheme: 'file', language: 'sona' }, { scheme: 'untitled', language: 'sona' }] });
    await client.start();
}

async function deactivate() {
    if (client) await client.stop();
}

module.exports = { activate, deactivate };
