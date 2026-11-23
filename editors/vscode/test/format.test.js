const test = require('node:test');
const assert = require('node:assert/strict');
const { formatDocument } = require('../pattern_format');

function formatted(source, ...range) {
    const lines = source.split('\n');
    for (const edit of formatDocument(source, 4, ...range)) lines[edit.line] = edit.text;
    return lines.join('\n');
}

test('format the clip and the surrounding document when only one track is a bare list', () => {
    const input = [
        'with boom_bap as kit {', '   low=[bd, -]', ' metal=clip {  ',
        '  [hh,sub { hh,hh }] , ', ' echo   ', '        }', '}', 'play clip { ',
        ' parallel=[kit::low,kit::metal], ', '}'
    ].join('\n');
    const result = [
        'with boom_bap as kit {', '    low   = [bd, -]', '    metal = clip {',
        '        [hh, sub { hh, hh }],', '        echo', '    }', '}', 'play clip {',
        '    parallel = [kit::low, kit::metal],', '}'
    ].join('\n');
    assert.equal(formatted(input), result);
    assert.equal(formatted(result), result);
});

test('align cells with modifiers, a nested subdivision, and a trailing comment', () => {
    const input = 'x=[a, sub { b, c }] { effects=[echo {}] } // a=b\nlong=[bd, -] { effects=[] }';
    const result = 'x    = [a , sub { b, c }] { effects = [echo {}] } // a=b\nlong = [bd, -           ] { effects = [] }';
    assert.equal(formatted(input), result);
    assert.equal(formatted(result), result);
});

test('retain literal bytes and comment text across lines and selection boundaries', () => {
    const input = ['with bank as kit {', ' s="x,= {   ', '   y }"  ', ' /* = {', ' } */',
        ' a=[x,y]', ' b=[k,l]', '}'].join('\n');
    const result = ['with bank as kit {', '    s = "x,= {   ', '   y }"', '    /* = {', ' } */',
        '    a = [x, y]', '    b = [k, l]', '}'].join('\n');
    assert.equal(formatted(input), result);
    assert.equal(formatted(input, 5, 6), input.replace(' a=[x,y]\n b=[k,l]', '    a = [x, y]\n    b = [k, l]'));
});
