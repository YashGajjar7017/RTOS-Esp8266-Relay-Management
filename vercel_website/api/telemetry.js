function getStore() {
  if (!globalThis.__AV_STORE) {
    globalThis.__AV_STORE = {
      heartbeat: {
        deviceId: 'AetherVolt-Core-8266',
        echoToken: '',
        lastHeartbeatEpoch: 0,
        lastFaultEpoch: 0,
        missedStrikes: 0,
        connectivityIssue: false,
        routerRecoveryIntervalSec: 3600,
        lastSource: 'INIT',
        uptimeSec: 0,
        rssi: 0
      },
      telemetry: null,
      events: []
    };
  }
  return globalThis.__AV_STORE;
}

async function kvGet(key) {
  const url = process.env.KV_REST_API_URL || process.env.UPSTASH_REDIS_REST_URL;
  const tok = process.env.KV_REST_API_TOKEN || process.env.UPSTASH_REDIS_REST_TOKEN;
  if (!url || !tok) return null;
  try {
    const r = await fetch(`${url.replace(/\/+$/, '')}/get/${encodeURIComponent(key)}`, {
      headers: { Authorization: `Bearer ${tok}` }
    });
    if (!r.ok) return null;
    const j = await r.json();
    return j && j.result ? JSON.parse(j.result) : null;
  } catch (e) {
    return null;
  }
}

async function kvSet(key, val) {
  const url = process.env.KV_REST_API_URL || process.env.UPSTASH_REDIS_REST_URL;
  const tok = process.env.KV_REST_API_TOKEN || process.env.UPSTASH_REDIS_REST_TOKEN;
  if (!url || !tok) return;
  try {
    await fetch(`${url.replace(/\/+$/, '')}/set/${encodeURIComponent(key)}`, {
      method: 'POST',
      headers: { Authorization: `Bearer ${tok}`, 'Content-Type': 'application/json' },
      body: JSON.stringify(val)
    });
  } catch (e) {}
}

module.exports = async (req, res) => {
  res.setHeader('Access-Control-Allow-Origin', '*');
  res.setHeader('Access-Control-Allow-Methods', 'GET,POST,OPTIONS');
  res.setHeader('Access-Control-Allow-Headers', 'Content-Type,Authorization,CF-Access-Client-Id,CF-Access-Client-Secret,X-CyberRelay-Token');
  if (req.method === 'OPTIONS') return res.status(204).end();

  const store = getStore();
  const kvTel = await kvGet('aethervolt_telemetry');
  if (kvTel && kvTel.telemetry) {
    store.telemetry = kvTel.telemetry;
    if (Array.isArray(kvTel.events)) store.events = kvTel.events;
  }

  const now = Math.floor(Date.now() / 1000);
  const cfAuthPresent = Boolean(req.headers['cf-access-client-id'] || req.headers['authorization'] || req.headers['x-cyberrelay-token']);

  if (req.method === 'POST') {
    const body = (req.body && typeof req.body === 'object') ? req.body : {};
    const snap = body.telemetry && typeof body.telemetry === 'object' ? body.telemetry : body;
    store.telemetry = {
      ...snap,
      syncedAtEpoch: now,
      source: body.source || snap.source || 'APP_SYNC'
    };

    if (body.eventTag) {
      store.events.unshift({
        ts: now,
        tag: String(body.eventTag).slice(0, 24),
        detail: String(body.eventDetail || '').slice(0, 180),
        actor: String(body.actor || 'System').slice(0, 32)
      });
      if (store.events.length > 25) store.events.length = 25;
    }

    if (snap.connectivityFault === true) {
      store.heartbeat.connectivityIssue = true;
      store.heartbeat.lastFaultEpoch = now;
    } else if (body.espOnline !== false) {
      store.heartbeat.lastHeartbeatEpoch = now;
      store.heartbeat.connectivityIssue = false;
      store.heartbeat.missedStrikes = 0;
    }
    if (snap.wifiRssi !== undefined) store.heartbeat.rssi = snap.wifiRssi;
    if (snap.uptimeSeconds !== undefined) store.heartbeat.uptimeSec = snap.uptimeSeconds;

    await kvSet('aethervolt_telemetry', { telemetry: store.telemetry, events: store.events });
    await kvSet('aethervolt_heartbeat', store.heartbeat);

    return res.status(200).json({
      ok: true,
      serverEpoch: now,
      echoToken: body.token || store.heartbeat.echoToken || null,
      cfAuthPresent,
      storageBackend: (process.env.KV_REST_API_URL || process.env.UPSTASH_REDIS_REST_URL) ? 'upstash-kv' : 'edge-memory'
    });
  }

  const hb = store.heartbeat || {};
  const ageSec = hb.lastHeartbeatEpoch > 0 ? Math.max(0, now - hb.lastHeartbeatEpoch) : null;
  const connIssue = Boolean(hb.connectivityIssue || (ageSec !== null && ageSec > 180));
  const faultBase = hb.lastFaultEpoch || (hb.lastHeartbeatEpoch || now);
  const nextRouterRecoveryInSec = connIssue ? (3600 - ((Math.max(0, now - faultBase)) % 3600)) : 0;

  return res.status(200).json({
    ok: true,
    serverEpoch: now,
    storageBackend: (process.env.KV_REST_API_URL || process.env.UPSTASH_REDIS_REST_URL) ? 'upstash-kv' : 'edge-memory',
    telemetry: store.telemetry,
    events: store.events || [],
    heartbeat: {
      ...hb,
      ageSec,
      connectivityIssue: connIssue,
      nextRouterRecoveryInSec
    }
  });
};
