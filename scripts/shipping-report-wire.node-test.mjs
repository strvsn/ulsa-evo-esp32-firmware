import assert from 'node:assert/strict';
import { readFileSync, mkdtempSync, writeFileSync, existsSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';
import test from 'node:test';

const root = resolve(fileURLToPath(new URL('..', import.meta.url)));
const fixture = JSON.parse(readFileSync(join(root, 'contracts/shipping-report-v1.fixture.json'), 'utf8'));
const bytes = Buffer.from(fixture.hex, 'hex');
function crc(data) {
  let value = 0xffffffff;
  for (let i = 0; i < data.length; i++) {
    value ^= i >= 12 && i < 16 ? 0 : data[i];
    for (let n = 0; n < 8; n++) value = (value >>> 1) ^ ((value & 1) ? 0xedb88320 : 0);
  }
  return (~value) >>> 0;
}
test('versioned fixture is finite, bounded, and CRC correct', () => {
  assert.equal(bytes.length, 288);
  assert.deepEqual([...bytes], fixture.bytes);
  assert.equal(bytes.toString('ascii', 0, 4), 'USR1');
  assert.equal(bytes[4], 1);
  assert.equal(bytes[40], 4);
  assert.equal(bytes.readUInt16LE(6), 288);
  assert.equal(bytes.readUInt32LE(12), crc(bytes));
  assert.equal(crc(bytes).toString(16).padStart(8, '0'), fixture.crc32);
  for (const offset of [54, 55, 70, 71, ...Array.from({length:12}, (_, i) => 276 + i)])
    assert.equal(bytes[offset], 0);
  for (let i = 0; i < 9; i++) {
    const offset = 132 + i * 16;
    for (let n = 0; n < 3; n++) assert.ok(Number.isFinite(bytes.readFloatLE(offset + n * 4)));
    assert.equal(bytes.readUInt16LE(offset + 12), i === 0 ? 65535 : i % 2 === 1 ? 0 : 45);
    assert.equal(bytes[offset + 15], fixture.expected.rangePublicJudges[i]);
  }
  const bad = Buffer.from(bytes); bad[136] ^= 1;
  assert.notEqual(crc(bad), bad.readUInt32LE(12));
});
test('cross-language codec, envelope and specification boundary contract', () => {
  const header = ['report/ShippingReportWire.h', 'include/protocol/ShippingReportWire.h']
    .find(path => existsSync(join(root, path)));
  if (!header) return;
  const directory = mkdtempSync(join(tmpdir(), 'ulsa-report-wire-test-'));
  try {
    const source = '#include <cassert>\n#define SERIAL 0x0\n#define FIRMWARE_VERSION FIRMWARE_VERSION_CODE\n#define FIRMWARE_REVISION 15UL\n#include "' + header + '"\n'
      + 'int main(){using namespace ShippingReportWire;unsigned char b[REPORT_LENGTH]={'
      + [...bytes].join(',') + '};assert(validEnvelope(b,sizeof(b)));'
      + 'assert(getU32(b+CRC)==0x' + fixture.crc32 + 'U);'
      + 'assert(getU32(b+GENERATION)==7);assert(b[MODEL]==66);'
      + 'assert(SERIAL_OFFSET==16);assert(FIRMWARE_VERSION_OFFSET==44);assert(FIRMWARE_REVISION_OFFSET==48);'
      + 'assert(publicJudge(5.0f,5.28f,1,true)==PASS);'
      + 'assert(publicJudge(10.0f,10.5f,1,true)==PASS);'
      + 'assert(publicJudge(10.0f,10.50001f,1,true)==FAIL);'
      + 'assert(publicJudge(0.0f,0.29f,1,true)==PASS);'
      + 'assert(publicJudge(30.0f,30.0f,1,true)==NOT_APPLICABLE);'
      + 'assert(publicJudge(5.0f,5.0f,0,true)==NOT_APPLICABLE);'
      + 'assert(publicJudge(5.0f,5.0f,1,false)==UNKNOWN);'
      + 'unsigned char c[REPORT_LENGTH];initialize(c,12,1);'
      + 'putFloat(c+METRICS,5.28f);assert(getFloat(c+METRICS)==5.28f);'
      + 'finalize(c);assert(validEnvelope(c,sizeof(c)));'
      + 'c[POINTS]^=1;assert(!validEnvelope(c,sizeof(c)));'
      + 'return 0;}';
    const cpp = join(directory, 'wire.cpp'), binary = join(directory, 'wire');
    writeFileSync(cpp, source);
    const build = spawnSync('c++', ['-std=c++11','-Wall','-Wextra','-Werror','-I',root,cpp,'-o',binary], {encoding:'utf8'});
    assert.equal(build.status, 0, build.stderr || build.error?.message);
    const result = spawnSync(binary, [], {encoding:'utf8'});
    assert.equal(result.status, 0, result.stderr);
  } finally { rmSync(directory, {recursive:true, force:true}); }
});

