const { storeGet, storeSet, sendCors } = require('./_store');

function parseGatewayBody(req) {
  if (!req.body) return {};
  if (typeof req.body === 'object') return req.body;
  try {
    return JSON.parse(String(req.body));
  } catch (e) {
    return {};
  }
}

module.exports = async (req, res) => {
  sendCors(res);
  if (req.method === 'OPTIONS') return res.status(204).end();

  const stored = await storeGet('aethervolt_heartbeat', {
    deviceId: 'CoreRTOS-Node-8266',
    echoToken: '',
    lastHeartbeatEpoch: 0,
    lastFaultEpoch: 0,
    missedStrikes: 0,
    connectivityIssue: false,
    routerRecoveryIntervalSec: 3600,
    lastSource: 'INIT',
    gateway: 'direct',
    uptimeSec: 0,
    rssi: 0
  });

  const now = Math.floor(Date.now() / 1000);
  const hb = { ...stored };
  const cfAuthPresent = Boolean(
    req.headers['cf-access-client-id'] ||
    req.headers['authorization'] ||
    req.headers['x-cyberrelay-token']
  );
  const gateway = String(
    req.headers['x-forwarded-host'] ||
    req.headers['cf-ray'] ||
    req.headers['via'] ||
    req.headers['host'] ||
    'any-gateway'
  ).slice(0, 64);

  const body = parseGatewayBody(req);
  const q = req.query || {};
  const token = String(
    q.token ||
    body.token ||
    req.headers['x-cyberrelay-token'] ||
    ''
  ).trim();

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

    const backend = await storeSet('aethervolt_heartbeat', hb);
    return res.status(200).json({
      ok: true,
      token: token || hb.echoToken,
      echoToken: token || hb.echoToken,
      gateway,
      cfAuthPresent,
      storageBackend: backend,
      serverEpoch: now,
      connectivityIssue: Boolean(hb.connectivityIssue),
      routerRecoveryIntervalSec: 3600,
      heartbeat: hb
    });
  }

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
    token: hb.echoToken || '',
    echoToken: hb.echoToken || '',
    gateway,
    serverEpoch: now,
    ageSec,
    connectivityIssue: Boolean(hb.connectivityIssue),
    nextRouterRecoveryInSec,
    routerRecoveryIntervalSec: 3600,
    cfAuthPresent,
    heartbeat: hb
  });
};
