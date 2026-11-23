// run as an extension test in a fresh vscode window with no .sona documents open.
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const os = require('node:os');
const path = require('node:path');
const vscode = require('vscode');

exports.run = async () => {
    const folder = await fs.mkdtemp(path.join(os.tmpdir(), 'sona-format-on-open-'));
    try {
        const file = path.join(folder, 'beat.sona');
        await fs.writeFile(file, 'with bank as kit {\nlow=[bd,-]\nbackbeat=[-,sd]\n}\n');
        const document = await vscode.workspace.openTextDocument(file);
        const editor = await vscode.window.showTextDocument(document);
        assert.equal(document.languageId, 'sona');
        editor.options = { tabSize: 4, insertSpaces: true };
        const extension = vscode.extensions.getExtension('sonasphere.sona');
        for (let i = 0; i < 50 && !extension.isActive; ++i) {
            await new Promise(resolve => setTimeout(resolve, 100));
        }
        assert.ok(extension.isActive, 'opening beat.sona must activate sonasphere');
        await vscode.commands.executeCommand('editor.action.formatDocument');
        assert.equal(document.getText(),
            'with bank as kit {\n    low      = [bd, - ]\n    backbeat = [- , sd]\n}\n');
    } finally {
        await fs.rm(folder, {recursive: true, force: true});
    }
};
