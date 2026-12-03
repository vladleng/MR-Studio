import {normalizeLayout} from '../design-lab/layout-model.mjs';
import {layoutPath, canonicalJson, layoutDigest} from '../design-lab/cloud-layout.mjs';

export const repo = 'vladleng/MR-Studio';
export const branch = 'mrs/design-track-header';

export class RequestError extends Error {
  constructor(status, message) {
    super(message);
    this.status = status;
  }
}

export function githubClient(token) {
  return async (path, method = 'GET', body) => {
    const response = await fetch('https://api.github.com' + path, {
      method, redirect: 'error', signal: AbortSignal.timeout(15000),
      headers: {
        Accept: 'application/vnd.github+json',
        'X-GitHub-Api-Version': '2022-11-28',
        'User-Agent': 'MR-Design-Lab',
        ...(token ? {Authorization: 'Bearer ' + token} : {}),
        ...(body ? {'Content-Type': 'application/json'} : {})
      },
      body: body && JSON.stringify(body)
    });
    if (!response.ok) throw new RequestError(response.status, 'GitHub HTTP ' + response.status);
    return response.json();
  };
}

const repoPath = '/repos/' + repo;
const layoutEndpoint = repoPath + '/contents/' + layoutPath;
const refEndpoint = repoPath + '/git/ref/heads/';
const compareEndpoint = repoPath + '/compare/';

async function readFile(api, ref) {
  const item = await api(layoutEndpoint + '?ref=' + encodeURIComponent(ref));
  if (item.type !== 'file' || item.encoding !== 'base64') throw new RequestError(502, 'GitHub layout is unavailable');
  return {sha: item.sha, layout: JSON.parse(Buffer.from(item.content, 'base64').toString('utf8'))};
}

export async function readTarget(api) {
  const main = (await api(refEndpoint + 'main')).object.sha;
  let head;
  try {
    head = (await api(refEndpoint + branch)).object.sha;
  } catch (error) {
    if (error.status !== 404) throw error;
    return {main, head: null, ...(await readFile(api, main))};
  }
  return {main, head, ...(await readFile(api, head))};
}

export async function saveLayout(api, expected, input) {
  if (!/^[a-f0-9]{64}$/.test(expected ?? '')) throw new RequestError(400, 'Не указана версия исходного макета');
  let next;
  try {
    if (input?.assetLibrary !== 'assets/ui/mr-uds/manifest.json') throw Error();
    next = normalizeLayout(input);
    if (canonicalJson(input) !== canonicalJson(next)) throw Error();
  } catch {
    throw new RequestError(422, 'Макет не соответствует контракту Track Header v1');
  }
  const target = await readTarget(api);
  const unchanged = canonicalJson(target.layout) === canonicalJson(next);
  if (!unchanged && await layoutDigest(target.layout) !== expected)
    throw new RequestError(409, 'Макет в GitHub изменился. Черновик сохранён в браузере');
  if (target.head && target.head !== target.main) {
    const comparison = await api(compareEndpoint + target.main + '...' + target.head + '?per_page=1');
    const base = comparison.merge_base_commit.sha;
    const [mainLayout, baseLayout] = await Promise.all([readFile(api, target.main), readFile(api, base)]);
    if (mainLayout.sha !== baseLayout.sha && mainLayout.sha !== target.sha)
      throw new RequestError(409, 'Макет в main изменился. Сначала согласуйте версии в PR');
  }
  if (unchanged && !target.head)
    return {unchanged: true, digest: await layoutDigest(next)};
  if (!target.head) {
    try {
      await api(repoPath + '/git/refs', 'POST', {ref: 'refs/heads/' + branch, sha: target.main});
    } catch (error) {
      if (error.status !== 422) throw error;
      throw new RequestError(409, 'Ветка дизайна уже создана. Повторите сохранение');
    }
  }
  let commit = target.head;
  if (!unchanged) {
    try {
      const result = await api(layoutEndpoint, 'PUT', {
        message: 'design: update Track Header layout',
        branch, sha: target.sha,
        content: Buffer.from(JSON.stringify(next, null, 2) + '\n').toString('base64')
      });
      commit = result.commit.sha;
    } catch (error) {
      if (error.status !== 409 && error.status !== 422) throw error;
      throw new RequestError(409, 'GitHub отклонил обновление. Черновик сохранён в браузере');
    }
  }
  const query = '?' + new URLSearchParams({head: 'vladleng:' + branch, base: 'main', state: 'open'});
  let pull = (await api(repoPath + '/pulls' + query))[0];
  if (!pull) {
    const comparison = await api(compareEndpoint + 'main...' + branch + '?per_page=1');
    if (comparison.ahead_by > 0) {
      try {
        pull = await api(repoPath + '/pulls', 'POST', {
          title: 'design: Track Header из MR Design Lab', head: branch, base: 'main', draft: true,
          body: 'Макет Track Header, сохранённый из MR Design Lab. Refs #247.'
        });
      } catch (error) {
        if (error.status === 422) pull = (await api(repoPath + '/pulls' + query))[0];
        if (!pull) throw error;
      }
    }
  }
  return {unchanged, commit, pullRequest: pull?.html_url ?? null, digest: await layoutDigest(next)};
}
