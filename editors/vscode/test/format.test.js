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

test('space arithmetic without splitting notes, rests, or negative operands', () => {
    const cases = [
        ['meter = 3/ 5', 'meter = 3 / 5'],
        ['play clip { meter=3/4, duration=1_bar/2 }', 'play clip { meter = 3 / 4, duration = 1_bar / 2 }'],
        ['steps=[C-1,C#-1,Bb-1,-,-2,a-b,2*-3]', 'steps = [C-1, C#-1, Bb-1, -, -2, a - b, 2 * -3]'],
        ['ret -1+(3/2)*gain', 'ret -1 + (3 / 2) * gain'],
        ['x=a/* x/y */-1 // 3/ 4', 'x = a/* x/y */ - 1 // 3/ 4'],
        ['file="drums/a-b.wav"', 'file = "drums/a-b.wav"'],
        ['x=3/', 'x = 3 /']
    ];
    for (const [input, expected] of cases) {
        assert.equal(formatted(input), expected);
        assert.equal(formatted(expected), expected);
    }
    assert.equal(formatted('x=1/2\nmeter=3/ 5', 1, 1), 'x=1/2\nmeter = 3 / 5');
});

test('retain literal bytes and comment text across lines and selection boundaries', () => {
    const input = ['with bank as kit {', ' s="x,= {   ', '   y }"  ', ' /* = {', ' } */',
        ' a=[x,y]', ' b=[k,l]', '}'].join('\n');
    const result = ['with bank as kit {', '    s = "x,= {   ', '   y }"', '    /* = {', ' } */',
        '    a = [x, y]', '    b = [k, l]', '}'].join('\n');
    assert.equal(formatted(input), result);
    assert.equal(formatted(input, 5, 6), input.replace(' a=[x,y]\n b=[k,l]', '    a = [x, y]\n    b = [k, l]'));
});
