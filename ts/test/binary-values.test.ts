import assert from 'node:assert/strict';
import { test } from 'node:test';
import { Reader, Writer } from '../replication/binary-values.js';
import type { Json } from '../replication/types.js';

function encode(value: Json): Uint8Array {
    const writer = new Writer();
    writer.value(value);
    return writer.finish();
}

function decode(bytes: Uint8Array): Json {
    const reader = new Reader(bytes);
    const value = reader.value();
    reader.done();
    return value;
}

test('round-trips JSON extension values and UTF-8 object keys', () => {
    const input = {
        'β': ['\uFEFFfirst', '川 🦆', null, false, true, 1.25, -5, Number.MAX_SAFE_INTEGER,
            Number.MIN_SAFE_INTEGER, Number.MIN_VALUE, -0, Number.MAX_VALUE],
        extra: { ['__proto__']: { polluted: true }, constructor: 'a string', '': [] },
    } satisfies Json;
    const value = decode(encode(input));
    assert.deepEqual(value, input);
    assert.deepEqual(Object.keys(value as object), ['β', 'extra']);
    assert.equal(Object.getPrototypeOf((value as typeof input).extra), Object.prototype);
    assert.equal(({} as Record<string, unknown>).polluted, undefined);
});

test('round-trips unsigned numbers and supports decoding a framed subarray', () => {
    const numbers = [0, 1, 127, 128, 16383, 16384, 2 ** 32, 2 ** 49, Number.MAX_SAFE_INTEGER];
    const writer = new Writer();
    writer.u8(9);
    writer.u32(0x1234_5678);
    writer.f64(-2.5);
    for (const number of numbers) writer.varuint(number);
    const bytes = writer.finish();
    assert.deepEqual([...bytes.subarray(1, 5)], [0x78, 0x56, 0x34, 0x12]);
    const reader = new Reader(bytes.subarray(1));
    assert.equal(reader.u32(), 0x1234_5678);
    assert.equal(reader.f64(), -2.5);
    for (const number of numbers) assert.equal(reader.varuint(), number);
    reader.done();
    assert.throws(() => reader.u8(), /Truncated/);
});

test('enforces the byte limit before growing the output', () => {
    const writer = new Writer(130);
    for (let index = 0; index < 130; index++) writer.u8(index);
    assert.deepEqual([...writer.finish()], Array.from({ length: 130 }, (_, index) => index));
    assert.throws(() => writer.u8(0), /byte limit/);
    const strings = new Writer(5);
    strings.string('🦆');
    assert.equal(strings.finish().length, 5);
    assert.throws(() => new Writer(4).string('🦆'), /byte limit/);
});

test('rejects invalid numbers, unsupported values, and invalid UTF-8', () => {
    assert.throws(() => new Writer().u8(256), /unsigned byte/);
    assert.throws(() => new Writer().u32(-1), /unsigned 32-bit/);
    assert.throws(() => new Writer().varuint(1.5), /unsigned varint/);
    assert.throws(() => encode(Infinity), /finite float/);
    assert.throws(() => encode(undefined as unknown as Json), /Unsupported/);
    assert.throws(() => encode(new Array(2)), /Sparse/);
    assert.throws(() => encode(new Date() as unknown as Json), /plain/);
    assert.throws(() => encode('\uD800'), /surrogate/);
    assert.throws(() => new Reader(Uint8Array.of(1, 0xff)).string(), /UTF-8/i);
    assert.throws(() => new Reader(Uint8Array.of(0, 0, 0, 0, 0, 0, 0xf0, 0x7f)).f64(), /finite float/);
});

test('rejects malformed or out-of-range unsigned varints', () => {
    assert.throws(() => new Reader(Uint8Array.of(0x80)).varuint(), /Truncated/);
    assert.throws(() => new Reader(Uint8Array.of(0x83, 0)).varuint(), /Noncanonical/);
    assert.throws(() => new Reader(Uint8Array.of(0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 16))
        .varuint(), /safe integer/);
    assert.throws(() => new Reader(new Uint8Array(8).fill(0x80)).varuint(), /safe integer/);
});

test('rejects invalid tags, truncated fields, trailing bytes, and duplicate object keys', () => {
    assert.throws(() => decode(Uint8Array.of(0xff)), /tag/);
    assert.throws(() => decode(Uint8Array.of(6, 2, 65)), /Truncated/);
    assert.throws(() => decode(Uint8Array.of(0, 0)), /Trailing/);
    assert.throws(() => decode(Uint8Array.of(8, 2, 1, 120, 0, 1, 120, 0)), /Duplicate/);
    assert.throws(() => decode(Uint8Array.of(4, 0)), /negative integer/);
});

test('bounds untrusted container counts and nesting depth', () => {
    for (const tag of [7, 8]) {
        const writer = new Writer();
        writer.u8(tag);
        writer.varuint(Number.MAX_SAFE_INTEGER);
        assert.throws(() => decode(writer.finish()), /count exceeds remaining input/);
    }
    let nested: Json = null;
    const overDepth = new Writer();
    for (let index = 0; index < 65; index++) {
        nested = [nested];
        overDepth.u8(7);
        overDepth.varuint(1);
    }
    overDepth.value(null);
    assert.throws(() => encode(nested), /depth limit/);
    assert.throws(() => decode(overDepth.finish()), /depth limit/);
});
