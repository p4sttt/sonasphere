// keep offsets stable and preserve indentation that belongs to a multiline literal.
function maskLiterals(source, starts, continued) {
    const literals = /\/\/[^\r\n]*|\/\*[\s\S]*?(?:\*\/|$)|"(?:\\[\s\S]|[^"\\])*(?:"|\\?$)/g;
    let next = 1;
    return source.replace(literals, (token, offset) => {
        while (next < starts.length && starts[next] <= offset) ++next;
        while (next < starts.length && starts[next] < offset + token.length) continued.add(next++);
        return token.replace(/[^\r\n]/g, token.startsWith('/') ? ';' : '@');
    });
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
                if (!cells.length || !/^[ \t]*(?:\{.*\}[ \t]*)?,?[ \t;]*$/.test(masked.slice(i + 1))) return;
                return { name: prefix[1], cells, trailingComma: !cell, suffix: line.slice(i + 1) };
            }
            if (!cell) return;
            start = i + 1;
        } else if (!stack.length && ')}'.includes(ch)) {
            return;
        }
    }
}

// apply whitespace edits to the source and its mask in lockstep.
function normalizeLine(text, mask, indent, continued) {
    const begin = mask.search(/[^ \t]/);
    if (begin < 0) return { text: continued ? text : '', mask: '' };
    const end = mask.trimEnd().length;
    let source = continued ? text.slice(0, begin) : indent;
    let code = continued ? mask.slice(0, begin) : indent;
    const body = mask.slice(begin, end);
    // match note names before identifiers so a negative octave stays part of the note.
    const tokens = /[A-G][#b]?-\d\w*|\w+|@+|;+|[^ \t]/g;
    let last = 0;
    let spaceAfter = false;
    let hasOperand = false;
    for (const match of body.matchAll(tokens)) {
        const token = match[0];
        const binary = /^[+*/=]$/.test(token) || (token === '-' && hasOperand);
        let gap = body.slice(last, match.index);
        if (token === ',' || (spaceAfter && /^[)\]}]$/.test(token))) gap = '';
        else if (last && (binary || spaceAfter)) gap = ' ';
        last = match.index + token.length;
        source += gap + text.slice(begin + match.index, begin + last);
        code += gap + token;
        const statement = match.index === 0 && (token === 'ret' || token === 'play');
        spaceAfter = binary || token === ',' || statement;
        if (!token.startsWith(';')) {
            hasOperand = !spaceAfter && /[\w@)\]}]$/.test(token);
        }
    }
    return { text: source, mask: code };
}

function formatDocument(source, tabSize, firstLine = 0, lastLine = Infinity) {
    const breaks = /\r\n|\n|\r/g;
    const starts = [0];
    for (const match of source.matchAll(breaks)) starts.push(match.index + match[0].length);
    const continued = new Set();
    const masks = maskLiterals(source, starts, continued).split(breaks);
    const lines = source.split(breaks);
    const formatted = lines.slice();
    let rows = [];
    let depth = 0;
    function flush() {
        if (rows.length > 1) {
            const nameWidth = Math.max(...rows.map(row => row.name.length));
            for (let start = 0; start < rows.length;) {
                let end = start + 1;
                const count = rows[start].pattern?.cells.length;
                while (count && end < rows.length && rows[end].pattern?.cells.length === count) ++end;
                const group = rows.slice(start, end);
                const widths = group.length > 1 ? group[0].pattern.cells.map((_, i) =>
                    Math.max(...group.map(row => row.pattern.cells[i].length))) : [];
                for (const row of group) {
                    let value = row.value;
                    if (widths.length) {
                        const { cells, trailingComma, suffix } = row.pattern;
                        value = '[' + cells.map((cell, i) => cell.padEnd(widths[i])).join(', ') +
                            (trailingComma ? ',' : '') + ']' + suffix;
                    }
                    formatted[row.line] = row.indent + row.name.padEnd(nameWidth) + ' = ' + value;
                }
                start = end;
            }
        }
        rows = [];
    }
    for (let line = 0; line <= Math.min(lastLine, lines.length - 1); ++line) {
        const mask = masks[line];
        if (line >= firstLine) {
            const leading = mask.match(/^\s*([)\]}]*)/)[1].length;
            const indent = ' '.repeat(Math.max(0, depth - leading) * tabSize);
            const normalized = normalizeLine(lines[line], mask, indent, continued.has(line));
            formatted[line] = normalized.text;
            const assignment = /^ *([A-Za-z_][A-Za-z0-9_]*) = /.exec(normalized.mask);
            if (!assignment || (rows.length && rows[0].indent !== indent)) flush();
            if (assignment) {
                rows.push({ line, indent, name: assignment[1],
                    value: normalized.text.slice(assignment[0].length),
                    pattern: pattern(normalized.text, normalized.mask) });
            }
        }
        for (const ch of mask) {
            if (closing[ch]) ++depth;
            else if (')]}'.includes(ch)) depth = Math.max(0, depth - 1);
        }
    }
    flush();
    return formatted.flatMap((text, line) => text === lines[line] ? [] : [{ line, text }]);
}

module.exports = { formatDocument };
