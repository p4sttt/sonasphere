// mask delimiters inside strings and comments while preserving line and character offsets.
function maskLiterals(source) {
    const literals = /\/\/[^\r\n]*|\/\*[\s\S]*?(?:\*\/|$)|"(?:\\[\s\S]|[^"\\])*(?:"|\\?$)/g;
    return source.replace(literals, token =>
        token.replace(/[^\r\n]/g, token.startsWith('/') ? ';' : '@'));
}

const closing = { '(': ')', '{': '}', '[': ']' };

function pattern(line, masked) {
    const prefix = /^[ \t]*([A-Za-z_][A-Za-z0-9_]*)[ \t]*=[ \t]*\[/.exec(masked);
    if (!prefix) return;
    const cells = [];
    const stack = [];
    let start = prefix[0].length;
    for (let i = start; i < masked.length; ++i) {
        const ch = masked[i];
        if (closing[ch]) {
            stack.push(closing[ch]);
        } else if (stack.length && ')]}'.includes(ch)) {
            if (stack.pop() !== ch) return;
        } else if (!stack.length && (ch === ',' || ch === ']')) {
            const cell = line.slice(start, i).trim();
            if (cell) cells.push(cell);
            if (ch === ']') {
                if (!cells.length || !/^[ \t;]*$/.test(masked.slice(i + 1))) return;
                return { name: prefix[1], cells, trailingComma: !cell, suffix: line.slice(i + 1) };
            }
            if (!cell) return;
            start = i + 1;
        } else if (!stack.length && ')}'.includes(ch)) {
            return;
        }
    }
}

function formatPatterns(source, tabSize, firstLine = 0, lastLine = Infinity) {
    const lines = source.split(/\r\n|\n|\r/);
    const masked = maskLiterals(source).split(/\r\n|\n|\r/);
    const edits = [];
    let rows = [];
    let depth = 0;
    function flush() {
        if (rows.length > 1) {
            const nameWidth = Math.max(...rows.map(row => row.name.length));
            const widths = rows[0].cells.map((_, i) =>
                Math.max(...rows.map(row => row.cells[i].length)));
            for (const row of rows) {
                const cells = row.cells.map((cell, i) => cell.padEnd(widths[i]));
                const indent = ' '.repeat(row.depth * tabSize);
                const text = indent + row.name.padEnd(nameWidth) + ' = [' + cells.join(', ') +
                    (row.trailingComma ? ',' : '') + ']' + row.suffix;
                if (text !== lines[row.line]) edits.push({ line: row.line, text });
            }
        }
        rows = [];
    }
    for (let line = 0; line <= Math.min(lastLine, lines.length - 1); ++line) {
        const row = line >= firstLine && pattern(lines[line], masked[line]);
        if (!row || (rows.length && rows[0].cells.length !== row.cells.length)) flush();
        if (row) rows.push({ ...row, line, depth });
        for (const ch of masked[line]) {
            if (closing[ch]) ++depth;
            else if (')]}'.includes(ch)) depth = Math.max(0, depth - 1);
        }
    }
    flush();
    return edits;
}

module.exports = { formatPatterns };
