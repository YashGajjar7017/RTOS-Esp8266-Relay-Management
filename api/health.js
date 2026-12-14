const { getKvConfig, sendCors } = require('./_store');

module.exports = async (req, res) => {
  sendCors(res);
  if (req.method === 'OPTIONS') return res.status(204).end();
  const backend = getKvConfig() ? 'vercel-kv' : 'firebase-rtdb-fallback';
  res.status(200).json({
    ok: true,
    service: 'CyberRelay RTOS Vercel Server',
    version: '4.1.9 (Build #9 • 2026-12-14 17:55)',
    storageBackend: backend,
    timestamp: Math.floor(Date.now() / 1000)
  });
};
