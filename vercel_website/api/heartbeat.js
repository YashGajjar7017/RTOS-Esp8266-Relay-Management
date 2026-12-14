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
  res.setHeader('Access-Control-Allow-Methods', 'GET,POST,PUT,PATCH,OPTIONS');
  res.setHeader('Access-Control-Allow-Headers', 'Content-Type,Authorization,CF-Access-Client-Id,CF-Access-Client-Secret,X-CyberRelay-Token,X-Forwarded-For,X-Requested-With,Accept');
  if (req.method === 'OPTIONS') return res.status(204).end();

  const store = getStore();
  const persisted = await kvGet('aethervolt_heartbeat');
  if (persisted && (!store.heartbeat.lastHeartbeatEpoch || (persisted.lastHeartbeatEpoch || 0) >= store.heartbeat.lastHeartbeatEpoch)) {
    store.heartbeat = { ...store.heartbeat, ...persisted };
  }

  const now = Math.floor(Date.now() / 1000);
  const hb = store.heartbeat;
  const cfAuthPresent = Boolean(req.headers['cf-access-client-id'] || req.headers['authorization'] || req.headers['x-cyberrelay-token']);
  const gateway = String(req.headers['x-forwarded-host'] || req.headers['cf-ray'] || req.headers['via'] || req.headers['host'] || 'any-gateway').slice(0, 64);

  let body = {};
  if (req.body && typeof req.body === 'object') {
    body = req.body;
  } else if (typeof req.body === 'string' && req.body.trim()) {
    try { body = JSON.parse(req.body); } catch (e) { body = {}; }
  }
  const q = req.query || {};
  const token = String(q.token || body.token || req.headers['x-cyberrelay-token'] || '').trim();

  if (req.method === 'POST' || req.method === 'PUT' || req.method === 'PATCH' || token || q.device) {
    const strikes = parseInt(body.faultStrikes || q.strikes || '0', 10) || 0;
    const isFaultReport = body.connectivityIssue === true || strikes >= 2;

    if (token) hb.echoToken = token;
    if (body.deviceId || q.device) hb.deviceId = String(body.deviceId || q.device);
    if (body.rssi !== undefined || q.rssi !== undefined) hb.rssi = parseInt(body.rssi ?? q.rssi ?? 0, 10) || hb.rssi;
    if (body.uptimeSec !== undefined || q.up !== undefined) hb.uptimeSec = parseInt(body.uptimeSec ?? q.up ?? 0, 10) || hb.uptimeSec;
    hb.gateway = gateway;
    hb.lastSource = String(body.source || (q.device ? 'ESP8266_GATEWAY' : 'APP_GATEWAY'));

    if (isFaultReport) {
      hb.missedStrikes = Math.max(2, strikes);
      hb.connectivityIssue = true;
      hb.lastFaultEpoch = now;
    } else if (token || q.device) {
      hb.lastHeartbeatEpoch = now;
      hb.missedStrikes = 0;
      hb.connectivityIssue = false;
    }

    await kvSet('aethervolt_heartbeat', hb);
    return res.status(200).json({
      ok: true,
      token: token || hb.echoToken,
      echoToken: token || hb.echoToken,
      gateway,
      cfAuthPresent,
      serverEpoch: now,
      connectivityIssue: hb.connectivityIssue,
      routerRecoveryIntervalSec: 3600,
      heartbeat: hb
    });
  }

  // Dashboard status query: flag connectivity loss if seen previously and silent > 180s
  const ageSec = hb.lastHeartbeatEpoch > 0 ? Math.max(0, now - hb.lastHeartbeatEpoch) : null;
  if (ageSec !== null && ageSec > 180) {
    hb.connectivityIssue = true;
    if (!hb.lastFaultEpoch) hb.lastFaultEpoch = hb.lastHeartbeatEpoch + 180;
  }
  const faultBase = hb.lastFaultEpoch || (hb.lastHeartbeatEpoch || now);
  const nextRouterRecoveryInSec = hb.connectivityIssue
    ? (3600 - ((Math.max(0, now - faultBase)) % 3600))
    : 0;

  return res.status(200).json({
    ok: true,
    serverEpoch: now,
    ageSec,
    connectivityIssue: Boolean(hb.connectivityIssue),
    nextRouterRecoveryInSec,
    routerRecoveryIntervalSec: 3600,
    cfAuthPresent,
    heartbeat: hb
  });
};
