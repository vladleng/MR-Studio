import test from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {normalizeLayout} from '../design-lab/layout-model.mjs';
import {layoutDigest, layoutPath} from '../design-lab/cloud-layout.mjs';
import {branch, saveLayout, RequestError} from './github.mjs';

const original = JSON.parse(readFileSync(new URL('../../' + layoutPath, import.meta.url), 'utf8'));
const changed = normalizeLayout(original);
changed.profiles.compact.elements[0].x += 1;

function fakeGithub({existing = false, rejectWrite = false} = {}) {
  const writes = [];
  let head = existing ? 'draft' : null;
  let layout = original;
  let pull;
  const api = async (path, method, data) => {
    if (path.endsWith('/ref/heads/main')) return {object: {sha: 'main'}};
    if (path.endsWith('/ref/heads/' + branch)) {
      if (!head) throw new RequestError(404, 'missing branch');
      return {object: {sha: head}};
    }
    if (path.includes('/contents/') && !method) {
      const current = path.endsWith('ref=main') ? original : layout;
      return {type: 'file', encoding: 'base64', sha: await layoutDigest(current),
        content: Buffer.from(JSON.stringify(current)).toString('base64')};
    }
    if (path.includes('/compare/')) return {ahead_by: 1, merge_base_commit: {sha: 'main'}};
    if (path.includes('/pulls?')) return pull ? [pull] : [];
    writes.push({path, method, data});
    if (path.endsWith('/git/refs')) { head = 'main'; return {}; }
    if (path.includes('/contents/') && method === 'PUT') {
      if (rejectWrite) throw new RequestError(409, 'raced');
      assert.equal(data.sha, await layoutDigest(layout));
      layout = JSON.parse(Buffer.from(data.content, 'base64').toString('utf8'));
      head = 'draft';
      return {commit: {sha: head}};
    }
    if (path.endsWith('/pulls')) return pull = {html_url: 'https://github.com/vladleng/MR-Studio/pull/42'};
    throw Error('Unexpected request: ' + path);
  };
  return {api, writes};
}

test('first save commits just the build input and opens a draft PR', async () => {
  const {api, writes} = fakeGithub();
  const result = await saveLayout(api, await layoutDigest(original), changed);
  assert.equal(result.pullRequest, 'https://github.com/vladleng/MR-Studio/pull/42');
  assert.equal(result.commit, 'draft');
  assert.deepEqual(writes.map(r => [r.method, r.data.branch ?? r.data.head ?? r.data.ref]),
    [['POST', 'refs/heads/' + branch], ['PUT', branch], ['POST', branch]]);
  assert.ok(writes[1].path.endsWith('/contents/' + layoutPath));
  assert.equal(writes[2].data.base, 'main');
  assert.equal(writes[2].data.draft, true);
});

test('retry after GitHub has saved the file is idempotent', async () => {
  const {api, writes} = fakeGithub();
  const before = await layoutDigest(original);
  await saveLayout(api, before, changed);
  const retry = await saveLayout(api, before, changed);
  assert.equal(retry.unchanged, true);
  assert.equal(writes.length, 3);
});

test('stale base, invalid contract and concurrent write do not overwrite GitHub', async () => {
  const {api, writes} = fakeGithub({existing: true, rejectWrite: true});
  await assert.rejects(saveLayout(api, 'a'.repeat(64), changed), {status: 409});
  await assert.rejects(saveLayout(api, await layoutDigest(original), {}), {status: 422});
  assert.equal(writes.length, 0);
  await assert.rejects(saveLayout(api, await layoutDigest(original), changed), {status: 409});
  assert.equal(writes.length, 1);
  assert.equal(writes[0].data.branch, branch);
});
