import type { Json } from './types.js';

const encoder = new TextEncoder();
const decoder = new TextDecoder('utf-8', { fatal: true, ignoreBOM: true });
const maxDepth = 64;

const enum Tag {
    Null,
    False,
    True,
    PositiveInteger,
    NegativeInteger,
    Float,
    String,
    Array,
    Object,
}

function utf8Size(value: string): number {
    let size = 0;
    for (let index = 0; index < value.length; index++) {
        const unit = value.charCodeAt(index);
        if (unit < 0x80) size++;
        else if (unit < 0x800) size += 2;
        else if (unit < 0xd800 || unit > 0xdfff) size += 3;
        else {
            const next = value.charCodeAt(++index);
            if (unit > 0xdbff || !(next >= 0xdc00 && next <= 0xdfff)) {
                throw new Error('Unpaired UTF-16 surrogate cannot be encoded as UTF-8');
            }
            size += 4;
        }
    }
    return size;
}

export class Writer {
    private bytes: Uint8Array;
    private offset = 0;

    constructor(private readonly maxBytes = Number.MAX_SAFE_INTEGER) {
        if (!Number.isSafeInteger(maxBytes) || maxBytes < 0) throw new Error('Invalid binary output limit');
        this.bytes = new Uint8Array(Math.min(64, maxBytes));
    }

    private reserve(size: number): number {
        if (size > this.maxBytes - this.offset) throw new Error('Binary output exceeds byte limit');
        const start = this.offset;
        const end = start + size;
        if (end > this.bytes.length) {
            const grown = new Uint8Array(Math.min(this.maxBytes, Math.max(end, this.bytes.length * 2)));
            grown.set(this.bytes);
            this.bytes = grown;
        }
        this.offset = end;
        return start;
    }

    u8(value: number): void {
        if (!Number.isInteger(value) || value < 0 || value > 0xff) throw new Error('Invalid unsigned byte');
        const start = this.reserve(1);
        this.bytes[start] = value;
    }

    varuint(value: number): void {
        if (!Number.isSafeInteger(value) || value < 0) throw new Error('Invalid unsigned varint');
        while (value >= 128) {
            this.u8(value % 128 + 128);
            value = Math.floor(value / 128);
        }
        this.u8(value);
    }

    u32(value: number): void {
        if (!Number.isInteger(value) || value < 0 || value > 0xffff_ffff) {
            throw new Error('Invalid unsigned 32-bit integer');
        }
        const start = this.reserve(4);
        new DataView(this.bytes.buffer).setUint32(start, value, true);
    }

    f64(value: number): void {
        if (!Number.isFinite(value)) throw new Error('Invalid finite float');
        const start = this.reserve(8);
        new DataView(this.bytes.buffer).setFloat64(start, value, true);
    }

    string(value: string): void {
        if (typeof value !== 'string') throw new Error('Invalid binary string');
        if (value.length > this.maxBytes - this.offset) throw new Error('Binary output exceeds byte limit');
        const size = utf8Size(value);
        this.varuint(size);
        const start = this.reserve(size);
        encoder.encodeInto(value, this.bytes.subarray(start, start + size));
    }

    value(value: Json): void {
        this.writeValue(value, 0);
    }

    private writeValue(value: Json, depth: number): void {
        if (value === null) {
            this.u8(Tag.Null);
        } else if (typeof value === 'boolean') {
            this.u8(value ? Tag.True : Tag.False);
        } else if (typeof value === 'number') {
            if (Number.isSafeInteger(value) && !Object.is(value, -0)) {
                this.u8(value < 0 ? Tag.NegativeInteger : Tag.PositiveInteger);
                this.varuint(Math.abs(value));
            } else {
                this.u8(Tag.Float);
                this.f64(value);
            }
        } else if (typeof value === 'string') {
            this.u8(Tag.String);
            this.string(value);
        } else if (typeof value === 'object') {
            if (depth >= maxDepth) throw new Error('Binary value nesting exceeds depth limit');
            if (Array.isArray(value)) {
                this.u8(Tag.Array);
                this.varuint(value.length);
                for (let index = 0; index < value.length; index++) {
                    if (!Object.hasOwn(value, index)) throw new Error('Sparse arrays cannot be encoded');
                    this.writeValue(value[index], depth + 1);
                }
            } else {
                const proto = Object.getPrototypeOf(value);
                if (proto !== Object.prototype && proto !== null) throw new Error('Expected a plain binary value object');
                const entries = Object.entries(value);
                this.u8(Tag.Object);
                this.varuint(entries.length);
                for (const [key, entry] of entries) {
                    this.string(key);
                    this.writeValue(entry, depth + 1);
                }
            }
        } else {
            throw new Error('Unsupported binary value');
        }
    }

    finish(): Uint8Array {
        return this.bytes.slice(0, this.offset);
    }
}

export class Reader {
    private offset = 0;
    private readonly view: DataView;

    constructor(private readonly bytes: Uint8Array) {
        this.view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    }

    private take(size: number): number {
        if (size > this.bytes.length - this.offset) throw new Error('Truncated binary input');
        const start = this.offset;
        this.offset += size;
        return start;
    }

    u8(): number {
        return this.bytes[this.take(1)];
    }

    varuint(): number {
        let value = 0;
        for (let index = 0; index < 8; index++) {
            const byte = this.u8();
            const digit = byte % 128;
            value += digit * 128 ** index;
            if (!Number.isSafeInteger(value)) throw new Error('Unsigned varint exceeds safe integer range');
            if (byte < 128) {
                if (index !== 0 && digit === 0) throw new Error('Noncanonical unsigned varint');
                return value;
            }
        }
        throw new Error('Unsigned varint exceeds safe integer range');
    }

    u32(): number {
        return this.view.getUint32(this.take(4), true);
    }

    f64(): number {
        const value = this.view.getFloat64(this.take(8), true);
        if (!Number.isFinite(value)) throw new Error('Invalid finite float');
        return value;
    }

    string(): string {
        const size = this.varuint();
        const start = this.take(size);
        return decoder.decode(this.bytes.subarray(start, start + size));
    }

    value(): Json {
        return this.readValue(0);
    }

    private count(minimumBytes: number): number {
        const count = this.varuint();
        if (count > Math.floor((this.bytes.length - this.offset) / minimumBytes)) {
            throw new Error('Binary container count exceeds remaining input');
        }
        return count;
    }

    private readValue(depth: number): Json {
        switch (this.u8()) {
            case Tag.Null: return null;
            case Tag.False: return false;
            case Tag.True: return true;
            case Tag.PositiveInteger: return this.varuint();
            case Tag.NegativeInteger: {
                const magnitude = this.varuint();
                if (magnitude === 0) throw new Error('Noncanonical negative integer');
                return -magnitude;
            }
            case Tag.Float: return this.f64();
            case Tag.String: return this.string();
            case Tag.Array: {
                if (depth >= maxDepth) throw new Error('Binary value nesting exceeds depth limit');
                const count = this.count(1);
                const result: Json[] = [];
                for (let index = 0; index < count; index++) result.push(this.readValue(depth + 1));
                return result;
            }
            case Tag.Object: {
                if (depth >= maxDepth) throw new Error('Binary value nesting exceeds depth limit');
                const count = this.count(2);
                const result: Record<string, Json> = {};
                for (let index = 0; index < count; index++) {
                    const key = this.string();
                    if (Object.hasOwn(result, key)) throw new Error('Duplicate binary object key');
                    Object.defineProperty(result, key, {
                        value: this.readValue(depth + 1),
                        enumerable: true,
                        writable: true,
                        configurable: true,
                    });
                }
                return result;
            }
            default: throw new Error('Invalid binary value tag');
        }
    }

    done(): void {
        if (this.offset !== this.bytes.length) throw new Error('Trailing binary input');
    }
}
