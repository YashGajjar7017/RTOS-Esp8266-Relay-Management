module.exports = async (req, res) => {
  res.setHeader('Access-Control-Allow-Origin', '*');
  if (req.method === 'OPTIONS') return res.status(204).end();
  res.status(200).json({
    ok: true,
    service: 'AetherVolt CyberRelay RTOS Showcase',
    version: '4.1.8 (Build #8 • 2026-12-14 17:25)',
    device: 'AetherVolt-Core-8266',
    timestamp: Math.floor(Date.now() / 1000)
  });
};
