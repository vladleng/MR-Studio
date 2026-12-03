import http from 'node:http';
import {randomBytes} from 'node:crypto';
import {githubClient, readTarget, saveLayout, RequestError} from './github.mjs';

const origin = process.env.DESIGN_EDITOR_ORIGIN ?? 'https://vladleng.github.io';
const clientId = process.env.DESIGN_GITHUB_CLIENT_ID;
const owner = process.env.DESIGN_GITHUB_LOGIN ?? 'vladleng';
if (!clientId || !/^[a-zA-Z0-9_.-]+$/.test(clientId) || new URL(origin).origin !== origin)
  throw new Error('Configure DESIGN_GITHUB_CLIENT_ID and DESIGN_EDITOR_ORIGIN');

const sessions = new Map();
const ticket = () => randomBytes(32).toString('base64url');

async function oauth(path, fields) {
  const response = await fetch('https://github.com/login/' + path, {
    method: 'POST', redirect: 'error', signal: AbortSignal.timeout(15000),
    headers: {Accept: 'application/json', 'Content-Type': 'application/x-www-form-urlencoded'},
    body: new URLSearchParams({client_id: clientId, ...fields})
  });
  if (!response.ok) throw new RequestError(502, 'Авторизация GitHub недоступна');
  return response.json();
}

async function body(req) {
  if (req.headers['content-type']?.split(';')[0] !== 'application/json')
    throw new RequestError(415, 'Ожидается JSON');
  const chunks = [];
  let size = 0;
  for await (const chunk of req) {
    size += chunk.length;
    if (size > 1024 * 1024) throw new RequestError(413, 'Макет превышает 1 МБ');
    chunks.push(chunk);
  }
  try {
    return JSON.parse(Buffer.concat(chunks).toString('utf8'));
  } catch {
    throw new RequestError(400, 'Не удалось прочитать JSON');
  }
}

function session(req) {
  const id = /^Bearer ([a-zA-Z0-9_-]{43})$/.exec(req.headers.authorization ?? '')?.[1];
  const entry = sessions.get(id);
  if (!entry || entry.expires <= Date.now()) throw new RequestError(401, 'Войдите в GitHub');
  return entry;
}

async function handle(req) {
  const route = req.method + ' ' + req.url;
  if (route === 'GET /layout') {
    const target = await readTarget(githubClient());
    return {layout: target.layout, commit: target.head ?? target.main, draft: target.head !== null && target.head !== target.main};
  }
  if (route === 'POST /auth/start') {
    if (sessions.size >= 16) throw new RequestError(429, 'Слишком много попыток. Попробуйте позже');
    const id = ticket();
    const entry = {expires: Date.now() + 30000};
    sessions.set(id, entry);
    try {
      const flow = await oauth('device/code', {});
      if (!flow.device_code || !flow.user_code || !Number.isFinite(flow.expires_in))
        throw new RequestError(502, 'GitHub App не выдал код входа');
      const interval = Math.max(5, Number(flow.interval) || 5);
      Object.assign(entry, {deviceCode: flow.device_code, expires: Date.now() + flow.expires_in * 1000,
        interval, nextPoll: Date.now() + interval * 1000});
      return {id, userCode: flow.user_code, interval, expiresIn: flow.expires_in};
    } catch (error) {
      sessions.delete(id);
      throw error;
    }
  }
  if (route === 'POST /auth/poll') {
    const entry = session(req);
    if (entry.token) return {authorized: true};
    if (Date.now() < entry.nextPoll || entry.polling) return {interval: entry.interval};
    entry.polling = true;
    try {
      const result = await oauth('oauth/access_token', {
        device_code: entry.deviceCode, grant_type: 'urn:ietf:params:oauth:grant-type:device_code'
      });
      if (result.error === 'slow_down') entry.interval += 5;
      if (result.error === 'authorization_pending' || result.error === 'slow_down')
        return {interval: entry.interval};
      if (!result.access_token) {
        entry.expires = 0;
        throw new RequestError(401, 'Вход в GitHub не завершён');
      }
      const user = await githubClient(result.access_token)('/user');
      if (user.login.toLowerCase() !== owner.toLowerCase()) {
        entry.expires = 0;
        throw new RequestError(403, 'У этого аккаунта нет доступа к сохранению дизайна');
      }
      entry.token = result.access_token;
      delete entry.deviceCode;
      entry.expires = Date.now() + 15 * 60 * 1000;
      return {authorized: true};
    } finally {
      entry.polling = false;
      entry.nextPoll = Date.now() + entry.interval * 1000;
    }
  }
  if (route === 'POST /layout') {
    const entry = session(req);
    if (!entry.token) throw new RequestError(401, 'Войдите в GitHub');
    const input = await body(req);
    if (!input || typeof input !== 'object') throw new RequestError(400, 'Ожидается объект JSON');
    return saveLayout(githubClient(entry.token), input.expected, input.layout);
  }
  throw new RequestError(404, 'Маршрут недоступен');
}

const cleanup = setInterval(() => {
  for (const [id, entry] of sessions) if (entry.expires <= Date.now() && !entry.polling) sessions.delete(id);
}, 15000);
cleanup.unref();

http.createServer({requestTimeout: 20000, headersTimeout: 10000}, async (req, res) => {
  res.setHeader('Content-Type', 'application/json; charset=utf-8');
  res.setHeader('Cache-Control', 'no-store');
  res.setHeader('Vary', 'Origin');
  if (req.headers.origin !== origin) {
    res.writeHead(403).end();
    return;
  }
  res.setHeader('Access-Control-Allow-Origin', origin);
  res.setHeader('Access-Control-Allow-Methods', 'GET, POST, OPTIONS');
  res.setHeader('Access-Control-Allow-Headers', 'authorization, content-type');
  if (req.method === 'OPTIONS') {
    res.writeHead(204).end();
    return;
  }
  try {
    res.end(JSON.stringify(await handle(req)));
  } catch (error) {
    const status = error instanceof RequestError ? error.status : 502;
    res.writeHead(status).end(JSON.stringify({error: error instanceof RequestError ? error.message : 'Облачное сохранение временно недоступно'}));
  }
}).listen(Number(process.env.PORT ?? 3000), process.env.DESIGN_BIND ?? '127.0.0.1');
