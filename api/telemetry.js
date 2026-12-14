const { storeGet, storeSet, sendCors } = require('./_store');

module.exports = async (req, res) => {
  sendCors(res);
  if (req.method === 'OPTIONS') return res.status(204).end();

  if (req.method === 'GET') {
    const data = await storeGet('telemetry', null);
    return res.status(200).json(data || { offline: true, message: 'No ESP telemetry cached on Vercel yet' });
  }

  if (req.method === 'POST' || req.method === 'PUT' || req.method === 'PATCH') {
    let payload = {};
    if (req.body && typeof req.body === 'object') {
      payload = { ...req.body };
    } else if (typeof req.body === 'string' && req.body.trim()) {
      try { payload = JSON.parse(req.body); } catch (e) { payload = {}; }
    }
    const token = String((req.query && req.query.token) || payload.token || req.headers['x-cyberrelay-token'] || '').trim();
    payload.serverSyncedAt = Math.floor(Date.now() / 1000);
    payload.gateway = String(req.headers['x-forwarded-host'] || req.headers['host'] || 'any-gateway').slice(0, 64);
    if (token) payload.echoToken = token;
    const backend = await storeSet('telemetry', payload);
    return res.status(200).json({
      ok: true,
      success: true,
      token: token || payload.echoToken || '',
      echoToken: token || payload.echoToken || '',
      gateway: payload.gateway,
      storageBackend: backend,
      serverSyncedAt: payload.serverSyncedAt
    });
  }

  return res.status(405).json({ error: 'Method not allowed' });
};
