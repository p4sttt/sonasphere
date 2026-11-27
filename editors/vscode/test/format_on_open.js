// run as an extension test in a fresh vscode window with no .sona documents open.
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const os = require('node:os');
const path = require('node:path');
const vscode = require('vscode');

async function waitFor(predicate, message) {
    for (let i = 0; i < 100; ++i) {
        if (await predicate()) return;
        await new Promise(resolve => setTimeout(resolve, 100));
    }
    assert.fail(message);
}

exports.run = async () => {
    const folder = await fs.mkdtemp(path.join(os.tmpdir(), 'sona-format-on-open-'));
    try {
        const file = path.join(folder, 'beat.sona');
        await fs.writeFile(file, '\nmeter = 3/ 5\nwith bank as kit {\nlow=[bd,-]\nbackbeat=[-,sd]\n}\n');
        const document = await vscode.workspace.openTextDocument(file);
        const editor = await vscode.window.showTextDocument(document);
        assert.equal(document.languageId, 'sona');
        editor.options = { tabSize: 4, insertSpaces: true };
        const extension = vscode.extensions.getExtension('sonasphere.sona');
        await waitFor(() => extension.isActive, 'opening beat.sona must activate sonasphere');
        // the workbench loads the language configuration separately from the extension host.
        const bracket = new vscode.Position(3, document.lineAt(3).text.indexOf('['));
        await waitFor(async () => {
            editor.selection = new vscode.Selection(bracket, bracket);
            await vscode.commands.executeCommand('editor.action.jumpToBracket');
            return editor.selection.active.isAfter(bracket);
        }, 'the sona pattern brackets must match');
        const version = document.version;
        await vscode.commands.executeCommand('editor.action.formatDocument');
        await waitFor(() => document.version > version, 'format document must edit the buffer');
        assert.equal(document.getText(),
            '\nmeter = 3 / 5\nwith bank as kit {\n    low      = [bd, - ]\n    backbeat = [- , sd]\n}\n');
        const start = new vscode.Position(0, 0);
        editor.selection = new vscode.Selection(start, start);
        for (const open of ['(', '[', '{']) {
            await vscode.commands.executeCommand('default:type', { text: open });
        }
        assert.equal(document.lineAt(0).text, '([{}])');
        assert.equal(editor.selection.active.character, 3);
    } finally {
        await fs.rm(folder, {recursive: true, force: true});
    }
};
