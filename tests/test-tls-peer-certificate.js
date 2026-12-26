import assert from 'tjs:assert';
import certPem from './fixtures/server-cert.pem' with { type: 'text' };
import keyPem from './fixtures/server-key.pem' with { type: 'text' };
import caPem from './fixtures/ca.pem' with { type: 'text' };

function pemToDer(pem) {
    const b64 = pem.replace(/-----(BEGIN|END) CERTIFICATE-----/g, '').replace(/\s+/g, '');

    return Uint8Array.from(atob(b64), c => c.charCodeAt(0));
}

const server = new TLSServerSocket('127.0.0.1', {
    localPort: 0,
    cert: certPem,
    key: keyPem,
});

const { readable, localPort } = await server.opened;
const acceptReader = readable.getReader();

const client = new TLSSocket('127.0.0.1', localPort, {
    ca: caPem,
    sni: '127.0.0.1',
    verifyPeer: false,
});

const { peerCertificate } = await client.opened;

assert.ok(peerCertificate instanceof ArrayBuffer, 'peerCertificate is an ArrayBuffer');
assert.eq(
    Array.from(new Uint8Array(peerCertificate)),
    Array.from(pemToDer(certPem)),
    'peerCertificate is the DER of the server certificate');

const { value: srvClient } = await acceptReader.read();

acceptReader.releaseLock();
client.close();
srvClient.close();
server.close();
