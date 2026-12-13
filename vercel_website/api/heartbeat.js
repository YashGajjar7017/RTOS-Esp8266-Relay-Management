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
  const persisted = await kvGet('aethervolt_heartbeat');
  if (persisted && (!store.heartbeat.lastHeartbeatEpoch || (persisted.lastHeartbeatEpoch || 0) >= store.heartbeat.lastHeartbeatEpoch)) {
    store.heartbeat = { ...store.heartbeat, ...persisted };
  }

  const now = Math.floor(Date.now() / 1000);
  const hb = store.heartbeat;
  const cfAuthPresent = Boolean(req.headers['cf-access-client-id'] || req.headers['authorization'] || req.headers['x-cyberrelay-token']);

  if (req.method === 'POST' || (req.query && req.query.token)) {
    const body = (req.body && typeof req.body === 'object') ? req.body : {};
    const token = String((req.query && req.query.token) || body.token || '').trim();
    const strikes = parseInt(body.faultStrikes || (req.query && req.query.strikes) || '0', 10) || 0;
    const isFaultReport = body.connectivityIssue === true || strikes >= 2;

    if (token) hb.echoToken = token;
    if (body.deviceId || (req.query && req.query.device)) hb.deviceId = String(body.deviceId || req.query.device);
    if (body.rssi !== undefined || (req.query && req.query.rssi)) hb.rssi = parseInt(body.rssi || req.query.rssi || 0, 10) || hb.rssi;
    if (body.uptimeSec !== undefined || (req.query && req.query.up)) hb.uptimeSec = parseInt(body.uptimeSec || req.query.up || 0, 10) || hb.uptimeSec;
    hb.lastSource = String(body.source || (req.query && req.query.device ? 'ESP8266_PROBE' : 'APP_SYNC'));

    if (isFaultReport) {
      hb.missedStrikes = Math.max(2, strikes);
      hb.connectivityIssue = true;
      hb.lastFaultEpoch = now;
    } else if (token) {
      hb.lastHeartbeatEpoch = now;
      hb.missedStrikes = 0;
      hb.connectivityIssue = false;
    }

    await kvSet('aethervolt_heartbeat', hb);
    return res.status(200).json({
      ok: true,
      echoToken: token || hb.echoToken,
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
