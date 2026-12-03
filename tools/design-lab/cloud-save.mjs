export async function cloudConfig() {
  try {
    const response = await fetch('./cloud-config.json', {cache: 'no-store', signal: AbortSignal.timeout(3000)});
    if (!response.ok) return null;
    const url = new URL((await response.json()).url);
    if (url.protocol !== 'https:' || url.username || url.password || url.search || url.hash) return null;
    return url.href.replace(/\/$/, '');
  } catch {
    return null;
  }
}

export function cloudSaveClient(url, dialog) {
  let session;
  let authorized = false;

  async function request(path, method = 'GET', data) {
    const response = await fetch(url + path, {
      method, redirect: 'error', signal: AbortSignal.timeout(method === 'GET' ? 3500 : 30000),
      headers: {
        ...(session ? {Authorization: 'Bearer ' + session} : {}),
        ...(data ? {'Content-Type': 'application/json'} : {})
      },
      body: data && JSON.stringify(data)
    });
    const result = await response.json();
    if (!response.ok) {
      if (response.status === 401) {
        authorized = false;
        session = undefined;
      }
      throw Error(result.error ?? 'Не удалось сохранить в GitHub');
    }
    return result;
  }

  async function authorize() {
    if (authorized) return;
    const flow = await request('/auth/start', 'POST');
    session = flow.id;
    dialog.querySelector('code').textContent = flow.userCode;
    dialog.showModal();
    const expires = Date.now() + flow.expiresIn * 1000;
    let interval = flow.interval;
    try {
      while (dialog.open && Date.now() < expires) {
        await new Promise(resolve => setTimeout(resolve, interval * 1000));
        if (!dialog.open) break;
        const result = await request('/auth/poll', 'POST');
        if (result.authorized && dialog.open) {
          authorized = true;
          return;
        }
        interval = result.interval ?? interval;
      }
      throw Error('Вход отменён или срок кода истёк. Черновик остался в браузере');
    } finally {
      dialog.close();
      if (!authorized) session = undefined;
    }
  }

  return {
    read: () => request('/layout'),
    async save(expected, layout) {
      await authorize();
      return request('/layout', 'POST', {expected, layout});
    }
  };
}
