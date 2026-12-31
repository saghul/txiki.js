import assert from 'tjs:assert';

// exportKey('pkcs8') must return a PKCS#8 PrivateKeyInfo envelope for EC and
// RSA keys, not the raw SEC1/PKCS#1 form mbedtls writes. Assert the external
// format with a minimal DER parser, then re-import and use each key once.

const OID_EC_PUBLIC_KEY = [ 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01 ]; // 1.2.840.10045.2.1
const OID_PRIME256V1 = [ 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07 ];
const OID_SECP384R1 = [ 0x06, 0x05, 0x2b, 0x81, 0x04, 0x00, 0x22 ];
const OID_SECP521R1 = [ 0x06, 0x05, 0x2b, 0x81, 0x04, 0x00, 0x23 ];
const OID_RSA_ENCRYPTION = [ 0x06, 0x09, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01 ]; // 1.2.840.113549.1.1.1
const OID_NULL = [ 0x05, 0x00 ];

const SEC1_VERSION = '01'; // EC private key: version INTEGER 1
const PKCS1_VERSION = '00'; // RSA private key: version INTEGER 0, then modulus INTEGER

function hex(bytes) {
    return Array.from(bytes, b => b.toString(16).padStart(2, '0')).join('');
}

// Read one DER TLV at `offset`; returns its parts and the offset just past it.
function readTlv(bytes, offset = 0) {
    if (offset + 2 > bytes.length) {
        throw new Error('TLV header truncated');
    }

    const tag = bytes[offset];
    let length;
    let headerLen = 2;
    if (bytes[offset + 1] < 0x80) {
        length = bytes[offset + 1];
    } else {
        const n = bytes[offset + 1] & 0x7f;
        if (n === 0 || n > 4 || offset + 2 + n > bytes.length) {
            throw new Error('unsupported length encoding');
        }
        length = 0;
        for (let i = 0; i < n; i++) {
            length = length * 256 + bytes[offset + 2 + i];
        }
        headerLen = 2 + n;
    }

    const contentStart = offset + headerLen;
    if (contentStart + length > bytes.length) {
        throw new Error('TLV content truncated');
    }

    return {
        tag,
        contentStart,
        content: bytes.slice(contentStart, contentStart + length),
        end: contentStart + length,
    };
}

// Assert `der` is a well-formed PrivateKeyInfo with the expected
// AlgorithmIdentifier content, and that the inner privateKey OCTET STRING is
// a SEC1 (EC) / PKCS#1 (RSA) SEQUENCE with the expected version INTEGER.
function assertPkcs8(der, expectedAlgId, innerVersionHex, label) {
    const bytes = new Uint8Array(der);

    const outer = readTlv(bytes);
    assert.eq(outer.tag, 0x30, `${label}: outer SEQUENCE`);
    assert.eq(outer.end, bytes.length, `${label}: outer SEQUENCE covers the whole buffer`);

    let pos = outer.contentStart;

    const version = readTlv(bytes, pos);
    assert.eq(version.tag, 0x02, `${label}: version is INTEGER`);
    assert.eq(hex(version.content), '00', `${label}: version is 0`);
    pos = version.end;

    const alg = readTlv(bytes, pos);
    assert.eq(alg.tag, 0x30, `${label}: AlgorithmIdentifier is SEQUENCE`);
    assert.eq(hex(alg.content), hex(expectedAlgId), `${label}: AlgorithmIdentifier content`);
    pos = alg.end;

    const privateKey = readTlv(bytes, pos);
    assert.eq(privateKey.tag, 0x04, `${label}: privateKey is OCTET STRING`);
    assert.eq(privateKey.end, outer.end, `${label}: privateKey is the last field`);

    const inner = privateKey.content;
    const innerSeq = readTlv(inner);
    assert.eq(innerSeq.tag, 0x30, `${label}: inner key is SEQUENCE`);
    assert.eq(innerSeq.end, inner.length, `${label}: inner SEQUENCE covers the whole payload`);
    const innerVersion = readTlv(inner, innerSeq.contentStart);
    assert.eq(innerVersion.tag, 0x02, `${label}: inner version is INTEGER`);
    assert.eq(hex(innerVersion.content), innerVersionHex, `${label}: inner version value`);

    return privateKey.content;
}

// 1. ECDSA pkcs8 export: all curves, valid envelope, re-import + sign/verify
{
    const curves = [
        [ 'P-256', 'SHA-256', OID_PRIME256V1 ],
        [ 'P-384', 'SHA-384', OID_SECP384R1 ],
        [ 'P-521', 'SHA-512', OID_SECP521R1 ],
    ];

    for (const [curve, hash, curveOid] of curves) {
        const keyPair = await crypto.subtle.generateKey(
            { name: 'ECDSA', namedCurve: curve },
            true,
            [ 'sign', 'verify' ]
        );

        const der = await crypto.subtle.exportKey('pkcs8', keyPair.privateKey);
        assertPkcs8(der, [ ...OID_EC_PUBLIC_KEY, ...curveOid ], SEC1_VERSION, `ECDSA ${curve}`);

        const imported = await crypto.subtle.importKey('pkcs8', der, { name: 'ECDSA', namedCurve: curve }, true, [ 'sign' ]);
        const data = new TextEncoder().encode(`hello ${curve}`);
        const signature = await crypto.subtle.sign({ name: 'ECDSA', hash }, imported, data);
        const valid = await crypto.subtle.verify({ name: 'ECDSA', hash }, keyPair.publicKey, signature, data);
        assert.eq(valid, true, `ECDSA ${curve} re-imported key signs and verifies`);
    }
}

// 2. ECDH pkcs8 export: valid envelope, re-import derives the same secret
{
    const [alice, bob] = await Promise.all([
        crypto.subtle.generateKey({ name: 'ECDH', namedCurve: 'P-256' }, true, [ 'deriveBits' ]),
        crypto.subtle.generateKey({ name: 'ECDH', namedCurve: 'P-256' }, true, [ 'deriveBits' ]),
    ]);

    const der = await crypto.subtle.exportKey('pkcs8', alice.privateKey);
    assertPkcs8(der, [ ...OID_EC_PUBLIC_KEY, ...OID_PRIME256V1 ], SEC1_VERSION, 'ECDH P-256');

    const imported = await crypto.subtle.importKey('pkcs8', der, { name: 'ECDH', namedCurve: 'P-256' }, true, [ 'deriveBits' ]);

    const params = { name: 'ECDH', public: bob.publicKey };
    const secret1 = await crypto.subtle.deriveBits(params, alice.privateKey, 256);
    const secret2 = await crypto.subtle.deriveBits(params, imported, 256);
    assert.eq(hex(new Uint8Array(secret1)), hex(new Uint8Array(secret2)), 'ECDH re-imported key derives the same secret');
}

// 3. RSA-OAEP and RSA-PSS pkcs8 export (2048-bit, generated concurrently)
{
    const publicExponent = new Uint8Array([ 1, 0, 1 ]);
    const [ oaepKeyPair, pssKeyPair ] = await Promise.all([
        crypto.subtle.generateKey({ name: 'RSA-OAEP', modulusLength: 2048, publicExponent, hash: 'SHA-256' }, true, [ 'encrypt', 'decrypt' ]),
        crypto.subtle.generateKey({ name: 'RSA-PSS', modulusLength: 2048, publicExponent, hash: 'SHA-256' }, true, [ 'sign', 'verify' ]),
    ]);

    const oaepDer = await crypto.subtle.exportKey('pkcs8', oaepKeyPair.privateKey);
    assertPkcs8(oaepDer, [ ...OID_RSA_ENCRYPTION, ...OID_NULL ], PKCS1_VERSION, 'RSA-OAEP');

    const pssDer = await crypto.subtle.exportKey('pkcs8', pssKeyPair.privateKey);
    assertPkcs8(pssDer, [ ...OID_RSA_ENCRYPTION, ...OID_NULL ], PKCS1_VERSION, 'RSA-PSS');

    // Re-import and use each key once.
    const oaepImported = await crypto.subtle.importKey('pkcs8', oaepDer, { name: 'RSA-OAEP', hash: 'SHA-256' }, true, [ 'decrypt' ]);
    const ciphertext = await crypto.subtle.encrypt({ name: 'RSA-OAEP' }, oaepKeyPair.publicKey, new TextEncoder().encode('hello RSA'));
    const plaintext = await crypto.subtle.decrypt({ name: 'RSA-OAEP' }, oaepImported, ciphertext);
    assert.eq(new TextDecoder().decode(plaintext), 'hello RSA', 'RSA-OAEP re-imported key decrypts');

    const pssImported = await crypto.subtle.importKey('pkcs8', pssDer, { name: 'RSA-PSS', hash: 'SHA-256' }, true, [ 'sign' ]);
    const data = new TextEncoder().encode('hello RSA-PSS');
    const signature = await crypto.subtle.sign({ name: 'RSA-PSS', saltLength: 32 }, pssImported, data);
    const valid = await crypto.subtle.verify({ name: 'RSA-PSS', saltLength: 32 }, pssKeyPair.publicKey, signature, data);
    assert.eq(valid, true, 'RSA-PSS re-imported key signs and verifies');
}

// 4. RSA JWK import then pkcs8 export (also exercises exportJwk and sign on
// the stored envelope, which must re-parse through mbedtls)
{
    const publicExponent = new Uint8Array([ 1, 0, 1 ]);
    const keyPair = await crypto.subtle.generateKey({ name: 'RSA-PSS', modulusLength: 1024, publicExponent, hash: 'SHA-256' }, true, [ 'sign', 'verify' ]);

    const jwk = await crypto.subtle.exportKey('jwk', keyPair.privateKey);
    assert.eq(jwk.kty, 'RSA', 'JWK export has kty RSA');

    const imported = await crypto.subtle.importKey('jwk', jwk, { name: 'RSA-PSS', hash: 'SHA-256' }, true, [ 'sign' ]);

    const der = await crypto.subtle.exportKey('pkcs8', imported);
    assertPkcs8(der, [ ...OID_RSA_ENCRYPTION, ...OID_NULL ], PKCS1_VERSION, 'RSA JWK-imported');

    const data = new TextEncoder().encode('hello JWK RSA');
    const signature = await crypto.subtle.sign({ name: 'RSA-PSS', saltLength: 32 }, imported, data);
    const valid = await crypto.subtle.verify({ name: 'RSA-PSS', saltLength: 32 }, keyPair.publicKey, signature, data);
    assert.eq(valid, true, 'JWK-imported key signs and verifies');
}

// 5. Ed25519/X25519 controls: unchanged 48-byte PKCS#8 with the raw key
{
    const edKeyPair = await crypto.subtle.generateKey({ name: 'Ed25519' }, true, [ 'sign', 'verify' ]);
    const edDer = await crypto.subtle.exportKey('pkcs8', edKeyPair.privateKey);
    assert.eq(new Uint8Array(edDer).byteLength, 48, 'Ed25519 pkcs8 export is 48 bytes');
    assert.ok(
        hex(new Uint8Array(edDer).slice(0, 16)) === '302e020100300506032b657004220420',
        'Ed25519 pkcs8 export prefix is unchanged'
    );

    const edImported = await crypto.subtle.importKey('pkcs8', edDer, { name: 'Ed25519' }, true, [ 'sign' ]);
    const data = new TextEncoder().encode('hello Ed25519');
    const signature = await crypto.subtle.sign({ name: 'Ed25519' }, edImported, data);
    const valid = await crypto.subtle.verify({ name: 'Ed25519' }, edKeyPair.publicKey, signature, data);
    assert.eq(valid, true, 'Ed25519 re-imported key signs and verifies');

    const xKeyPair = await crypto.subtle.generateKey({ name: 'X25519' }, true, [ 'deriveBits' ]);
    const xDer = await crypto.subtle.exportKey('pkcs8', xKeyPair.privateKey);
    assert.eq(new Uint8Array(xDer).byteLength, 48, 'X25519 pkcs8 export is 48 bytes');
    assert.ok(
        hex(new Uint8Array(xDer).slice(0, 16)) === '302e020100300506032b656e04220420',
        'X25519 pkcs8 export prefix is unchanged'
    );

    const xImported = await crypto.subtle.importKey('pkcs8', xDer, { name: 'X25519' }, true, [ 'deriveBits' ]);
    const params = { name: 'X25519', public: xKeyPair.publicKey };
    const secret1 = await crypto.subtle.deriveBits(params, xKeyPair.privateKey, 256);
    const secret2 = await crypto.subtle.deriveBits(params, xImported, 256);
    assert.eq(hex(new Uint8Array(secret1)), hex(new Uint8Array(secret2)), 'X25519 re-imported key derives the same secret');
}